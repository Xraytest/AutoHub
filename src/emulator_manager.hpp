// 自托管模拟器工厂：零外部商业模拟器依赖，直接托管 Google 开源 Android Emulator + Platform-Tools
// 目录布局：
//   <emulators_root>\sdk\platform-tools\adb.exe
//   <emulators_root>\sdk\emulator\emulator.exe
//   <emulators_root>\sdk\platforms\                  (emulator.exe 校验 SDK 根必须存在)
//   <emulators_root>\sdk\system-images\android-<api>\<tag>\x86_64\
//   <emulators_root>\avd\<id>.ini & <id>.avd\config.ini
//   <state_dir>\emulators.json
#pragma once
#include <windows.h>
#include <iphlpapi.h>
#include <tlhelp32.h>
#pragma comment(lib, "iphlpapi.lib")

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <cctype>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "core_manager.hpp"
#include "json.hpp"
#include "settings.hpp"
#include "util.hpp"

namespace hub {

struct EmulatorImagePreset {
    int api_level = 33;
    std::string tag;
    std::string label;
    std::string repo_url;
};

// 「这个模拟器是给哪个游戏用的」：创建时一次选定，之后写进实例与自动化连接。
struct EmulatorGamePreset {
    std::string key;          // arknights / endfield
    std::string label;        // 界面上显示的名字
    std::string package;      // Android 包名；空表示由自动化自己处理
    int rec_api = 33;         // 推荐镜像
    std::string rec_tag = "google_apis";
    std::string note;         // 一句话说明
};

struct EmulatorRuntimeStatus {
    bool adb_ready = false;
    bool emulator_ready = false;
    bool all_ready = false;
    std::string adb_path;
    std::string emulator_path;
    std::vector<std::string> installed_images;   // e.g. "android-33/google_apis/x86_64"
    std::string root;
    std::string sdk_root;
    std::string avd_root;

    mj::Value to_json() const {
        mj::Value v = mj::Value::object();
        v.set("adb_ready", adb_ready);
        v.set("emulator_ready", emulator_ready);
        v.set("ready", adb_ready && emulator_ready);
        v.set("all_ready", all_ready);
        v.set("adb_path", adb_path);
        v.set("emulator_path", emulator_path);
        mj::Value imgs = mj::Value::array();
        for (const auto& s : installed_images) imgs.push(s);
        v.set("installed_images", std::move(imgs));
        v.set("root", root);
        v.set("sdk_root", sdk_root);
        v.set("avd_root", avd_root);
        return v;
    }
};

struct EmulatorInstance {
    std::string id;                       // emu-xxxxxx
    std::string name;
    int api_level = 33;
    std::string image_tag = "google_apis";
    std::string abi = "x86_64";
    int port = 5554;                      // 5554, 5556, ... (even)
    int cpu_cores = 4;
    int ram_mb = 4096;
    // 明日方舟官服基础资源 ~14.7GB + 解压/更新余量：8GB 分区实测报「释放更新资源失败，存储空间不足」，默认放大到 32GB
    int disk_mb = 32768;
    int width = 1280;
    int height = 720;
    int dpi = 240;
    std::string gpu_mode = "auto";
    bool headless = false;
    // 这个实例服务的游戏（EmulatorGamePreset::key），空 = 未指定
    std::string game;
    // 克隆来源实例 id（基础镜像），空 = 直接从系统镜像创建
    std::string template_id;
    // 基底镜像：装好游戏的模板实例，新建实例只能从基底克隆
    bool is_base = false;
    // 克隆实例首次开机时是否已清掉从基底继承的账号（清过就不再动，避免把用户自己登录的号删掉）
    bool account_cleared = false;
    double created_at = 0;
    // 国内网络校验端点已写入（写入后跨重启保留，避免每次开机重复 adb 调用）
    bool cn_net_ok = false;

    // 运行时状态（不持久化）
    std::string state = "stopped";        // stopped | starting | running | error
    bool route_ok = false;                // 本次开机已确认 eth0 默认路由
    uint32_t pid = 0;
    bool adb_online = false;
    std::string last_error;

    std::string adb_serial() const {
        return "emulator-" + std::to_string(port);
    }

    std::string image_key() const {
        return "android-" + std::to_string(api_level) + "/" + image_tag + "/" + abi;
    }

    mj::Value to_json() const {
        mj::Value v = mj::Value::object();
        v.set("id", id);
        v.set("name", name);
        v.set("api_level", (int64_t)api_level);
        v.set("image_tag", image_tag);
        v.set("abi", abi);
        v.set("port", (int64_t)port);
        v.set("adb_serial", adb_serial());
        v.set("image_key", image_key());
        v.set("cpu_cores", (int64_t)cpu_cores);
        v.set("ram_mb", (int64_t)ram_mb);
        v.set("disk_mb", (int64_t)disk_mb);
        v.set("width", (int64_t)width);
        v.set("height", (int64_t)height);
        v.set("dpi", (int64_t)dpi);
        v.set("gpu_mode", gpu_mode);
        v.set("headless", headless);
        if (!game.empty()) v.set("game", game);
        if (!template_id.empty()) v.set("template_id", template_id);
        if (is_base) v.set("is_base", true);
        if (account_cleared) v.set("account_cleared", true);
        v.set("created_at", created_at);
        v.set("cn_net_ok", cn_net_ok);
        v.set("state", state);
        v.set("pid", (int64_t)pid);
        v.set("adb_online", adb_online);
        v.set("last_error", last_error);
        return v;
    }

    static EmulatorInstance from_json(const mj::Value& v) {
        EmulatorInstance e;
        e.id = v.get_str("id", "");
        e.name = v.get_str("name", "");
        e.api_level = (int)v.get_int("api_level", 33);
        e.image_tag = v.get_str("image_tag", "google_apis");
        e.abi = v.get_str("abi", "x86_64");
        e.port = (int)v.get_int("port", 5554);
        e.cpu_cores = (int)v.get_int("cpu_cores", 4);
        e.ram_mb = (int)v.get_int("ram_mb", 4096);
        e.disk_mb = (int)v.get_int("disk_mb", 32768);
        e.width = (int)v.get_int("width", 1280);
        e.height = (int)v.get_int("height", 720);
        e.dpi = (int)v.get_int("dpi", 240);
        e.gpu_mode = v.get_str("gpu_mode", "auto");
        e.headless = v.get_bool("headless", false);
        e.game = v.get_str("game", "");
        e.template_id = v.get_str("template_id", "");
        e.is_base = v.get_bool("is_base", false);
        e.account_cleared = v.get_bool("account_cleared", false);
        e.created_at = (double)v.get_int("created_at", 0);
        e.cn_net_ok = v.get_bool("cn_net_ok", false);
        return e;
    }
};

class EmulatorManager {
public:
    static constexpr int kDefaultApiLevel = 35;
    static constexpr const char* kDefaultImageTag = "google_apis_playstore";
    // 「下载所需资源」默认装的镜像：API 31 google_apis x86_64 实测带 ndk ARM 翻译层
    // （abilist=x86_64,arm64-v8a、native.bridge=libndk_translation.so）且新一代框架实测
    // 能把官服 ARM-only 游戏（明日方舟 v2.8.01）跑过首启协议/资源下载流程；
    // API 30 同样带翻译层、能安装启动，但游戏原生网络线程在其框架下确定性 SIGSEGV（3/3 复现）；
    // API 35 google_apis_playstore（Android 15）实测：ARM 翻译完整，明日方舟（GLES2）
    // 与终末地（GLES3/Vulkan）都能起，故作为默认镜像；旧 API 31 google_apis 只跑得动方舟，
    // 终末地在它的翻译层里会因为缺 GLES3.2/Vulkan 入口崩在 libndk_translation_proxy 里。
    static constexpr const char* kDefaultInstallTag = "google_apis_playstore";
    static constexpr const char* kRepoBaseUrl = "https://dl.google.com/android/repository/";
    static constexpr const char* kRepoXmlUrl = "https://dl.google.com/android/repository/repository2-3.xml";
    static constexpr const char* kGoogleSysImgBaseUrl = "https://dl.google.com/android/repository/sys-img/google_apis/";
    static constexpr const char* kGoogleSysImgXmlUrl = "https://dl.google.com/android/repository/sys-img/google_apis/sys-img2-3.xml";
    static constexpr const char* kAospSysImgBaseUrl = "https://dl.google.com/android/repository/sys-img/android/";
    static constexpr const char* kAospSysImgXmlUrl = "https://dl.google.com/android/repository/sys-img/android/sys-img2-3.xml";
    static constexpr const char* kPlaystoreSysImgBaseUrl = "https://dl.google.com/android/repository/sys-img/google_apis_playstore/";
    static constexpr const char* kPlaystoreSysImgXmlUrl = "https://dl.google.com/android/repository/sys-img/google_apis_playstore/sys-img2-3.xml";

