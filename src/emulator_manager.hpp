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

#include <algorithm>
#include <atomic>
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
    double created_at = 0;
    // 国内网络校验端点已写入（写入后跨重启保留，避免每次开机重复 adb 调用）
    bool cn_net_ok = false;

    // 运行时状态（不持久化）
    std::string state = "stopped";        // stopped | starting | running | error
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
        e.created_at = (double)v.get_int("created_at", 0);
        e.cn_net_ok = v.get_bool("cn_net_ok", false);
        return e;
    }
};

class EmulatorManager {
public:
    static constexpr int kDefaultApiLevel = 31;
    static constexpr const char* kDefaultImageTag = "google_apis";
    // 「下载所需资源」默认装的镜像：API 31 google_apis x86_64 实测带 ndk ARM 翻译层
    // （abilist=x86_64,arm64-v8a、native.bridge=libndk_translation.so）且新一代框架实测
    // 能把官服 ARM-only 游戏（明日方舟 v2.8.01）跑过首启协议/资源下载流程；
    // API 30 同样带翻译层、能安装启动，但游戏原生网络线程在其框架下确定性 SIGSEGV（3/3 复现）；
    // playstore 33/28 镜像实测无翻译层；google_apis 33/34 实测无翻译层。
    static constexpr const char* kDefaultInstallTag = "google_apis";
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