    EmulatorManager(std::string state_dir, std::string emulators_root)
        : dir_(std::move(state_dir)), root_(std::move(emulators_root)) {
        util::ensure_dir(dir_);
        util::ensure_dir(root_);
        util::ensure_dir(sdk_root() + "\\platforms");
        util::ensure_dir(avd_root());
        load();
    }

    static std::string default_emulators_root() {
        return util::exe_dir() + "\\emulators";
    }

    // dl.google.com 在部分网络不可达：同等路径回落到腾讯镜像（内容同官方仓库）
    static constexpr const char* kMirrorRoot = "https://mirrors.cloud.tencent.com/AndroidSDK/";
    static std::string mirror_of(const std::string& url) {
        static const std::string kSrc = "https://dl.google.com/android/repository/";
        if (url.rfind(kSrc, 0) == 0) return std::string(kMirrorRoot) + url.substr(kSrc.size());
        return {};
    }
    static std::string fetch_catalog(const std::string& url, const AppSettings* s) {
        std::string xml = CoreManager::fetch_url(url, 20000, s);
        if (xml.empty()) {
            const std::string m = mirror_of(url);
            if (!m.empty()) xml = CoreManager::fetch_url(m, 20000, s);
        }
        return xml;
    }
    static bool download_any(const std::string& url, const std::string& dest,
                             std::atomic<int>* progress, const AppSettings* s) {
        if (CoreManager::download_file(url, dest, progress, s)) return true;
        const std::string m = mirror_of(url);
        return !m.empty() && CoreManager::download_file(m, dest, progress, s);
    }

    static std::vector<EmulatorImagePreset> image_presets() {
        return {
            { 31, "google_apis", "Android 12", kGoogleSysImgXmlUrl },
            { 30, "google_apis", "Android 11", kGoogleSysImgXmlUrl },
            { 33, "google_apis", "Android 13", kGoogleSysImgXmlUrl },
            { 34, "google_apis", "Android 14", kGoogleSysImgXmlUrl },
            { 33, "google_apis_playstore", "Android 13 (Play)", kPlaystoreSysImgXmlUrl },
            { 34, "google_apis_playstore", "Android 14 (Play)", kPlaystoreSysImgXmlUrl },
            { 35, "google_apis_playstore", "Android 15 (Play)", kPlaystoreSysImgXmlUrl },
            { 30, "default",     "Android 11 (AOSP 轻量)",                 kAospSysImgXmlUrl },
        };
    }

    // 目前只接了两种游戏的自动化：MAA（明日方舟）与 MaaEnd（终末地）
    static std::vector<EmulatorGamePreset> game_presets() {
        return {
            { "arknights", "明日方舟", "com.hypergryph.arknights", 31, "google_apis",
              "用 Android 12" },
            { "endfield", "终末地", "com.hypergryph.endfield", 33, "google_apis",
              "MaaEnd 走 adb 控制器；本机实测该模拟器 3D 图形不足，Unity Gfx 初始化会失败" },
        };
    }

    static const EmulatorGamePreset* find_game_preset(const std::string& key) {
        static const auto presets = game_presets();
        for (const auto& g : presets) if (g.key == key) return &g;
        return nullptr;
    }

    std::string root() const { return root_; }
    std::string sdk_root() const { return root_ + "\\sdk"; }
    std::string avd_root() const { return root_ + "\\avd"; }
    std::string adb_path() const { return sdk_root() + "\\platform-tools\\adb.exe"; }
    std::string emulator_path() const { return sdk_root() + "\\emulator\\emulator.exe"; }

    std::string system_image_dir(int api_level, const std::string& tag, const std::string& abi = "x86_64") const {
        return sdk_root() + "\\system-images\\android-" + std::to_string(api_level)
             + "\\" + tag + "\\" + abi;
    }

    bool has_image(int api_level, const std::string& tag, const std::string& abi = "x86_64") const {
        return util::file_exists(system_image_dir(api_level, tag, abi) + "\\system.img");
    }

    EmulatorRuntimeStatus runtime_status() const {
        EmulatorRuntimeStatus st;
        st.root = root_;
        st.sdk_root = sdk_root();
        st.avd_root = avd_root();
        st.adb_path = adb_path();
        st.emulator_path = emulator_path();
        st.adb_ready = util::file_exists(st.adb_path);
        st.emulator_ready = util::file_exists(st.emulator_path);

        std::string sys_root = sdk_root() + "\\system-images";
        for (const auto& api_dir : list_subdirs(sys_root)) {
            std::string api_path = sys_root + "\\" + api_dir;
            for (const auto& tag_dir : list_subdirs(api_path)) {
                std::string tag_path = api_path + "\\" + tag_dir;
                for (const auto& abi_dir : list_subdirs(tag_path)) {
                    if (util::file_exists(tag_path + "\\" + abi_dir + "\\system.img")) {
                        st.installed_images.push_back(api_dir + "/" + tag_dir + "/" + abi_dir);
                    }
                }
            }
        }
        std::sort(st.installed_images.begin(), st.installed_images.end());
        st.all_ready = st.adb_ready && st.emulator_ready
                    && has_image(kDefaultApiLevel, kDefaultInstallTag, "x86_64");
        return st;
    }

    bool has_all_resources() const {
        return util::file_exists(adb_path())
            && util::file_exists(emulator_path())
            && has_image(kDefaultApiLevel, kDefaultInstallTag, "x86_64");
    }

    bool install_all_resources(std::atomic<int>* progress = nullptr,
                               std::string* stage = nullptr,
                               const AppSettings* settings = nullptr,
                               std::mutex* stage_mtx = nullptr,
                               bool force = false,
                               std::string* err = nullptr) {
        if (!install_runtime(progress, stage, settings, stage_mtx, force, err)) return false;
        if (!install_image(kDefaultApiLevel, kDefaultInstallTag,
                           progress, stage, settings, stage_mtx, force, err)) {
            return false;
        }
        // 首次资源拉取时在本地把公用基底建好（不随安装包分发），之后新建实例都从它克隆
        std::string base_err;
        ensure_base("基底·全部游戏", base_err);
        if (progress) *progress = 100;
        return true;
    }

    std::vector<EmulatorInstance> list() const {
        std::lock_guard<std::mutex> lk(mtx_);
        return instances_;
    }

    bool get(const std::string& id, EmulatorInstance& out) const {
        std::lock_guard<std::mutex> lk(mtx_);
        for (const auto& inst : instances_) {
            if (inst.id == id) { out = inst; return true; }
        }
        return false;
    }

    // 托管模拟器的可见窗口（MaaEnd 靠窗口抓图，不用 adb）
    bool window_handle(const std::string& id, HWND& out) const {
        EmulatorInstance inst;
        if (!get(id, inst)) return false;
        std::vector<DWORD> pids;
        if (inst.pid) pids = util::process_tree_pids((DWORD)inst.pid);
        const DWORD listener = tcp_listener_pid(inst.port);
        if (listener) {
            for (DWORD p : util::process_tree_pids(listener)) {
                if (std::find(pids.begin(), pids.end(), p) == pids.end()) pids.push_back(p);
            }
        }
        if (pids.empty()) return false;
        return util::find_window_of_pids(pids, out);
    }

    // 等窗口出现（启动后 UI 要比 adb 早就绪，这里不依赖 boot 完成）
    bool wait_window(const std::string& id, int seconds, HWND& out, std::string& err) {
        const double deadline = util::now_sec() + (double)seconds;
        HWND hwnd = nullptr;
        while (util::now_sec() < deadline) {
            if (window_handle(id, hwnd)) {
                out = hwnd;
                return true;
            }
            EmulatorInstance inst;
            if (get(id, inst) && inst.state == "error") {
                err = inst.last_error.empty() ? "模拟器启动失败" : inst.last_error;
                return false;
            }
            Sleep(400);
        }
        err = "等待模拟器窗口超时（" + std::to_string(seconds) + " 秒）";
        return false;
    }

    bool set_headless(const std::string& id, bool headless) {
        std::lock_guard<std::mutex> lk(mtx_);
        for (auto& i : instances_) {
            if (i.id != id) continue;
            if (i.headless == headless) return true;
            i.headless = headless;
            save_locked();
            return true;
        }
        return false;
    }

    bool find_by_key(const std::string& key, EmulatorInstance& out) const {
        if (key.empty()) return false;
        std::lock_guard<std::mutex> lk(mtx_);
        for (const auto& inst : instances_) {
            if (inst.id == key || inst.name == key) { out = inst; return true; }
        }
        return false;
    }

    // ---------------------------------------------------------------- XML 解析
    static bool resolve_repo_zip(const std::string& xml,
                                 const std::string& package_path,
                                 const std::string& base_url,
                                 bool require_windows_host,
                                 std::string& out_url,
                                 std::string& out_rev) {
        out_url.clear();
        out_rev.clear();

        auto extract_tag = [](const std::string& hay, const std::string& tag, size_t start = 0) -> std::string {
            std::string open = "<" + tag + ">";
            std::string close = "</" + tag + ">";
            size_t b = hay.find(open, start);
            if (b == std::string::npos) return {};
            b += open.size();
            size_t e = hay.find(close, b);
            if (e == std::string::npos) return {};
            return util::trim_ascii(hay.substr(b, e - b));
        };

        std::tuple<int, int, int> best_ver{ -1, -1, -1 };
        int best_chan_score = -1; // channel-0 (stable) 优先
        std::string needle = "path=\"" + package_path + "\"";
        size_t pos = 0;
        while ((pos = xml.find("<remotePackage", pos)) != std::string::npos) {
            size_t tag_end = xml.find('>', pos);
            if (tag_end == std::string::npos) break;
            std::string hdr = xml.substr(pos, tag_end - pos + 1);
            size_t blk_end = xml.find("</remotePackage>", tag_end);
            if (blk_end == std::string::npos) break;
            if (hdr.find(needle) == std::string::npos) {
                pos = blk_end;
                continue;
            }
            std::string blk = xml.substr(tag_end + 1, blk_end - (tag_end + 1));
            pos = blk_end;

            int chan_score = 0;
            if (blk.find("ref=\"channel-0\"") != std::string::npos) chan_score = 2;
            else if (blk.find("<channelRef") == std::string::npos) chan_score = 1;

            std::string rev_blk = extract_tag(blk, "revision");
            int maj = atoi(extract_tag(rev_blk, "major").c_str());
            int min = atoi(extract_tag(rev_blk, "minor").c_str());
            int mic = atoi(extract_tag(rev_blk, "micro").c_str());
            std::tuple<int, int, int> ver{ maj, min, mic };

            std::string arch_zip;
            int best_arch_score = -1;
            size_t ap = 0;
            while ((ap = blk.find("<archive>", ap)) != std::string::npos) {
                size_t ae = blk.find("</archive>", ap);
                if (ae == std::string::npos) break;
                std::string ablk = blk.substr(ap, ae - ap);
                ap = ae;

                std::string host_os = extract_tag(ablk, "host-os");
                std::string host_arch = extract_tag(ablk, "host-arch");
                if (require_windows_host) {
                    if (host_os != "windows") continue;
                    if (!host_arch.empty() && host_arch != "x64") continue;
                } else {
                    if (!host_os.empty() && host_os != "windows") continue;
                }
                std::string u = extract_tag(ablk, "url");
                if (u.empty()) continue;

                int score = (host_os == "windows" ? 2 : 1) + (host_arch == "x64" ? 2 : 0);
                if (score > best_arch_score) {
                    best_arch_score = score;
                    arch_zip = u;
                }
            }
            if (arch_zip.empty()) continue;

            if (chan_score > best_chan_score || (chan_score == best_chan_score && ver > best_ver)) {
                best_chan_score = chan_score;
                best_ver = ver;
                out_rev = std::to_string(maj) + "." + std::to_string(min) + "." + std::to_string(mic);
                if (arch_zip.rfind("http://", 0) == 0 || arch_zip.rfind("https://", 0) == 0) {
                    out_url = arch_zip;
                } else {
                    out_url = base_url + arch_zip;
                }
            }
        }
        return !out_url.empty();
    }

    // ---------------------------------------------------------------- 下载安装运行时
    bool install_runtime(std::atomic<int>* progress = nullptr,
                         std::string* stage = nullptr,
                         const AppSettings* settings = nullptr,
                         std::mutex* stage_mtx = nullptr,
                         bool force = false,
                         std::string* err = nullptr) {
        auto set_stage = [&](const std::string& s) {
            if (!stage) return;
            if (stage_mtx) {
                std::lock_guard<std::mutex> lk(*stage_mtx);
                *stage = s;
            } else {
                *stage = s;
            }
        };
        auto fail = [&](const std::string& why) -> bool {
            set_stage(why);
            if (err) *err = why;
            return false;
        };

        util::ensure_dir(sdk_root() + "\\platforms");
        util::ensure_dir(avd_root());

        bool need_adb = force || !util::file_exists(adb_path());
        bool need_emu = force || !util::file_exists(emulator_path());
        if (!need_adb && !need_emu) {
            if (progress) *progress = 100;
            set_stage("运行时已就绪");
            return true;
        }

        set_stage("获取 Android SDK 目录");
        std::string xml = fetch_catalog(kRepoXmlUrl, settings);
        if (xml.empty()) return fail("获取 SDK 目录失败（请检查网络或代理）");

        std::string tmp = root_ + "\\.tmp_rt_" + util::random_hex(4);
        CoreManager::remove_tree(tmp);
        util::ensure_dir(tmp);
        struct TmpClean {
            std::string p;
            ~TmpClean() { CoreManager::remove_tree(p); }
        } tmp_clean{ tmp };

        if (need_adb) {
            std::string url, rev;
            if (!resolve_repo_zip(xml, "platform-tools", kRepoBaseUrl, true, url, rev)) {
                return fail("解析 platform-tools 下载地址失败");
            }
            set_stage("下载 platform-tools (" + rev + ")");
            std::string zip = tmp + "\\platform-tools.zip";
            if (!download_any(url, zip, progress, settings)) {
                return fail("下载 platform-tools 失败");
            }
            set_stage("解压 platform-tools");
            std::string ext = tmp + "\\pt";
            if (!CoreManager::extract_zip(zip, ext, 300000)) {
                return fail("解压 platform-tools 失败");
            }
            std::string src = util::file_exists(ext + "\\platform-tools\\adb.exe")
                ? (ext + "\\platform-tools")
                : find_dir_containing(ext, "adb.exe");
            if (src.empty()) return fail("platform-tools 包内未找到 adb.exe");
            std::string dst = sdk_root() + "\\platform-tools";
            CoreManager::remove_tree(dst);
            if (!move_or_copy_dir(src, dst)) return fail("安装 platform-tools 失败");
        }

        if (need_emu) {
            std::string url, rev;
            if (!resolve_repo_zip(xml, "emulator", kRepoBaseUrl, true, url, rev)) {
                return fail("解析 Android Emulator 下载地址失败");
            }
            set_stage("下载 Android Emulator (" + rev + ")");
            std::string zip = tmp + "\\emulator.zip";
            if (!download_any(url, zip, progress, settings)) {
                return fail("下载 Android Emulator 失败");
            }
            set_stage("解压 Android Emulator");
            std::string ext = tmp + "\\emu";
            if (!CoreManager::extract_zip(zip, ext, 600000)) {
                return fail("解压 Android Emulator 失败");
            }
            std::string src = util::file_exists(ext + "\\emulator\\emulator.exe")
                ? (ext + "\\emulator")
                : find_dir_containing(ext, "emulator.exe");
            if (src.empty()) return fail("emulator 包内未找到 emulator.exe");
            std::string dst = sdk_root() + "\\emulator";
            CoreManager::remove_tree(dst);
            if (!move_or_copy_dir(src, dst)) return fail("安装 Android Emulator 失败");
        }

        if (!util::file_exists(adb_path()) || !util::file_exists(emulator_path())) {
            return fail("运行时文件校验失败");
        }
        if (progress) *progress = 100;
        set_stage("运行时安装完成");
        return true;
    }