    static std::vector<EmulatorImagePreset> image_presets() {
        return {
            { 31, "google_apis", "Android 12 (Google APIs / 实测带 ARM 翻译层，官服 ARM-only 游戏可跑通首启流程)", kGoogleSysImgXmlUrl },
            { 30, "google_apis", "Android 11 (Google APIs / 带 ARM 翻译层，可装可启动但游戏原生网络线程实测易崩)", kGoogleSysImgXmlUrl },
            { 33, "google_apis", "Android 13 (Google APIs / 未带 ARM 翻译层)", kGoogleSysImgXmlUrl },
            { 34, "google_apis", "Android 14 (Google APIs / 未带 ARM 翻译层)", kGoogleSysImgXmlUrl },
            { 33, "google_apis_playstore", "Android 13 PlayStore x86_64（实测无 ARM 翻译层）", kPlaystoreSysImgXmlUrl },
            { 34, "google_apis_playstore", "Android 14 PlayStore x86_64（实测无 ARM 翻译层）", kPlaystoreSysImgXmlUrl },
            { 30, "default",     "Android 11 (AOSP 轻量)",                 kAospSysImgXmlUrl },
        };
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
        return install_image(kDefaultApiLevel, kDefaultInstallTag,
                             progress, stage, settings, stage_mtx, force, err);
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
        std::string xml = CoreManager::fetch_url(kRepoXmlUrl, 20000, settings);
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
            if (!CoreManager::download_file(url, zip, progress, settings)) {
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
            if (!CoreManager::download_file(url, zip, progress, settings)) {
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
        std::string xml = CoreManager::fetch_url(xml_url, 20000, settings);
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
        if (!CoreManager::download_file(url, zip, progress, settings)) {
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
                            const std::string& gpu_mode = "auto") {
        EmulatorInstance inst;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            inst.id = "emu-" + util::random_hex(3);
            inst.name = name.empty() ? ("模拟器-" + inst.id.substr(4)) : name;
            inst.api_level = api_level > 0 ? api_level : kDefaultApiLevel;
            inst.image_tag = image_tag.empty() ? kDefaultImageTag : image_tag;
            inst.abi = "x86_64";
            inst.port = allocate_port_locked();
            inst.cpu_cores = std::clamp(cpu_cores, 1, 16);
            inst.ram_mb = std::clamp(ram_mb, 1024, 32768);
            inst.disk_mb = 32768;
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

    bool remove(const std::string& id) {
        EmulatorInstance cur;
        if (!get(id, cur)) return false;
        std::string err;
        stop(id, err);

        std::lock_guard<std::mutex> lk(mtx_);
        auto it = std::find_if(instances_.begin(), instances_.end(), [&](const EmulatorInstance& x) {
            return x.id == id;
        });
        if (it == instances_.end()) return false;
        DeleteFileW(util::utf8_to_wide(avd_root() + "\\" + id + ".ini").c_str());
        CoreManager::remove_tree(avd_root() + "\\" + id + ".avd");
        instances_.erase(it);
        save_locked();
        return true;
    }

    // ---------------------------------------------------------------- 生命周期控制
    bool start(const std::string& id, std::string& err) {
        err.clear();
        if (!util::file_exists(emulator_path())) {
            err = "Android Emulator 运行时未安装";
            return false;
        }
        EmulatorInstance inst;
        if (!get(id, inst)) {
            err = "模拟器实例不存在: " + id;
            return false;
        }
        if (!has_image(inst.api_level, inst.image_tag, inst.abi)) {
            err = "系统镜像未下载: " + inst.image_key();
            set_instance_error(id, err);
            return false;
        }

        refresh_status();
        if (get(id, inst) && (inst.state == "running" || (inst.pid != 0 && is_pid_alive(inst.pid)))) {
            return true;
        }

        util::ensure_dir(sdk_root() + "\\platforms");
        {
            std::lock_guard<std::mutex> lk(mtx_);
            for (const auto& x : instances_) {
                if (x.id == id) { write_avd_files_locked(x); break; }
            }
        }

        std::wstring cmd = L"\"" + util::utf8_to_wide(emulator_path()) + L"\""
            + L" -avd " + util::utf8_to_wide(inst.id)
            + L" -port " + std::to_wstring(inst.port)
            + L" -no-boot-anim"
            + L" -gpu " + util::utf8_to_wide(inst.gpu_mode.empty() ? "auto" : inst.gpu_mode)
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
            err = "启动 emulator.exe 失败 err=" + std::to_string(GetLastError());
            set_instance_error(id, err);
            return false;
        }
        uint32_t pid = (uint32_t)pi.dwProcessId;
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);

        {
            std::lock_guard<std::mutex> lk(mtx_);
            for (auto& x : instances_) {
                if (x.id == id) {
                    x.pid = pid;
                    x.state = "starting";
                    x.adb_online = false;
                    x.last_error.clear();
                    break;
                }
            }
        }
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
            std::string out;
            std::wstring cmd = L"\"" + util::utf8_to_wide(adb_path()) + L"\" -s "
                + util::utf8_to_wide(inst.adb_serial()) + L" shell getprop sys.boot_completed";
            if (util::run_capture(cmd, out, 4000)) {
                if (util::trim_ascii(out) == "1") {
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
        std::string out;
        util::run_capture(adb_shell(inst, "svc wifi disable"), out, 8000);
        Sleep(4000);
        util::run_capture(adb_shell(inst, "svc wifi enable"), out, 8000);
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

        if (util::file_exists(adb_path())) {
            std::string out;
            std::wstring cmd = L"\"" + util::utf8_to_wide(adb_path()) + L"\" -s "
                + util::utf8_to_wide(inst.adb_serial()) + L" emu kill";
            util::run_capture(cmd, out, 5000);
        }

        if (inst.pid != 0) {
            HANDLE hp = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, inst.pid);
            if (hp) {
                DWORD wr = WaitForSingleObject(hp, 8000);
                if (wr == WAIT_TIMEOUT) {
                    TerminateProcess(hp, 0);
                    WaitForSingleObject(hp, 2000);
                }
                CloseHandle(hp);
            }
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
        {
            std::lock_guard<std::mutex> lk(mtx_);
            for (auto& x : instances_) {
                bool alive = x.pid != 0 && is_pid_alive(x.pid);
                if (!alive) x.pid = 0;
                auto it = adb_states.find(x.adb_serial());
                std::string adb_st = (it != adb_states.end()) ? it->second : "";
                x.adb_online = (adb_st == "device");
                if (x.adb_online) {
                    x.state = "running";
                    // 任何启动路径（GUI/CLI/守护）只要设备上线，就补一次国内校验端点适配
                    if (!x.cn_net_ok) need_net.push_back(x);
                } else if (alive || adb_st == "offline") {
                    x.state = "starting";
                } else if (x.state != "error") {
                    x.state = "stopped";
                }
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

    int allocate_port_locked() const {
        std::set<int> used;
        for (const auto& x : instances_) used.insert(x.port);
        for (int p = 5554; p <= 5680; p += 2) {
            if (used.find(p) == used.end()) return p;
        }
        return 5554;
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
        cfg += "hw.gpu.mode=" + (inst.gpu_mode.empty() ? std::string("auto") : inst.gpu_mode) + "\n";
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