    // ---------------------------------------------------------------- 下载安装系统镜像
    bool install_image(int api_level,
                       const std::string& image_tag,
                       std::atomic<int>* progress = nullptr,
                       std::string* stage = nullptr,
                       const AppSettings* settings = nullptr,
                       std::mutex* stage_mtx = nullptr,
                       bool force = false,
                       std::string* err = nullptr) {
        auto set_stage = [&](const std::string& s) {
            if (!stage) return;
            if (stage_mtx) {
                std::lock_guard<std::mutex> lk(*stage_mtx);
                *stage = s;
            } else {
                *stage = s;
            }
        };
        auto fail = [&](const std::string& why) -> bool {
            set_stage(why);
            if (err) *err = why;
            return false;
        };

        std::string tag = image_tag.empty() ? "google_apis" : image_tag;
        if (!force && has_image(api_level, tag, "x86_64")) {
            if (progress) *progress = 100;
            set_stage("系统镜像已存在");
            return true;
        }

        std::string xml_url, base_url;
        if (tag == "default") {
            xml_url = kAospSysImgXmlUrl;
            base_url = kAospSysImgBaseUrl;
        } else if (tag == "google_apis_playstore") {
            xml_url = kPlaystoreSysImgXmlUrl;
            base_url = kPlaystoreSysImgBaseUrl;
        } else {
            xml_url = kGoogleSysImgXmlUrl;
            base_url = kGoogleSysImgBaseUrl;
        }
        std::string pkg_path = "system-images;android-" + std::to_string(api_level) + ";" + tag + ";x86_64";

        set_stage("获取系统镜像目录");
        std::string xml = fetch_catalog(xml_url, settings);
        if (xml.empty()) return fail("获取系统镜像目录失败");

        std::string url, rev;
        if (!resolve_repo_zip(xml, pkg_path, base_url, false, url, rev)) {
            return fail("未找到系统镜像: " + pkg_path);
        }

        std::string tmp = root_ + "\\.tmp_img_" + util::random_hex(4);
        CoreManager::remove_tree(tmp);
        util::ensure_dir(tmp);
        struct TmpClean {
            std::string p;
            ~TmpClean() { CoreManager::remove_tree(p); }
        } tmp_clean{ tmp };

        set_stage("下载系统镜像 Android " + std::to_string(api_level) + " (" + tag + " r" + rev + ")");
        std::string zip = tmp + "\\sysimg.zip";
        if (!download_any(url, zip, progress, settings)) {
            return fail("下载系统镜像失败");
        }

        set_stage("解压系统镜像");
        std::string ext = tmp + "\\extract";
        if (!CoreManager::extract_zip(zip, ext, 900000)) {
            return fail("解压系统镜像失败");
        }

        std::string src = find_dir_containing(ext, "system.img");
        if (src.empty()) return fail("镜像包内未找到 system.img");

        std::string dst = system_image_dir(api_level, tag, "x86_64");
        util::ensure_dir(util::parent_dir(dst));
        CoreManager::remove_tree(dst);
        if (!move_or_copy_dir(src, dst) || !util::file_exists(dst + "\\system.img")) {
            return fail("安装系统镜像目录失败");
        }

        if (progress) *progress = 100;
        set_stage("系统镜像安装完成");
        return true;
    }

    // ---------------------------------------------------------------- 实例 CRUD
    EmulatorInstance create(const std::string& name,
                            int api_level = 33,
                            const std::string& image_tag = "google_apis",
                            int cpu_cores = 4,
                            int ram_mb = 4096,
                            int width = 1280,
                            int height = 720,
                            int dpi = 240,
                            bool headless = false,
                            const std::string& gpu_mode = "auto",
                            const std::string& game = "", int disk_mb = 32768) {
        EmulatorInstance inst;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            inst.id = "emu-" + util::random_hex(3);
            // 选了游戏就用游戏名当默认名字（重复时补短 ID），比「模拟器-3b8bea」好认
            inst.game = find_game_preset(game) ? game : std::string();
            if (!name.empty()) {
                inst.name = name;
            } else if (const auto* gp = find_game_preset(inst.game)) {
                inst.name = gp->label;
                for (const auto& other : instances_) {
                    if (other.name == inst.name) { inst.name += "-" + inst.id.substr(4, 4); break; }
                }
            } else {
                inst.name = "模拟器-" + inst.id.substr(4);
            }
            inst.api_level = api_level > 0 ? api_level : kDefaultApiLevel;
            inst.image_tag = image_tag.empty() ? kDefaultImageTag : image_tag;
            inst.abi = "x86_64";
            inst.port = allocate_port_locked();
            if (inst.port == 0) {
                // 5554-5680 全被占用（可能被其他模拟器占着），不抢端口也不复用
                inst.id.clear();
                return inst;
            }
            inst.cpu_cores = std::clamp(cpu_cores, 1, 16);
            inst.ram_mb = std::clamp(ram_mb, 1024, 32768);
            // 基座要同时装两个游戏（方舟 17GB + 终末地），留足解压余量，默认 64GB
            inst.disk_mb = std::clamp(disk_mb > 0 ? disk_mb : 65536, 8192, 262144);
            inst.width = std::clamp(width, 480, 3840);
            inst.height = std::clamp(height, 480, 2160);
            inst.dpi = std::clamp(dpi, 120, 640);
            inst.gpu_mode = gpu_mode.empty() ? "auto" : gpu_mode;
            inst.headless = headless;
            inst.created_at = util::now_sec();
            write_avd_files_locked(inst);
            instances_.push_back(inst);
            save_locked();
        }
        return inst;
    }

    // 唯一的默认基底：优先标记为 is_base 且带游戏的实例
    std::string default_base_id() const {
        std::lock_guard<std::mutex> lk(mtx_);
        for (const auto& x : instances_) {
            if (x.is_base && !x.game.empty()) return x.id;
        }
        for (const auto& x : instances_) {
            if (x.is_base) return x.id;
        }
        return {};
    }

    // 资源下载阶段就把公用基底备好：没有基底时建一个装好 APK 的空载基底并标记。
    // 返回基底 id（可能是已存在的），失败返回空。
    std::string ensure_base(const std::string& name, std::string& err) {
        const std::string have = default_base_id();
        if (!have.empty()) return have;
        EmulatorInstance inst = create(name, kDefaultApiLevel, kDefaultImageTag, 4, 3072,
                                       1280, 720, 240, /*headless=*/true, "host", "");
        if (inst.id.empty()) { err = "创建基底实例失败（端口耗尽？）"; return {}; }
        if (!set_base(inst.id, true, err)) { return {}; }
        return inst.id;
    }

    // 把一个实例设为/取消「基底镜像」。同一种游戏只允许一个基底，
    // 这样新建实例时下拉不会出现一堆同名候选。
    bool set_base(const std::string& id, bool on, std::string& err) {
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = std::find_if(instances_.begin(), instances_.end(),
                               [&](const EmulatorInstance& x) { return x.id == id; });
        if (it == instances_.end()) { err = "模拟器实例不存在: " + id; return false; }
        if (on && it->is_base) return true;
        if (on) {
            for (auto& other : instances_) {
                if (other.id == it->id) continue;
                // 同一游戏只保留一个基底；不同游戏的基底互不影响（最多两个）
                if (other.is_base && other.game == it->game) {
                    other.is_base = false;
                }
            }
        }
        it->is_base = on;
        save_locked();
        return true;
    }

    // 从现有实例（通常是装好游戏并完成热更的基础镜像）克隆一个新实例。
    // 大尺寸 userdata-qemu.img 用硬链接共享，真正占用空间的 qcow2 覆盖层整份复制。
    // 克隆基底：cpu/ram/分辨率/无头 允许覆盖（0 或 false 表示沿用基底的）
    EmulatorInstance clone_from(const std::string& src_id, const std::string& name,
                                std::string& err, int cpu_cores = 0, int ram_mb = 0,
                                int width = 0, int height = 0, int headless = -1) {
        EmulatorInstance src, inst;
        if (!get(src_id, src)) { err = "基础镜像实例不存在: " + src_id; return inst; }
        if (src.state == "running" || src.state == "starting") {
            err = "基础镜像正在运行，请先停止再克隆";
            return inst;
        }
        const std::string src_dir = avd_root() + "\\" + src_id + ".avd";
        std::string src_ov = src_dir + "\\userdata-qemu.img.qcow2";
        std::string src_raw = src_dir + "\\userdata-qemu.img";
        if (!util::file_exists(src_ov)) { err = "基础镜像没有数据盘（userdata-qemu.img.qcow2）"; return inst; }
        {
            std::lock_guard<std::mutex> lk(mtx_);
            inst.id = "emu-" + util::random_hex(3);
            inst.name = name.empty() ? (src.name + "-副本") : name;
            for (const auto& other : instances_) {
                if (other.name == inst.name) { inst.name += "-" + inst.id.substr(4, 4); break; }
            }
            inst.api_level = src.api_level;
            inst.image_tag = src.image_tag;
            inst.abi = src.abi;
            inst.game = src.game;
            inst.port = allocate_port_locked();
            if (inst.port == 0) { err = "没有可用端口"; inst.id.clear(); return inst; }
            inst.cpu_cores = cpu_cores > 0 ? std::clamp(cpu_cores, 1, 16) : src.cpu_cores;
            inst.ram_mb = ram_mb > 0 ? std::clamp(ram_mb, 1024, 32768) : src.ram_mb;
            inst.disk_mb = src.disk_mb;
            inst.width = width > 0 ? std::clamp(width, 480, 3840) : src.width;
            inst.height = height > 0 ? std::clamp(height, 480, 2160) : src.height;
            inst.dpi = src.dpi;
            inst.gpu_mode = src.gpu_mode;
            inst.headless = headless < 0 ? src.headless : (headless != 0);
            inst.template_id = src_id;
            inst.created_at = util::now_sec();
            write_avd_files_locked(inst);
        }
        const std::string dst_dir = avd_root() + "\\" + inst.id + ".avd";
        const std::string dst_raw = dst_dir + "\\userdata-qemu.img";
        // 整目录复制：qcow2 覆盖层之外还有 encryptionkey.img / cache.img / version_num.cache 等，
        // 少一个就起不来（实测只拷覆盖层会卡在 init 早期）。
        std::error_code ec;
        {
            const std::wstring wsrc = util::utf8_to_wide(src_dir);
            const std::wstring wdst = util::utf8_to_wide(dst_dir);
            for (const auto& entry : std::filesystem::directory_iterator(wsrc, ec)) {
                const std::wstring name = entry.path().filename().wstring();
                if (name == L"userdata-qemu.img" || name == L"config.ini" ||
                    name == L"multiinstance.lock" || name == L"hardware-qemu.ini.lock" ||
                    name == L"hardware-qemu.ini") {
                    continue;
                }
                if (entry.is_directory(ec)) {
                    std::filesystem::copy(entry.path(), wdst + L"\\" + name,
                                          std::filesystem::copy_options::recursive |
                                              std::filesystem::copy_options::overwrite_existing,
                                          ec);
                } else {
                    std::filesystem::copy_file(entry.path(), wdst + L"\\" + name,
                                               std::filesystem::copy_options::overwrite_existing,
                                               ec);
                }
                if (ec) break;
            }
        }
        const std::string dst_ov = dst_dir + "\\userdata-qemu.img.qcow2";
        if (ec || !util::file_exists(dst_ov)) {
            std::filesystem::remove_all(util::utf8_to_wide(dst_dir), ec);
            err = "复制基础镜像数据盘失败（磁盘空间不足？）";
            inst.id.clear();
            return inst;
        }
        // 数据盘必须真的带过来：源覆盖层为空 / 复制成 0 字节时，克隆出来是空系统（没有游戏），
        // 之前这种现象会"克隆成功但里面什么都没有"，所以这里直接判失败。
        {
            std::error_code sz_ec;
            const auto src_sz = std::filesystem::file_size(util::utf8_to_wide(src_ov), sz_ec);
            const auto dst_sz = std::filesystem::file_size(util::utf8_to_wide(dst_ov), sz_ec);
            if (src_sz < 16ull * 1024 * 1024 || dst_sz != src_sz) {
                std::filesystem::remove_all(util::utf8_to_wide(dst_dir), ec);
                err = "基础镜像没有可用的数据盘（" + std::to_string(src_sz / (1024ull * 1024ull)) +
                      "MB）；请先在该实例里装好游戏并正常关机";
                inst.id.clear();
                return inst;
            }
        }
        // 原始 32GB raw 只是稀疏初始化盘，硬链接共享即可，不占额外空间
        if (!CreateHardLinkW(util::utf8_to_wide(dst_raw).c_str(),
                             util::utf8_to_wide(src_raw).c_str(), nullptr)) {
            CopyFileW(util::utf8_to_wide(src_raw).c_str(), util::utf8_to_wide(dst_raw).c_str(), FALSE);
        }
        std::lock_guard<std::mutex> lk(mtx_);
        instances_.push_back(inst);
        save_locked();
        return inst;
    }

    bool remove(const std::string& id) {
        EmulatorInstance cur;
        if (!get(id, cur)) return false;
        std::string err;
        if (!stop(id, err)) return false;

        std::lock_guard<std::mutex> lk(mtx_);
        auto it = std::find_if(instances_.begin(), instances_.end(), [&](const EmulatorInstance& x) {
            return x.id == id;
        });
        if (it == instances_.end() || it->state != "stopped") return false;
        auto fail = [&](std::string message) {
            it->state = "error";
            it->last_error = std::move(message);
            return false;
        };
        const std::string dir = avd_root() + "\\" + id + ".avd";
        CoreManager::remove_tree(dir);
        if (GetFileAttributesW(util::utf8_to_wide(dir).c_str()) != INVALID_FILE_ATTRIBUTES) {
            return fail("无法删除模拟器目录: " + dir);
        }
        const DWORD dir_err = GetLastError();
        if (dir_err != ERROR_FILE_NOT_FOUND && dir_err != ERROR_PATH_NOT_FOUND) {
            return fail("无法确认模拟器目录已删除: " + dir);
        }
        const std::string ini = avd_root() + "\\" + id + ".ini";
        if (!DeleteFileW(util::utf8_to_wide(ini).c_str())) {
            const DWORD ini_err = GetLastError();
            if (ini_err != ERROR_FILE_NOT_FOUND && ini_err != ERROR_PATH_NOT_FOUND) {
                return fail("无法删除模拟器配置: " + ini);
            }
        }
        instances_.erase(it);
        save_locked();
        return true;
    }

    // ---------------------------------------------------------------- 生命周期控制
    bool start(const std::string& id, std::string& err) {
        err.clear();
        // 只判断目标实例是否已有进程；ADB 就绪和网络适配由独立路径处理。
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = std::find_if(instances_.begin(), instances_.end(), [&](const EmulatorInstance& x) {
            return x.id == id;
        });
        if (it == instances_.end()) {
            err = "模拟器实例不存在: " + id;
            return false;
        }
        auto& inst = *it;
        inst.route_ok = false;   // 新进程 = 新开机，路由要重新确认
        auto fail = [&](std::string message) {
            err = std::move(message);
            inst.state = "error";
            inst.adb_online = false;
            inst.last_error = err;
            return false;
        };
        if (!util::file_exists(emulator_path())) {
            return fail("Android Emulator 运行时未安装");
        }
        if (!has_image(inst.api_level, inst.image_tag, inst.abi)) {
            return fail("系统镜像未下载: " + inst.image_key());
        }

        const DWORD listener = tcp_listener_pid(inst.port);
        // 优先检查实际监听者，不能让一个仍存活的 launcher 掩盖外部端口占用。
        if (listener != 0 && !is_managed_emulator_pid(listener)) {
            return fail("端口 " + std::to_string(inst.port) + " 已被其他程序占用，无法启动");
        }
        // launcher 可能还没绑定端口，也可能和实际监听的 QEMU 是不同进程。
        const bool tracked = inst.pid != 0 && (inst.pid == listener || is_managed_emulator_pid(inst.pid));
        const DWORD existing_pid = tracked ? inst.pid : listener;
        if (existing_pid != 0) {
            if (listener == 0 || inst.pid != existing_pid || inst.state != "running") {
                inst.pid = existing_pid;
                inst.state = "starting";
                inst.adb_online = false;
            }
            inst.last_error.clear();
            return true;
        }

        util::ensure_dir(sdk_root() + "\\platforms");
        write_avd_files_locked(inst);

        std::wstring cmd = L"\"" + util::utf8_to_wide(emulator_path()) + L"\""
            + L" -avd " + util::utf8_to_wide(inst.id)
            + L" -port " + std::to_wstring(inst.port)
            + L" -no-boot-anim"
            + L" -gpu " + util::utf8_to_wide(resolve_gpu_mode(inst))
            + L" -no-snapshot-save";
        if (inst.headless) cmd += L" -no-window -no-audio";

        std::vector<wchar_t> env = build_emulator_env();
        std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
        cmd_buf.push_back(L'\0');

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = inst.headless ? SW_HIDE : SW_SHOWNORMAL;
        PROCESS_INFORMATION pi{};
        std::wstring wdir = util::utf8_to_wide(sdk_root() + "\\emulator");

        DWORD flags = CREATE_UNICODE_ENVIRONMENT | (inst.headless ? CREATE_NO_WINDOW : 0);
        if (!CreateProcessW(nullptr, cmd_buf.data(), nullptr, nullptr, FALSE,
                            flags, env.data(), wdir.c_str(), &si, &pi)) {
            return fail("启动 emulator.exe 失败 err=" + std::to_string(GetLastError()));
        }
        inst.pid = (uint32_t)pi.dwProcessId;
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        inst.state = "starting";
        inst.adb_online = false;
        inst.last_error.clear();
        return true;
    }

    bool wait_boot(const std::string& id, int timeout_sec, std::string& err) {
        err.clear();
        if (!util::file_exists(adb_path())) {
            err = "adb.exe 未就绪";
            return false;
        }
        EmulatorInstance inst;
        if (!get(id, inst)) {
            err = "模拟器实例不存在: " + id;
            return false;
        }
        if (timeout_sec < 10) timeout_sec = 10;
        if (timeout_sec > 600) timeout_sec = 600;

        const double t0 = util::now_sec();
        while (util::now_sec() - t0 < (double)timeout_sec) {
            const DWORD listener = tcp_listener_pid(inst.port);
            if (listener != 0 && !is_managed_emulator_pid(listener)) {
                err = "端口 " + std::to_string(inst.port) + " 已被其他程序占用，无法等待开机";
                set_instance_error(id, err);
                return false;
            }
            std::string out;
            std::wstring cmd = L"\"" + util::utf8_to_wide(adb_path()) + L"\" -s "
                + util::utf8_to_wide(inst.adb_serial()) + L" shell getprop sys.boot_completed";
            if (listener != 0 && util::run_capture(cmd, out, 4000)) {
                if (util::trim_ascii(out) == "1" && tcp_listener_pid(inst.port) == listener
                    && is_managed_emulator_pid(listener)) {
                    ensure_guest_route(inst);   // eth0 默认路由：缺了游戏会报「资源载入异常 1103」
                    const bool net_ok = provision_cn_network_check(inst);
                    std::lock_guard<std::mutex> lk(mtx_);
                    for (auto& x : instances_) {
                        if (x.id == id) {
                            x.state = "running";
                            x.adb_online = true;
                            x.cn_net_ok = net_ok;
                            x.last_error.clear();
                            save_locked();
                            break;
                        }
                    }
                    return true;
                }
            }
            if (get(id, inst) && inst.pid != 0 && !is_pid_alive(inst.pid)) {
                err = "模拟器进程在启动期间退出 (pid=" + std::to_string(inst.pid) + ")";
                set_instance_error(id, err);
                return false;
            }
            Sleep(1500);
        }
        err = "等待模拟器开机超时 (" + std::to_string(timeout_sec) + "s)";
        set_instance_error(id, err);
        return false;
    }

    // 克隆实例首启清掉从基底继承的账号（只删 SDK 账号缓存，不动游戏资源）
    bool clear_clone_account(const EmulatorInstance& inst) {
        std::string out;
        auto sh = [&](const char* args) {
            util::run_capture(adb_shell(inst, args), out, 5000);
            return out;
        };
        if (sh("id").find("uid=0") == std::string::npos) {
            std::string ignored;
            const std::wstring adb_root = L"\"" + util::utf8_to_wide(adb_path()) + L"\" -s " +
                                          util::utf8_to_wide(inst.adb_serial()) + L" root";
            util::run_capture(adb_root, ignored, 10000);
            for (int i = 0; i < 10; ++i) {
                Sleep(700);
                if (sh("id").find("uid=0") != std::string::npos) break;
            }
        }
        sh("am force-stop com.hypergryph.arknights");
        static const char* kPrefs =
            "rm -f /data/data/com.hypergryph.arknights/shared_prefs/HypergryphSdkPreferences.xml"
            " /data/data/com.hypergryph.arknights/shared_prefs/21d2033cc0f74ca2213fca2d4cc634a9.xml";
        sh(kPrefs);
        const std::string left = sh("ls /data/data/com.hypergryph.arknights/shared_prefs");
        const bool ok = left.find("HypergryphSdkPreferences") == std::string::npos;
        util::trace(std::string("clone account clean ") + (ok ? "ok" : "fail"));
        return ok;
    }

    // 这版镜像（API 31 google_apis）的 Wi-Fi 连不上（无 wlan0），上网只走 eth0；
    // 但开机后 eth0 只有 10.0.0.0/8 链路路由，没有默认路由，于是 DNS/HTTP 全废，
    // 游戏表现为「资源载入异常 1103」。这里补一条默认路由，DNS 随之可用。
    bool ensure_guest_route(const EmulatorInstance& inst, bool force = false) {
        std::string out;
        auto sh = [&](const char* args, DWORD ms) -> bool {
            out.clear();
            return util::run_capture(adb_shell(inst, args), out, ms);
        };
        auto has_default = [&]() {
            return sh("ip route show default", 4000) &&
                   util::trim_ascii(out).find("default") != std::string::npos;
        };
        if (!force && has_default()) return true;

        // 改路由要 root；adb root 是**主机侧**命令（不是 adb shell root），会重启 adbd
        if (!sh("id", 4000) || out.find("uid=0") == std::string::npos) {
            std::string ignored;
            const std::wstring adb_root = L"\"" + util::utf8_to_wide(adb_path()) + L"\" -s " +
                                          util::utf8_to_wide(inst.adb_serial()) + L" root";
            util::run_capture(adb_root, ignored, 10000);
            bool rooted = false;
            for (int i = 0; i < 12 && !rooted; ++i) {
                Sleep(700);
                rooted = sh("id", 4000) && out.find("uid=0") != std::string::npos;
            }
            if (!rooted) {
                // Play 版镜像是 production builds，adb root 不可用；这类镜像由 netd 管理
                // 按网络路由，主表里没有 default 也能正常上网，别当成失败反复重试
                util::trace("guest route ensure skipped: adb root unavailable");
                return true;
            }
        }
        // 私密 DNS 在模拟器里常解析失败，关掉，走 DHCP DNS
        sh("settings put global private_dns_mode off", 4000);
        // 接口名随镜像版本变：API 31 用 eth0，API 35 用 wlan0（10.0.2.x），都试一遍
        bool ok = false;
        for (int i = 0; i < 3 && !ok; ++i) {
            for (const char* dev : { "wlan0", "eth0" }) {
                sh((std::string("ip route add default via 10.0.2.2 dev ") + dev).c_str(), 5000);
                if (has_default()) { ok = true; break; }
            }
            if (!ok) Sleep(500);
        }
        util::trace(std::string("guest route ensure ") + (ok ? "ok" : "fail") + " [" +
                    util::trim_ascii(out) + "]");
        return ok;
    }

    // CN 网络下 Android 默认校验端点 (connectivitycheck.gstatic.com) 不可达，
    // 设备会一直判定「已连接但无互联网」，国服游戏（如明日方舟）的下载器会因此报
    // 206/207、配置拉取报错。开机后把校验端点指到 CN 可达的 204 镜像（USTC），
    // 让 NetworkMonitor 校验通过。幂等：已是目标值则不重复写；失败静默。
    bool provision_cn_network_check(const EmulatorInstance& inst, bool force = false) {
        static const char* kPortal = "http://204.ustclug.org/generate_204";
        if (!force) {
            std::string cur;
            if (util::run_capture(adb_shell(inst, "settings get global captive_portal_http_url"), cur, 4000)
                && util::trim_ascii(cur) == kPortal) {
                return true;
            }
        }
        static const char* kPortalCmds[] = {
            "settings put global captive_portal_http_url http://204.ustclug.org/generate_204",
            "settings put global captive_portal_https_url https://204.ustclug.org/generate_204",
            "settings put global captive_portal_fallback_url http://204.ustclug.org/generate_204",
            "settings put global captive_portal_other_fallback_url http://204.ustclug.org/generate_204",
            "settings put global captive_portal_use_https 0",
        };
        bool ok = true;
        for (const char* a : kPortalCmds) {
            std::string out;
            if (!util::run_capture(adb_shell(inst, a), out, 4000)) ok = false;
        }
        return ok;
    }

    std::wstring adb_shell(const EmulatorInstance& inst, const std::string& args) {
        return L"\"" + util::utf8_to_wide(adb_path()) + L"\" -s "
            + util::utf8_to_wide(inst.adb_serial()) + L" shell " + util::utf8_to_wide(args);
    }

    // 设备内域名解析是否正常。模拟器长时间高负载运行后，slirp 的 DNS 转发会失效：
    // 内网/公网 IP 都通、但所有域名解析失败，游戏侧表现为「获取游戏配置失败」「206」。
    bool guest_dns_ok(const EmulatorInstance& inst, const std::string& host) {
        std::string out;
        if (!util::run_capture(adb_shell(inst, "ping -c 1 -W 3 " + host), out, 15000)) return false;
        if (out.find("unknown host") != std::string::npos) return false;
        if (out.find("bad address") != std::string::npos) return false;
        return true;
    }

public:
    // 修复模拟器内网络（用户可见的一键自救）：重写国内校验端点 → 重启 Wi-Fi →
    // 复测域名解析；仍失败且允许时重启实例（userdata 保留，已下载资源不丢）。
    bool net_repair(const std::string& id, bool restart_if_needed, bool& dns_ok,
                    bool& restarted, std::string& err) {
        err.clear();
        dns_ok = false;
        restarted = false;
        EmulatorInstance inst;
        if (!get(id, inst)) { err = "模拟器实例不存在: " + id; return false; }
        if (!is_pid_alive(inst.pid) && inst.pid != 0) { err = "模拟器进程未运行: " + id; return false; }
        refresh_status();
        if (!get(id, inst)) { err = "模拟器实例不存在: " + id; return false; }
        if (!inst.adb_online) { err = "adb 未连接，请先启动实例"; return false; }

        provision_cn_network_check(inst, true);
        // 不再盲切 Wi-Fi：这版镜像没有 wlan0，关掉 Wi-Fi 会让设备彻底失去默认网络
        ensure_guest_route(inst, true);
        std::string out;
        for (int i = 0; i < 6 && !dns_ok; ++i) {
            Sleep(4000);
            dns_ok = guest_dns_ok(inst, "www.baidu.com");
        }

        if (!dns_ok && restart_if_needed) {
            std::string rerr;
            if (stop(id, rerr) && start(id, rerr) && wait_boot(id, 180, rerr)) {
                restarted = true;
                if (get(id, inst)) {
                    provision_cn_network_check(inst, true);
                    for (int i = 0; i < 6 && !dns_ok; ++i) {
                        Sleep(4000);
                        dns_ok = guest_dns_ok(inst, "www.baidu.com");
                    }
                }
            } else {
                err = "重启实例失败: " + rerr;
            }
        }

        {
            std::lock_guard<std::mutex> lk(mtx_);
            for (auto& x : instances_) {
                if (x.id == id) { x.cn_net_ok = dns_ok; break; }
            }
            save_locked();
        }
        return err.empty();
    }

    bool stop(const std::string& id, std::string& err) {
        err.clear();
        EmulatorInstance inst;
        if (!get(id, inst)) {
            err = "模拟器实例不存在: " + id;
            return false;
        }

        auto fail = [&](std::string message) {
            err = std::move(message);
            set_instance_error(id, err);
            return false;
        };
        const DWORD listener = tcp_listener_pid(inst.port);
        if (listener != 0 && !is_managed_emulator_pid(listener)) {
            return fail("端口 " + std::to_string(inst.port) + " 已被其他程序占用，无法安全停止");
        }
        if (listener != 0 && util::file_exists(adb_path())) {
            std::string out, eout;
            std::wstring cmd = L"\"" + util::utf8_to_wide(adb_path()) + L"\" -s "
                + util::utf8_to_wide(inst.adb_serial()) + L" emu kill";
            util::run_capture(cmd, out, 5000, &eout);
        }

        // 只等待/终止已经核实为托管模拟器的进程；核实和终止使用同一个句柄。
        const DWORD pids[] = { listener, inst.pid == listener ? 0 : inst.pid };
        for (DWORD pid : pids) {
            if (pid == 0) continue;
            HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE,
                                    FALSE, pid);
            if (!hp) {
                if (GetLastError() == ERROR_INVALID_PARAMETER) continue; // 已退出
                return fail("无法打开模拟器进程以停止 (pid=" + std::to_string(pid) + ")");
            }
            if (!is_managed_emulator_process(hp)) {
                CloseHandle(hp);
                continue; // 不能终止被其他进程复用的 PID
            }
            DWORD wr = WaitForSingleObject(hp, 8000);
            if (wr == WAIT_TIMEOUT) {
                TerminateProcess(hp, 0);
                wr = WaitForSingleObject(hp, 2000);
            }
            CloseHandle(hp);
            if (wr != WAIT_OBJECT_0) {
                return fail("模拟器进程未能停止 (pid=" + std::to_string(pid) + ")");
            }
        }
        if (tcp_listener_pid(inst.port) != 0) {
            return fail("停止后端口 " + std::to_string(inst.port) + " 仍有监听");
        }

        std::lock_guard<std::mutex> lk(mtx_);
        for (auto& x : instances_) {
            if (x.id == id) {
                x.pid = 0;
                x.state = "stopped";
                x.adb_online = false;
                x.last_error.clear();
                break;
            }
        }
        return true;
    }

    bool restart(const std::string& id, std::string& err) {
        if (!stop(id, err)) return false;
        Sleep(500);
        return start(id, err);
    }

    bool install_apk(const std::string& id, const std::string& apk_path, std::string& err) {
        err.clear();
        if (!util::file_exists(adb_path())) { err = "adb.exe 未安装"; return false; }
        if (!util::file_exists(apk_path)) { err = "APK 文件不存在: " + apk_path; return false; }
        EmulatorInstance inst;
        if (!get(id, inst)) { err = "模拟器实例不存在: " + id; return false; }

        std::string out, ebuf;
        std::wstring cmd = L"\"" + util::utf8_to_wide(adb_path()) + L"\" -s "
            + util::utf8_to_wide(inst.adb_serial()) + L" install -r \""
            + util::utf8_to_wide(apk_path) + L"\"";
        if (!util::run_capture(cmd, out, 120000, &ebuf)) {
            err = "adb install 执行超时或无输出";
            return false;
        }
        if (out.find("Success") == std::string::npos) {
            // adb 的失败详情通常走 stderr（INSTALL_FAILED_* 等），stderr 优先
            std::string e = util::trim_ascii(ebuf);
            std::string o = util::trim_ascii(out);
            if (e.empty()) err = o;
            else if (o.empty()) err = e;
            else err = e + " | " + o;
            return false;
        }
        return true;
    }

    void refresh_status() {
        std::vector<EmulatorInstance> snap;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            snap = instances_;
        }
        if (snap.empty()) return;

        std::map<std::string, std::string> adb_states;
        if (util::file_exists(adb_path())) {
            std::string out;
            if (util::run_capture(L"\"" + util::utf8_to_wide(adb_path()) + L"\" devices", out, 5000)) {
                size_t pos = 0;
                while (pos < out.size()) {
                    size_t nl = out.find('\n', pos);
                    std::string line = util::trim_ascii(out.substr(pos, nl == std::string::npos
                                                                   ? std::string::npos : nl - pos));
                    pos = (nl == std::string::npos) ? out.size() : nl + 1;
                    size_t tab = line.find('\t');
                    if (tab == std::string::npos) continue;
                    adb_states[line.substr(0, tab)] = line.substr(tab + 1);
                }
            }
        }

        std::vector<EmulatorInstance> need_net;
        std::vector<EmulatorInstance> need_route;
        std::vector<EmulatorInstance> need_acct_clean;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            for (auto& x : instances_) {
                bool alive = x.pid != 0 && is_pid_alive(x.pid);
                if (!alive) x.pid = 0;
                // 被动刷新不抹掉显式启动/等待失败；成功重试或停止才更新状态。
                if (x.state == "error") continue;
                auto it = adb_states.find(x.adb_serial());
                std::string adb_st = (it != adb_states.end()) ? it->second : "";
                // device/offline 都须核实本地监听进程；序列号相同不代表归属相同。
                const bool owned = (adb_st == "device" || adb_st == "offline") && port_owned_by_us(x.port);
                x.adb_online = owned && adb_st == "device";
                if (x.adb_online) {
                    x.state = "running";
                    // eth0 默认路由：每次开机都要确认一次，缺了游戏会报「资源载入异常 1103」
                    if (!x.route_ok) need_route.push_back(x);
                    // 克隆实例（有 template_id）首启要把继承来的账号清掉
                    if (!x.template_id.empty() && !x.account_cleared) need_acct_clean.push_back(x);
                    // 任何启动路径（GUI/CLI/守护）只要设备上线，就补一次国内校验端点适配
                    if (!x.cn_net_ok) need_net.push_back(x);
                } else if (alive || owned) {
                    x.state = "starting";
                } else {
                    x.state = "stopped";
                }
            }
        }

        for (auto& inst : need_acct_clean) {
            const bool ok = clear_clone_account(inst);
            std::lock_guard<std::mutex> lk(mtx_);
            for (auto& x : instances_) {
                if (x.id == inst.id) { x.account_cleared = ok; break; }
            }
            save_locked();
        }

        for (auto& inst : need_route) {
            const bool ok = ensure_guest_route(inst);
            std::lock_guard<std::mutex> lk(mtx_);
            for (auto& x : instances_) {
                if (x.id == inst.id) { x.route_ok = ok; break; }
            }
        }

        for (auto& inst : need_net) {
            const bool ok = provision_cn_network_check(inst);
            std::lock_guard<std::mutex> lk(mtx_);
            for (auto& x : instances_) {
                if (x.id == inst.id) { x.cn_net_ok = ok; break; }
            }
            save_locked();
        }
    }

private:
    static bool is_pid_alive(uint32_t pid) {
        if (pid == 0) return false;
        HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!hp) return false;
        DWORD ec = 0;
        BOOL ok = GetExitCodeProcess(hp, &ec);
        CloseHandle(hp);
        return ok && ec == STILL_ACTIVE;
    }

    static std::vector<std::string> list_subdirs(const std::string& dir) {
        std::vector<std::string> out;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(util::utf8_to_wide(dir + "\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return out;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            out.push_back(util::wide_to_utf8(fd.cFileName));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        return out;
    }

    static std::string find_dir_containing(const std::string& root, const std::string& target_file) {
        if (util::file_exists(root + "\\" + target_file)) return root;
        for (const auto& sub : list_subdirs(root)) {
            std::string hit = find_dir_containing(root + "\\" + sub, target_file);
            if (!hit.empty()) return hit;
        }
        return {};
    }

    static bool move_or_copy_dir(const std::string& src, const std::string& dst) {
        if (MoveFileExW(util::utf8_to_wide(src).c_str(),
                        util::utf8_to_wide(dst).c_str(),
                        MOVEFILE_REPLACE_EXISTING)) {
            return true;
        }
        return CoreManager::copy_tree(src, dst);
    }

    // ---------------------------------------------------------------- 端口归属
    // 找出监听某端口的进程（没有则 0）。用来判断端口是不是我们自己的模拟器在占。
    static DWORD tcp_listener_pid(int port) {
        DWORD size = 0;
        if (GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET,
                                TCP_TABLE_OWNER_PID_LISTENER, 0) != ERROR_INSUFFICIENT_BUFFER) {
            return 0;
        }
        std::vector<unsigned char> buf(size);
        auto* tbl = reinterpret_cast<PMIB_TCPTABLE_OWNER_PID>(buf.data());
        if (GetExtendedTcpTable(tbl, &size, FALSE, AF_INET,
                                TCP_TABLE_OWNER_PID_LISTENER, 0) != NO_ERROR) {
            return 0;
        }
        for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
            const auto& row = tbl->table[i];
            const int local = (int)(((row.dwLocalPort & 0xFF) << 8) | ((row.dwLocalPort >> 8) & 0xFF));
            if (local == port) return row.dwOwningPid;
        }
        return 0;
    }

    // 端口上的监听进程是不是本托管目录下的模拟器（防止把外部模拟器当成自己的）
    bool port_owned_by_us(int port) const {
        return is_managed_emulator_pid(tcp_listener_pid(port));
    }

    bool is_managed_emulator_pid(DWORD pid) const {
        if (pid == 0) return false;
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!h) return false;
        const bool owned = is_managed_emulator_process(h);
        CloseHandle(h);
        return owned;
    }

    bool is_managed_emulator_process(HANDLE h) const {
        wchar_t buf[1024] = {};
        DWORD n = (DWORD)(sizeof(buf) / sizeof(buf[0]));
        DWORD exit_code = 0;
        const bool ok = QueryFullProcessImageNameW(h, 0, buf, &n) != 0
            && GetExitCodeProcess(h, &exit_code) && exit_code == STILL_ACTIVE;
        if (!ok) return false;
        std::wstring img(buf, n);
        std::wstring dir = util::utf8_to_wide(sdk_root() + "\\emulator\\");
        std::transform(img.begin(), img.end(), img.begin(), ::towlower);
        std::transform(dir.begin(), dir.end(), dir.begin(), ::towlower);
        if (img.rfind(dir, 0) != 0) return false;
        const auto name = img.substr(img.find_last_of(L'\\') + 1);
        return img == dir + L"emulator.exe" || name.rfind(L"qemu-system-", 0) == 0;
    }

    int allocate_port_locked() const {
        std::set<int> used;
        for (const auto& x : instances_) used.insert(x.port);
        for (int p = 5554; p <= 5680; p += 2) {
            if (used.find(p) != used.end()) continue;
            if (tcp_listener_pid(p) != 0) continue;   // 端口被别的进程占着（可能是别人的模拟器）
            return p;
        }
        return 0;   // 0 = 没有可用端口，交给调用方报错
    }

    // 无头 + auto 会落到 SwiftShader（纯 CPU 软件渲染）：游戏帧率极低，操作像在"隔空点"。
    // 无头也能用宿主 GPU（离屏 pbuffer），所以 auto 时优先 host，失败再由上层报错。
    static std::string resolve_gpu_mode(const EmulatorInstance& inst) {
        if (!inst.gpu_mode.empty() && inst.gpu_mode != "auto") return inst.gpu_mode;
        return inst.headless ? "host" : "auto";
    }

    void write_avd_files_locked(const EmulatorInstance& inst) const {
        util::ensure_dir(avd_root());
        std::string avd_dir = avd_root() + "\\" + inst.id + ".avd";
        util::ensure_dir(avd_dir);

        // <avd_root>\<id>.ini
        std::string ini;
        ini += "avd.ini.encoding=UTF-8\n";
        ini += "path=" + avd_dir + "\n";
        ini += "path.rel=avd\\" + inst.id + ".avd\n";
        ini += "target=android-" + std::to_string(inst.api_level) + "\n";
        util::write_file(avd_root() + "\\" + inst.id + ".ini", ini);

        // <avd_root>\<id>.avd\config.ini
        std::string sysdir = "system-images\\android-" + std::to_string(inst.api_level)
                           + "\\" + inst.image_tag + "\\" + inst.abi + "\\";
        std::string cfg;
        cfg += "AvdId=" + inst.id + "\n";
        cfg += "avd.ini.displayname=" + inst.name + "\n";
        cfg += "avd.ini.encoding=UTF-8\n";
        cfg += "abi.type=" + inst.abi + "\n";
        cfg += "hw.cpu.arch=" + inst.abi + "\n";
        cfg += "hw.cpu.ncore=" + std::to_string(inst.cpu_cores) + "\n";
        cfg += "hw.ramSize=" + std::to_string(inst.ram_mb) + "\n";
        cfg += "vm.heapSize=512\n";
        cfg += "disk.dataPartition.size=" + std::to_string(inst.disk_mb) + "M\n";
        cfg += "hw.lcd.width=" + std::to_string(inst.width) + "\n";
        cfg += "hw.lcd.height=" + std::to_string(inst.height) + "\n";
        cfg += "hw.lcd.density=" + std::to_string(inst.dpi) + "\n";
        cfg += "hw.gpu.enabled=yes\n";
        cfg += "hw.gpu.mode=" + resolve_gpu_mode(inst) + "\n";
        cfg += "hw.keyboard=yes\n";
        cfg += "hw.mainKeys=no\n";
        cfg += "hw.sdCard=no\n";
        cfg += "fastboot.chosenSnapshotFile=\n";
        cfg += "fastboot.forceColdBoot=yes\n";
        cfg += "image.sysdir.1=" + sysdir + "\n";
        cfg += "tag.id=" + inst.image_tag + "\n";
        util::write_file(avd_dir + "\\config.ini", cfg);
    }

    std::vector<wchar_t> build_emulator_env() const {
        std::vector<wchar_t> block;
        LPWCH env = GetEnvironmentStringsW();
        if (env) {
            for (const wchar_t* p = env; *p; p += wcslen(p) + 1) {
                std::wstring entry(p);
                size_t eq = entry.find(L'=');
                std::wstring key = (eq == std::wstring::npos) ? entry : entry.substr(0, eq);
                for (auto& ch : key) ch = (wchar_t)towupper(ch);
                if (key == L"ANDROID_SDK_ROOT" || key == L"ANDROID_HOME" || key == L"ANDROID_AVD_HOME") {
                    continue;
                }
                block.insert(block.end(), entry.begin(), entry.end());
                block.push_back(L'\0');
            }
            FreeEnvironmentStringsW(env);
        }
        auto append_kv = [&](const wchar_t* k, const std::string& val) {
            std::wstring line = std::wstring(k) + L"=" + util::utf8_to_wide(val);
            block.insert(block.end(), line.begin(), line.end());
            block.push_back(L'\0');
        };
        append_kv(L"ANDROID_SDK_ROOT", sdk_root());
        append_kv(L"ANDROID_HOME", sdk_root());
        append_kv(L"ANDROID_AVD_HOME", avd_root());
        block.push_back(L'\0');
        return block;
    }

    void set_instance_error(const std::string& id, const std::string& err) {
        std::lock_guard<std::mutex> lk(mtx_);
        for (auto& x : instances_) {
            if (x.id == id) {
                x.state = "error";
                x.adb_online = false;
                x.last_error = err;
                break;
            }
        }
    }

    void load() {
        std::lock_guard<std::mutex> lk(mtx_);
        instances_.clear();
        std::string content;
        if (!util::read_file(dir_ + "\\emulators.json", content)) return;
        mj::Value v;
        if (!mj::try_parse(content, v)) return;
        if (auto* arr = v.find("emulators"); arr && arr->is_array()) {
            for (const auto& item : arr->items()) {
                EmulatorInstance e = EmulatorInstance::from_json(item);
                if (!e.id.empty()) instances_.push_back(std::move(e));
            }
        }
    }

    void save_locked() {
        mj::Value v = mj::Value::object();
        mj::Value arr = mj::Value::array();
        for (const auto& x : instances_) arr.push(x.to_json());
        v.set("emulators", std::move(arr));
        v.set("updated_at", util::now_sec());
        util::write_file(dir_ + "\\emulators.json", mj::Value::dump_pretty(v));
    }

    std::string dir_;
    std::string root_;
    mutable std::mutex mtx_;
    std::vector<EmulatorInstance> instances_;
};

} // namespace hub
