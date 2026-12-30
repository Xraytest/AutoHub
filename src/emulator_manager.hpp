// 自托管模拟器：只支持 MuMu Core（纯内核，无厂商 UI）。AVD 分支已移除。
// 目录布局：
//   <emulators>\mumu-core\{system.vdi,device\,vms\AutoHub-MuMu-<n>\}
//   <emulators>\sdk\platform-tools\adb.exe
//   <state>\emulators.json
#pragma once
#include <windows.h>
#include <objbase.h>
#pragma comment(lib, "ole32.lib")

#include <algorithm>
#include <cstdint>
#include <map>
#include <filesystem>
#include <memory>
#include <set>
#include <sstream>
#include <mutex>
#include <string>
#include <vector>

#include "json.hpp"
#include "arknights_resources.hpp"
#include <functional>
#include "mumu_manager.hpp"
#include "mumu_provision.hpp"
#include "mumu_media.hpp"
#include "util.hpp"

namespace hub {

struct EmulatorGamePreset {
    std::string key;
    std::string label;
    std::string package;
    std::string apk_url;
    int width = 1280;
    int height = 720;
};

struct EmulatorRuntimeStatus {
    std::string root;
    bool adb_ready = false;
    bool core_ready = false;
    bool template_ready = false;

    mj::Value to_json() const {
        mj::Value v = mj::Value::object();
        v.set("ready", adb_ready && core_ready);
        v.set("adb_ready", adb_ready);
        v.set("core_ready", core_ready);
        v.set("template_ready", template_ready);
        v.set("mode", "mumu-core");
        v.set("root", root);
        return v;
    }
};

struct EmulatorInstance {
    std::string id;                 // 稳定标识（执行器按它绑定）
    int index = 0;                  // MuMu 内核实例序号 → AutoHub-MuMu-<index>
    std::string name;
    std::string vm_uuid;            // Empty for legacy rows; never an authority for deletion.
    std::string game;               // 游戏预设 key，空 = 未指定
    std::string gpu;                // 指定 Vulkan GPU 设备名；空 = 自动
    int port = 16484;               // ADB 转发端口
    int width = 1280;
    int height = 720;
    int dpi = 240;
    int cpu_cores = 4;
    int ram_mb = 4096;
    int disk_mb = 32768;
    bool headless = true;
    bool is_base = false;           // 基础镜像（克隆源，冻结且不在托管列表显示）
    bool frozen = false;            // 已冻结：不可启动/修改/删除/绑定
    bool superseded = false;        // 旧基础镜像：仅保留给既有克隆作父盘，不再供新克隆
    bool follow_executor = false;   // 随绑定执行器启停：执行器任务结束后自动停止
    std::string game_sig;           // 最近一次安装/构建时的官方游戏包签名
    bool clean_base = false;         // Only factory-template builds can attest clean origin.
    std::string resource_revision;  // Validated in-game public assets; never the APK signature.
    bool cloneable() const {
        return is_base && frozen && !superseded && (game != "arknights" || (clean_base && !vm_uuid.empty()));
    }
    std::string base_image_id;      // 克隆来源的基础镜像 id；空=非克隆
    double created_at = 0;

    // 运行时（不持久化）
    std::string state = "stopped";  // stopped | starting | running | error
    bool adb_online = false;
    std::string last_error;
    std::optional<std::string> boot_gpu;  // nullopt = unknown, empty string = automatic

    bool boot_gpu_estimated = false;  // Only the prior selection is known for a legacy VM.

    bool gpu_restart_required() const {
        return !boot_gpu_estimated && boot_gpu && *boot_gpu != gpu;
    }

    std::string adb_serial() const { return "127.0.0.1:" + std::to_string(port); }

    mj::Value to_json(bool include_runtime_gpu = true) const {
        mj::Value v = mj::Value::object();
        v.set("id", id);
        v.set("index", (int64_t)index);
        v.set("name", name);
        if (!vm_uuid.empty()) v.set("vm_uuid", vm_uuid);
        v.set("game", game);
        v.set("gpu", gpu);
        v.set("port", (int64_t)port);
        v.set("width", (int64_t)width);
        v.set("height", (int64_t)height);
        v.set("dpi", (int64_t)dpi);
        v.set("cpu_cores", (int64_t)cpu_cores);
        v.set("ram_mb", (int64_t)ram_mb);
        v.set("disk_mb", (int64_t)disk_mb);
        v.set("headless", headless);
        if (is_base) v.set("is_base", true);
        if (frozen) v.set("frozen", true);
        if (superseded) v.set("superseded", true);
        if (follow_executor) v.set("follow_executor", true);
        if (!game_sig.empty()) v.set("game_sig", game_sig);
        if (clean_base) v.set("clean_base", true);
        if (!resource_revision.empty()) v.set("resource_revision", resource_revision);
        if (!base_image_id.empty()) v.set("base_image_id", base_image_id);
        v.set("image_tag", "mumu-core");
        v.set("adb_serial", adb_serial());
        v.set("created_at", created_at);
        v.set("state", state);
        v.set("adb_online", adb_online);
        v.set("last_error", last_error);
        if (include_runtime_gpu && gpu_restart_required()) v.set("gpu_restart_required", true);
        if (include_runtime_gpu && boot_gpu_estimated && boot_gpu && *boot_gpu != gpu)
            v.set("gpu_restart_suggested", true);
        return v;
    }

    static EmulatorInstance from_json(const mj::Value& v) {
        EmulatorInstance e;
        e.id = v.get_str("id", "");
        e.index = (int)v.get_int("index", -1);
        e.name = v.get_str("name", e.id);
        e.vm_uuid = v.get_str("vm_uuid", "");
        for (auto& ch : e.vm_uuid) if (ch >= 'A' && ch <= 'F') ch += 'a' - 'A';
        e.game = v.get_str("game", "");
        e.gpu = v.get_str("gpu", "");
        e.port = (int)v.get_int("port", 0);
        e.width = (int)v.get_int("width", 1280);
        e.height = (int)v.get_int("height", 720);
        e.dpi = (int)v.get_int("dpi", 240);
        e.cpu_cores = (int)v.get_int("cpu_cores", 4);
        e.ram_mb = (int)v.get_int("ram_mb", 4096);
        e.disk_mb = (int)v.get_int("disk_mb", 32768);
        e.headless = v.get_bool("headless", true);
        e.is_base = v.get_bool("is_base", false);
        e.frozen = v.get_bool("frozen", false);
        e.superseded = v.get_bool("superseded", false);
        e.follow_executor = v.get_bool("follow_executor", false);
        e.game_sig = v.get_str("game_sig", "");
        e.clean_base = v.get_bool("clean_base", false);
        e.resource_revision = v.get_str("resource_revision", "");
        e.base_image_id = v.get_str("base_image_id", "");
        if (const auto* created = v.find("created_at")) e.created_at = created->as_double();
        if (!v.find("index") && e.port >= 16484) e.index = e.port - 16484;
        return e;
    }
};

namespace emulator_detail {
struct AdbDevices {
    bool listed = false;
    std::map<std::string, std::string> states;

    void parse(const std::string& out) {
        std::istringstream lines(out);
        for (std::string line; std::getline(lines, line);) {
            line = util::trim_ascii(line);
            if (line == "List of devices attached") listed = true;
            const auto tab = line.find('\t');
            if (listed && tab != std::string::npos) states[line.substr(0, tab)] = line.substr(tab + 1);
        }
    }
};

// One attempt per refresh, with a per-listener cooldown across refreshes.
struct AdbRetry {
    DWORD pid = 0;
    ULONGLONG next = 0;
    bool claim(DWORD owner, ULONGLONG now) {
        if (pid == owner && now < next) return false;
        pid = owner;
        next = now + 30000;
        return true;
    }
};

// The VM has already passed open_vm and state. Never start/stop a VM from a snapshot.
template<class Core, class Claim>
DWORD refresh_adb(EmulatorInstance& item, const Core& core, const std::string& status,
                 const AdbDevices& devices, Claim claim) {
    item.state = "starting";
    item.adb_online = false;
    item.last_error.clear();
    if (status != "running") return 0;
    const DWORD pid = core.listener();
    if (!pid || pid == MAXDWORD || !core.owns(pid)) return 0;

    const auto it = devices.states.find(core.addr);
    if (it == devices.states.end() || it->second != "device") {
        item.last_error = "模拟器已运行，ADB 未连接";
        if (!devices.listed || (it != devices.states.end() && it->second != "offline")) return pid;
        typename Core::VmLock vm(core.uuid);
        if (!vm.acquired || !claim(pid)) return pid;
        if (core.listener() != pid || !core.owns(pid)) return 0;
        // A transport stuck in 'offline' ignores `adb connect`; drop it first, then reconnect.
        // adb connect can exit successfully even when the connection failed.
        std::string out;
        core.run(core.adb, "disconnect " + core.addr, out, 600);
        if (!core.run(core.adb, "connect " + core.addr, out, 600) ||
            !core.run(core.adb, "-s " + core.addr + " get-state", out, 400) ||
            out != "device") return core.listener() == pid ? pid : 0;
        if (core.listener() != pid || !core.owns(pid)) return 0;
    }
    item.adb_online = true;
    item.state = "running";
    item.last_error.clear();
    return pid;
}
} // namespace emulator_detail

class EmulatorManager {
public:
    static constexpr int kPortBase = 16484;
    static constexpr int kMaxInstances = 16;
    static constexpr int kMinCpuCores = 1;
    static constexpr int kMaxCpuCores = 16;
    static constexpr int kMinRamMb = 1024;
    static constexpr int kMaxRamMb = 32768;

    static bool valid_performance(int cpu_cores, int ram_mb, std::string& err) {
        if (cpu_cores < kMinCpuCores || cpu_cores > kMaxCpuCores) {
            err = "CPU 核数需在 " + std::to_string(kMinCpuCores) + "–" + std::to_string(kMaxCpuCores) + " 之间";
            return false;
        }
        if (ram_mb < kMinRamMb || ram_mb > kMaxRamMb) {
            err = "内存需在 " + std::to_string(kMinRamMb) + "–" + std::to_string(kMaxRamMb) + " MB 之间";
            return false;
        }
        return true;
    }

    static const char* default_emulators_root() { return ""; }

    EmulatorManager(std::string state_dir, std::string)
        : dir_(std::move(state_dir)), root_(util::data_sub("emulators")) {}

    std::string root() const { return root_; }
    std::string core_root() const { return root_ + "\\mumu-core"; }
    std::string adb_path() const { return root_ + "\\sdk\\platform-tools\\adb.exe"; }

    static const EmulatorGamePreset* find_game_preset(const std::string& key) {
        static const EmulatorGamePreset presets[] = {
            { "arknights", "明日方舟", "com.hypergryph.arknights",
              "https://ak.hypergryph.com/downloads/android_lastest", 1080, 1920 },
            // 终末地与 MaaEndCore 的 PC/ADB 任务模板基准 1280x720 保持一致；
            // 1920x1080 下 Android 游戏 UI 相对模板缩放到 0.91，模板匹配会静默失败。
            { "endfield", "终末地", "com.hypergryph.endfield",
              "https://launcher.hypergryph.com/game/latest/6LL0KJuqHBVz33WK/1/1", 1280, 720 },
            // 崩坏：星穹铁道（StarRailCopilot 默认国服包名，1280x720 横屏）
            { "starrail", "星穹铁道", "com.miHoYo.hkrpg",
              "https://api-takumi.mihoyo.com/event/download_porter/link/hkrpg_cn/official/android_default", 1280, 720 },
        };
        for (const auto& p : presets) if (key == p.key) return &p;
        return nullptr;
    }

    EmulatorRuntimeStatus runtime_status() const {
        EmulatorRuntimeStatus rt;
        rt.root = root_;
        rt.adb_ready = util::file_exists(adb_path());
        rt.core_ready = MumuCore{}.installed();
        // Snapshot readiness is a presence check; creation validates the template contents.
        const auto templates = core_root() + "\\templates\\";
        rt.template_ready = safe_path(templates + "data.vdi", false) &&
                            safe_path(templates + "ota.vdi", false);
        return rt;
    }

    std::vector<EmulatorInstance> list() const {
        std::lock_guard<std::mutex> lk(mtx_);
        return instances_;
    }

    bool get(const std::string& id, EmulatorInstance& out) const {
        std::lock_guard<std::mutex> lk(mtx_);
        for (const auto& x : instances_) if (x.id == id) { out = x; return true; }
        return false;
    }

    bool get_current(const std::string& id, EmulatorInstance& out, std::string& err) {
        err.clear();
        auto tx = registry_lock();
        if (!tx.acquired) return fail(err, "模拟器管理操作正在进行");
        std::lock_guard<std::mutex> guard(mtx_);
        return current_locked(id, out, err);
    }

    bool find_by_key(const std::string& key, EmulatorInstance& out) const {
        std::lock_guard<std::mutex> lk(mtx_);
        for (const auto& x : instances_) if (x.id == key) { out = x; return true; }
        for (const auto& x : instances_) if (x.name == key) { out = x; return true; }
        for (const auto& x : instances_) {
            if (x.adb_serial() == key || std::to_string(x.index) == key) { out = x; return true; }
        }
        return false;
    }

    bool deploy(std::string& err) {
        err.clear();
        auto tx = registry_lock(15000);   // wait out a short concurrent operation instead of erroring at once
        if (!tx.acquired) return fail(err, "模拟器管理操作正在进行");
        return mumu_provision::deploy(err);
    }

    // 冻结基础镜像 id（用于克隆）；game 非空时优先匹配同游戏基础镜像。
    // 游戏更新会生成新的基础镜像并把旧镜像标为 superseded（旧克隆仍可凭 base_image_id 使用）。
    std::string default_base_id(const std::string& game = "") const {
        std::lock_guard<std::mutex> lk(mtx_);
        std::string best;
        double best_ts = -1.0;
        for (const auto& x : instances_) {
            if (!x.cloneable()) continue;
            if (!game.empty() && x.game != game) continue;
            if (best.empty() || x.created_at >= best_ts) { best = x.id; best_ts = x.created_at; }
        }
        return best;
    }

    // 创建实例：若该游戏已有冻结基础镜像则自动从基础镜像克隆；否则从原厂模板新建。
    bool create(const std::string& game, const std::string& name, EmulatorInstance& out, std::string& err,
                int cpu_cores = 4, int ram_mb = 5120) {
        if (!valid_performance(cpu_cores, ram_mb, err)) return false;
        const std::string base_id = default_base_id(game);
        if (!base_id.empty()) return clone_from(base_id, game, name, out, err, cpu_cores, ram_mb);
        if (game == "arknights") return fail(err, "请先构建无账号的明日方舟基础镜像");
        return create_internal(game, name, "", "", out, err, cpu_cores, ram_mb);
    }

    // 从冻结的基础镜像克隆新实例；只有克隆副本可被正常托管/执行器调用。
    bool clone_from(const std::string& base_id, const std::string& game, const std::string& name,
                    EmulatorInstance& out, std::string& err,
                    int cpu_cores = 4, int ram_mb = 5120) {
        err.clear();
        EmulatorInstance base;
        if (!get(base_id, base)) return fail(err, "基础镜像不存在: " + base_id);
        if (!base.cloneable()) return fail(err, "该镜像仅为已有实例保留，不用于新克隆");
        if (!game.empty() && game != base.game) return fail(err, "基础镜像与目标游戏不符");
        if (base.state == "running" || base.state == "starting")
            return fail(err, "基础镜像正在运行，请先停止后再克隆");
        MumuCore core;
        std::string status;
        if (open_vm(base, core, false, err) && core.state(status, err)) {
            if (status == "running" || MumuCore::transitional_state(status))
                return fail(err, "基础镜像正在运行，请先停止后再克隆");
            if (status != "poweroff" && status != "unregistered" && status != "aborted")
                return fail(err, "基础镜像状态不可克隆: " + status);
        } else if (err.empty()) {
            return fail(err, "无法检查基础镜像状态");
        } else {
            // 没有运行时（例如仅登记测试/已离线）也允许走 create_internal 校验目录；
            // 真实克隆仍会由 mumu_provision::create 验证源盘存在。
            err.clear();
        }
        const std::string target_game = game.empty() ? base.game : game;
        return create_internal(target_game, name, vm_dir(base.index), base.id, out, err, cpu_cores, ram_mb,
                               base.game_sig, false, base.vm_uuid);
    }

    // 冻结为基础镜像：先停止 VM，再持久化 is_base+frozen；基础镜像不显示在托管列表且不可被调用。
    bool freeze(const std::string& id, std::string& err) {
        err.clear();
        EmulatorInstance row;
        if (!get(id, row)) return fail(err, "模拟器实例不存在: " + id);
        if (!row.base_image_id.empty())
            return fail(err, "克隆实例不能直接冻结为基础镜像；请使用独立创建/干净实例作为基础镜像");
        if (!row.frozen) {
            MumuCore core;
            if (core.installed() && util::dir_exists(vm_dir(row.index))) {
                std::string serr;
                if (!stop(id, serr)) return fail(err, "冻结前停止模拟器失败: " + serr);
            }
        }
        std::string attr_err;
        if (!set_base_disks_readonly(row.index, true, attr_err))
            return fail(err, attr_err);
        auto tx = registry_lock(15000);
        if (!tx.acquired) return fail(err, "模拟器管理操作正在进行");
        std::lock_guard<std::mutex> guard(mtx_);
        if (!current_locked(id, row, err)) return false;
        if (row.is_base && row.frozen) return true;
        auto next = instances_;
        for (auto& item : next) {
            if (item.id == id) {
                item.is_base = true;
                item.frozen = true;
                item.clean_base = false;
                item.resource_revision.clear();
                break;
            }
        }
        if (!persist(next, err)) return false;
        instances_.swap(next);
        return true;
    }

    bool unfreeze(const std::string& id, std::string& err) {
        err.clear();
        auto tx = registry_lock(15000);
        if (!tx.acquired) return fail(err, "模拟器管理操作正在进行");
        std::lock_guard<std::mutex> guard(mtx_);
        EmulatorInstance row;
        if (!current_locked(id, row, err)) return false;
        for (const auto& other : instances_) {
            if (other.id != id && other.base_image_id == id)
                return fail(err, "存在基于该基础镜像创建的模拟器副本，不能解冻；请先删除副本");
        }
        if (!row.is_base && !row.frozen) return true;
        auto next = instances_;
        for (auto& item : next) {
            if (item.id == id) {
                item.is_base = false;
                item.frozen = false;
                item.clean_base = false;
                item.resource_revision.clear();
                break;
            }
        }
        if (!persist(next, err)) return false;
        instances_.swap(next);
        std::string attr_err;
        if (!set_base_disks_readonly(row.index, false, attr_err)) return fail(err, attr_err);
        return true;
    }

    // 冻结基础镜像时把 data.vdi/ota.vdi 设为只读（父盘不可被改写，克隆共享安全）；
    // 解冻时恢复可写。测试夹具无 VM 文件时跳过。
    bool set_base_disks_readonly(int index, bool on, std::string& err) const {
        err.clear();
        for (const char* name : { "data.vdi", "ota.vdi" }) {
            const std::string path = vm_dir(index) + "\\" + name;
            const std::wstring wpath = util::utf8_to_wide(path);
            DWORD a = GetFileAttributesW(wpath.c_str());
            if (a == INVALID_FILE_ATTRIBUTES) {
                if (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND) continue;
                err = "无法检查基础镜像磁盘属性: " + path;
                return false;
            }
            const DWORD next = on ? (a | FILE_ATTRIBUTE_READONLY) : (a & ~FILE_ATTRIBUTE_READONLY);
            if (!SetFileAttributesW(wpath.c_str(), next ? next : FILE_ATTRIBUTE_NORMAL)) {
                err = "无法设置基础镜像磁盘只读属性: " + path;
                return false;
            }
        }
        return true;
    }

    bool create_internal(const std::string& game, const std::string& name,
                         const std::string& base_vm_dir, const std::string& base_image_id,
                         EmulatorInstance& out, std::string& err,
                         int cpu_cores = 4, int ram_mb = 5120,
                         const std::string& game_sig = std::string(), bool private_candidate = false,
                         const std::string& base_vm_uuid = {}) {
        err.clear();
        if (!valid_performance(cpu_cores, ram_mb, err)) return false;
        const auto* preset = find_game_preset(game);
        if (!preset) return fail(err, "未知游戏预设: " + game);
        const auto label = util::trim_ascii(name);
        if (label.empty() || std::any_of(label.begin(), label.end(), [](unsigned char ch) {
                return ch < 32 || ch == 127;
            })) return fail(err, "实例名称无效");
        auto tx = registry_lock(15000);
        if (!tx.acquired) return fail(err, "模拟器管理操作正在进行");
        std::vector<EmulatorInstance> rows;
        {
            std::lock_guard<std::mutex> guard(mtx_);
            if (!reload_locked(err)) return false;
            rows = instances_;
        }
        if (!base_image_id.empty() && std::none_of(rows.begin(), rows.end(), [&](const auto& base) {
                return base.id == base_image_id && base.game == game && base.cloneable() &&
                       base.vm_uuid == base_vm_uuid && vm_dir(base.index) == base_vm_dir && base.game_sig == game_sig;
            })) return fail(err, "基础镜像已切换，请重试");
        for (const auto& row : rows)
            if (MumuCore::same_name(row.name, label) || MumuCore::same_name(row.id, label) ||
                row.adb_serial() == label || std::to_string(row.index) == label)
                return fail(err, "实例名称重复: " + label);
        if (!base_image_id.empty()) {
            const auto base = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.id == base_image_id; });
            MumuCore parent;
            std::string state;
            if (!open_vm(*base, parent, true, err) || !parent.state(state, err) ||
                (state != "poweroff" && state != "unregistered" && state != "aborted"))
                return fail(err, "基础镜像身份或状态已变化: " + err);
        }
        if (!mumu_provision::deploy(err)) return false;
        MumuCore core;
        if (!core.installed() || !safe_path(core_root() + "\\vms", true))
            return fail(err, "MuMu Core 未部署，或实例根目录不安全");
        std::vector<MumuCore::Registration> registered;
        if (!core.registrations(registered, err)) return false;
        int index = -1;
        for (int i = 0; i < kMaxInstances; ++i) {
            if (std::any_of(rows.begin(), rows.end(), [i](const auto& row) { return row.index == i; })) continue;
            const auto vm = MumuCore::vm_name(i);
            if (std::any_of(registered.begin(), registered.end(), [&](const auto& row) {
                    return MumuCore::same_name(row.name, vm);
                })) continue;
            const auto dir = vm_dir(i);
            if (GetFileAttributesW(util::utf8_to_wide(dir).c_str()) != INVALID_FILE_ATTRIBUTES ||
                GetLastError() != ERROR_FILE_NOT_FOUND || MumuCore::listener_on(kPortBase + i, true) != 0) continue;
            index = i;
            break;
        }
        if (index < 0) return fail(err, "没有可安全使用的 MuMu 槽位 (0–15)");
        EmulatorInstance row;
        row.id = "emu-" + new_guid();
        if (row.id.size() != 40 || MumuCore::same_name(label, row.id) || std::any_of(rows.begin(), rows.end(), [&](const auto& item) {
                return MumuCore::same_name(item.id, row.id) || MumuCore::same_name(item.name, row.id);
            })) return fail(err, "不能生成唯一的实例标识");
        row.index = index;
        row.port = kPortBase + index;
        row.name = label;
        row.game = preset->key;
        row.width = preset->width;
        row.height = preset->height;
        row.cpu_cores = cpu_cores;
        row.ram_mb = ram_mb;
        row.dpi = 280;
        row.base_image_id = base_image_id;
        row.game_sig = game_sig;
        row.created_at = util::now_sec();
        if (!mumu_provision::create(index, row.width, row.height, err, base_vm_dir,
                                    row.cpu_cores, row.ram_mb)) return false;
        if (!open_vm(row, core, true, err)) {
            err += "; 未登记新实例，目录保留供检查: " + vm_dir(index);
            return false;
        }
        const auto vm_uuid_before_lock = core.uuid;
        MumuCore::VmLock vm(vm_uuid_before_lock);
        std::string status;
        if (!vm.acquired || !open_vm(row, core, true, err, vm_uuid_before_lock) || !core.state(status, err) || status != "unregistered" || MumuCore::listener_on(row.port, true) != 0 ||
            std::any_of(rows.begin(), rows.end(), [&](const auto& item) { return item.vm_uuid == core.uuid; })) {
            err = "不能确认新实例独立且未运行; 未登记，目录保留: " + vm_dir(index) + " " + err;
            return false;
        }
        row.vm_uuid = core.uuid;
        if (!read_disk_capacity(vm_dir(index) + "\\data.vdi", row.disk_mb))
            return fail(err, "不能确认新实例磁盘容量; 未登记，目录保留: " + vm_dir(index));
        if (private_candidate) { out = std::move(row); return true; }
        std::lock_guard<std::mutex> guard(mtx_);
        if (!reload_locked(err)) {
            err += "; 未登记新实例，目录保留: " + vm_dir(index);
            return false;
        }
        if (instances_.size() != rows.size() ||
            !std::equal(rows.begin(), rows.end(), instances_.begin(), [](const auto& lhs, const auto& rhs) {
                return same_vm(lhs, rhs) && lhs.name == rhs.name && lhs.game == rhs.game;
            })) return fail(err, "模拟器登记已变化; 新实例未登记，目录保留: " + vm_dir(index));
        auto next = instances_;
        next.push_back(row);
        if (!persist(next, err)) {
            std::string parked;
            const auto persist_error = err;
            if (open_vm(row, core, true, err) && core.state(status, err) && status == "unregistered" &&
                MumuCore::listener_on(row.port, true) == 0 && recycle(index, parked, err))
                err = persist_error + "; 新实例已移至回收区: " + parked;
            else err = persist_error + "; 新实例目录保留: " + vm_dir(index);
            return false;
        }
        instances_.swap(next);
        out = std::move(row);
        return true;
    }

    bool reject_if_frozen(const std::string& id, std::string& err, const char* action) const {
        EmulatorInstance row;
        if (get(id, row) && (row.frozen || row.is_base)) {
            err = std::string("基础镜像已冻结，不能") + action;
            return true;
        }
        return false;
    }

    bool start(const std::string& id, std::string& err, int timeout_sec = 120) {
        if (reject_if_frozen(id, err, "启动")) return false;
        const bool ok = lifecycle(id, err, [this, timeout_sec](MumuCore& core, std::string& why,
                                                               const EmulatorInstance& row) {
            return start_managed(core, row, timeout_sec, why);
        });
        if (ok) suppress_input_churn(id);
        return ok;
    }

    bool stop(const std::string& id, std::string& err) {
        return lifecycle(id, err, [](MumuCore& core, std::string& why,
                                     const EmulatorInstance&) { return core.stop(why); });
    }

    bool restart(const std::string& id, std::string& err, int timeout_sec = 120) {
        if (reject_if_frozen(id, err, "重启")) return false;
        const bool ok = lifecycle(id, err, [this, timeout_sec](MumuCore& core, std::string& why,
                                                               const EmulatorInstance& row) {
            if (!core.prepare_gpu(why)) return false;
            if (!core.stop(why)) return false;
            return start_managed(core, row, timeout_sec, why);
        });
        if (ok) suppress_input_churn(id);
        return ok;
    }

    // ---------------------------------------------------------------- 旧全量镜像 → 差分盘迁移通道
    // 将现有独立全量 VDI 实例无损转换为“冻结基础镜像（只读父盘）+ 当前实例（差异子盘）”：
    // 原 data.vdi/ota.vdi 原样移入新基础镜像槽位作为只读父盘，当前实例新建差异子盘并继续
    // 使用原 id/名称/端口/绑定，只有这次迁移后产生的数据写入子盘。迁移前会自动停止实例，
    // 迁移成功后若原本在运行则自动重启；任何一步失败都尝试完整回滚。
    bool migrate_to_diff(const std::string& id, std::string& err) {
        err.clear();
        EmulatorInstance initial;
        if (!get(id, initial)) return fail(err, "模拟器实例不存在: " + id);
        if (initial.is_base || initial.frozen) return fail(err, "基础镜像或冻结实例不能迁移为差分盘");
        if (!initial.base_image_id.empty()) return fail(err, "该实例已是基于基础镜像的差分盘");
        bool was_running = false;
        {
            MumuCore core;
            std::string status, why;
            if (!open_vm(initial, core, false, why) || !core.state(status, why))
                return fail(err, "无法读取实例状态: " + why);
            if (status == "running" || status == "starting" || MumuCore::transitional_state(status)) {
                was_running = true;
                std::string serr;
                if (!stop(id, serr)) return fail(err, "迁移前停止模拟器失败: " + serr);
            } else if (status != "poweroff" && status != "unregistered" && status != "aborted") {
                return fail(err, "实例状态不可迁移: " + status);
            }
        }
        const std::string src_dir = vm_dir(initial.index);
        const std::string data_path = src_dir + "\\data.vdi";
        const std::string ota_path = src_dir + "\\ota.vdi";
        uint32_t d_type = 0, o_type = 0;
        GUID d_uuid{}, d_mod{}, o_uuid{}, o_mod{};
        if (!mumu_provision::inspect_vdi(data_path, d_type, d_uuid, d_mod, err) ||
            !mumu_provision::inspect_vdi(ota_path, o_type, o_uuid, o_mod, err)) return false;
        if ((d_type != 1 && d_type != 2) || (o_type != 1 && o_type != 2))
            return fail(err, "实例磁盘已是差分盘或不是可迁移的独立 VDI");
        {
            auto tx = registry_lock(15000);
            if (!tx.acquired) return fail(err, "模拟器管理操作正在进行");
            std::lock_guard<std::mutex> guard(mtx_);
            EmulatorInstance row;
            if (!current_locked(id, row, err)) return false;
            if (row.is_base || row.frozen || !row.base_image_id.empty() ||
                row.index != initial.index || row.port != initial.port || row.vm_uuid != initial.vm_uuid)
                return fail(err, "模拟器登记已变化，请刷新后重试");
            int base_index = -1;
            for (int i = 0; i < kMaxInstances; ++i) {
                if (std::any_of(instances_.begin(), instances_.end(), [&](const auto& x) { return x.index == i; })) continue;
                if (util::dir_exists(vm_dir(i))) continue;
                if (MumuCore::listener_on(kPortBase + i, true) != 0) continue;
                base_index = i;
                break;
            }
            if (base_index < 0) return fail(err, "没有可用槽位创建基础镜像");
            std::string base_name = row.name + "·基础镜像";
            for (int n = 2; std::any_of(instances_.begin(), instances_.end(), [&](const auto& x) {
                     return MumuCore::same_name(x.name, base_name) || MumuCore::same_name(x.id, base_name);
                 }); ++n) base_name = row.name + "·基础镜像" + std::to_string(n);
            std::string base_id;
            for (int tries = 0; tries < 8; ++tries) {
                base_id = "emu-" + new_guid();
                if (base_id.size() == 40 &&
                    std::none_of(instances_.begin(), instances_.end(), [&](const auto& x) { return x.id == base_id; })) break;
                base_id.clear();
            }
            if (base_id.empty()) return fail(err, "不能生成唯一的基础镜像标识");
            const std::string base_dir = vm_dir(base_index);
            const std::string base_data = base_dir + "\\data.vdi";
            const std::string base_ota = base_dir + "\\ota.vdi";
            const std::string src_nemu = src_dir + "\\" + MumuCore::vm_name(row.index) + ".nemu";
            std::string old_nemu;
            if (!util::read_file(src_nemu, old_nemu)) return fail(err, "无法读取实例 VM 配置");
            bool created_base_dir = false, moved_data = false, moved_ota = false;
            bool created_child_data = false, created_child_ota = false, wrote_src_cfg = false;
            auto cleanup = [&]() {
                if (created_child_data) DeleteFileW(util::utf8_to_wide(data_path).c_str());
                if (created_child_ota) DeleteFileW(util::utf8_to_wide(ota_path).c_str());
                if (moved_data) {
                    SetFileAttributesW(util::utf8_to_wide(base_data).c_str(), FILE_ATTRIBUTE_NORMAL);
                    MoveFileExW(util::utf8_to_wide(base_data).c_str(), util::utf8_to_wide(data_path).c_str(),
                                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
                }
                if (moved_ota) {
                    SetFileAttributesW(util::utf8_to_wide(base_ota).c_str(), FILE_ATTRIBUTE_NORMAL);
                    MoveFileExW(util::utf8_to_wide(base_ota).c_str(), util::utf8_to_wide(ota_path).c_str(),
                                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
                }
                if (wrote_src_cfg) util::write_file(src_nemu, old_nemu);
                if (created_base_dir) {
                    for (const auto& p : { base_dir + "\\" + MumuCore::vm_name(base_index) + ".nemu",
                                           base_dir + "\\display-size.txt" })
                        DeleteFileW(util::utf8_to_wide(p).c_str());
                    RemoveDirectoryW(util::utf8_to_wide(base_dir).c_str());
                }
            };
            try {
                if (!CreateDirectoryW(util::utf8_to_wide(base_dir).c_str(), nullptr))
                    throw std::runtime_error("Cannot create base image directory: " + base_dir);
                created_base_dir = true;
                for (const auto& p : { data_path, ota_path }) {
                    const DWORD a = GetFileAttributesW(util::utf8_to_wide(p).c_str());
                    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY))
                        SetFileAttributesW(util::utf8_to_wide(p).c_str(), a & ~FILE_ATTRIBUTE_READONLY);
                }
                // 停止后 VMM 全局媒体表仍可能保留旧路径登记；迁移前先释放，避免基础镜像与新路径冲突。
                std::string cerr;
                if (!mumu_provision::close_medium(d_uuid, cerr))
                    util::trace("[emu] close_medium(data) skipped: " + util::trim_ascii(cerr));
                if (!mumu_provision::close_medium(o_uuid, cerr))
                    util::trace("[emu] close_medium(ota) skipped: " + util::trim_ascii(cerr));
                if (!MoveFileExW(util::utf8_to_wide(data_path).c_str(), util::utf8_to_wide(base_data).c_str(),
                                 MOVEFILE_WRITE_THROUGH))
                    throw std::runtime_error("Cannot move data.vdi to base image");
                moved_data = true;
                if (!MoveFileExW(util::utf8_to_wide(ota_path).c_str(), util::utf8_to_wide(base_ota).c_str(),
                                 MOVEFILE_WRITE_THROUGH))
                    throw std::runtime_error("Cannot move ota.vdi to base image");
                moved_ota = true;
                GUID base_vm{};
                std::string werr;
                if (!mumu_provision::write_machine_files(
                        base_dir, base_index, row.width, row.height, d_uuid, o_uuid,
                        mumu_provision::normal_registry_xml(d_uuid, "data.vdi"),
                        mumu_provision::normal_registry_xml(o_uuid, "ota.vdi"), base_vm, false, werr,
                        row.cpu_cores, row.ram_mb))
                    throw std::runtime_error("Cannot write base image config: " + werr);
                if (!mumu_provision::make_diff_disk(base_data, data_path, werr))
                    throw std::runtime_error("Cannot create data differencing disk: " + werr);
                created_child_data = true;
                if (!mumu_provision::make_diff_disk(base_ota, ota_path, werr))
                    throw std::runtime_error("Cannot create ota differencing disk: " + werr);
                created_child_ota = true;
                uint32_t ct = 0; GUID cd{}, cdm{}, co{}, com{};
                if (!mumu_provision::inspect_vdi(data_path, ct, cd, cdm, werr) ||
                    !mumu_provision::inspect_vdi(ota_path, ct, co, com, werr))
                    throw std::runtime_error("Cannot inspect differencing disks: " + werr);
                GUID src_vm{};
                if (!mumu_provision::write_machine_files(
                        src_dir, row.index, row.width, row.height, cd, co,
                        mumu_provision::diff_registry_xml(base_data, data_path),
                        mumu_provision::diff_registry_xml(base_ota, ota_path), src_vm, true, werr,
                        row.cpu_cores, row.ram_mb))
                    throw std::runtime_error("Cannot write instance config: " + werr);
                wrote_src_cfg = true;
                std::string aerr;
                if (!set_base_disks_readonly(base_index, true, aerr)) throw std::runtime_error(aerr);
                EmulatorInstance base;
                base.id = base_id;
                base.index = base_index;
                base.port = kPortBase + base_index;
                base.name = base_name;
                base.vm_uuid = guid_text(base_vm);
                base.game = row.game;
                base.width = row.width;
                base.height = row.height;
                base.dpi = row.dpi;
                base.cpu_cores = row.cpu_cores;
                base.ram_mb = row.ram_mb;
                base.disk_mb = row.disk_mb;
                base.headless = true;
                base.is_base = true;
                base.frozen = true;
                base.superseded = true; // Contains the original instance data; only its own child may use it.
                base.created_at = util::now_sec();
                base.state = "stopped";
                auto next = instances_;
                for (auto& item : next) {
                    if (item.id == row.id) {
                        item.vm_uuid = guid_text(src_vm);
                        item.base_image_id = base_id;
                        break;
                    }
                }
                next.push_back(std::move(base));
                if (!persist(next, err)) {
                    cleanup();
                    return false;
                }
                instances_.swap(next);
            } catch (const std::exception& e) {
                cleanup();
                return fail(err, std::string("迁移失败: ") + e.what());
            }
        }
        if (was_running) {
            std::string serr;
            if (!start(id, serr, 120))
                util::trace("[emu] " + id + " migrate restart failed: " + serr);
        }
        util::trace("[emu] " + id + " migrated to differencing disk");
        return true;
    }

    // 迁移全部仍为全量独立盘的普通实例（基础镜像/冻结/已是差分盘的实例跳过）。
    bool migrate_legacy(std::string& err) {
        err.clear();
        std::vector<std::string> ids;
        for (const auto& x : list()) {
            if (!x.is_base && !x.frozen && x.base_image_id.empty()) ids.push_back(x.id);
        }
        for (const auto& id : ids) {
            std::string e;
            if (!migrate_to_diff(id, e)) {
                err = id + ": " + e;
                return false;
            }
        }
        return true;
    }

    // ---------------------------------------------------------------- 打开游戏 + 启动失败自动重试
    // 「打开游戏」先确保 VM/ADB 就绪并发出 monkey 指令，然后由 poll_launches() 异步确认
    // 游戏进程保持运行（默认稳定观察 25s）。若启动阶段 VM 崩溃/ADB 掉线：自动重启并重试，
    // 最多 3 次；若实例配置的是核显（当前 MuMu ANGLE/Vulkan 在终末地启动时不稳定），
    // 首次失败后自动回退为「自动选择」GPU（持久化），从根本上绕开核显图形兼容问题。
    bool launch_game(const std::string& id, std::string& message, std::string& err) {
        message.clear();
        err.clear();
        EmulatorInstance row;
        if (!get(id, row)) { err = "模拟器实例不存在"; return false; }
        if (row.frozen || row.is_base) { err = "基础镜像已冻结，不能打开游戏"; return false; }
        const auto* preset = find_game_preset(row.game);
        if (!preset || preset->package.empty()) { err = "当前实例未配置游戏预设"; return false; }
        const std::string pkg = preset->package;
        std::string start_err;
        if (!start(id, start_err, 120)) {
            err = "模拟器未就绪：" + start_err;
            return false;
        }
        std::string launch_err;
        const bool launched = launch_package_once(row, pkg, launch_err);
        if (!launched && launch_err.find("未安装游戏") != std::string::npos) {
            err = launch_err;
            return false;
        }
        {
            std::lock_guard<std::mutex> lk(launch_mtx_);
            PendingLaunch p;
            p.id = id;
            p.package = pkg;
            p.serial = row.adb_serial();
            p.started = GetTickCount64();
            p.last_check = 0;
            p.attempts = 1;
            p.last_error = launched ? std::string() : launch_err;
            pending_launches_[id] = std::move(p);
            if (!launched) launch_notice_ = "启动指令未成功（" + launch_err + "），正在自动重试…";
        }
        message = launched ? "已向模拟器发出启动游戏指令，正在确认游戏稳定运行…"
                           : "启动指令未成功，正在自动重试…";
        return true;
    }

    // 后台周期调用（每 ~800ms）：监控已发出的游戏启动；失败自动重启+重试，稳定后发成功通知。
    void poll_launches() {
        std::vector<std::string> ids;
        {
            std::lock_guard<std::mutex> lk(launch_mtx_);
            for (auto& kv : pending_launches_) ids.push_back(kv.first);
        }
        if (ids.empty()) return;
        const StartupRetryPolicy policy;
        constexpr ULONGLONG kStableMs = 25000;
        for (const std::string& id : ids) {
            PendingLaunch p;
            bool have = false;
            {
                std::lock_guard<std::mutex> lk(launch_mtx_);
                auto it = pending_launches_.find(id);
                if (it == pending_launches_.end()) continue;
                const ULONGLONG now = GetTickCount64();
                if (now - it->second.last_check < 800) continue;
                it->second.last_check = now;
                p = it->second;
                have = true;
            }
            if (!have) continue;
            EmulatorInstance row;
            if (!get(id, row)) { finish_launch(id, "打开游戏失败：模拟器实例已不存在"); continue; }
            const std::string adb = adb_path();
            std::string dev_state, pid_out;
            const bool online = MumuCore::run(adb, "-s " + p.serial + " get-state", dev_state, 2000) &&
                                dev_state == "device";
            const bool has_pid = online && MumuCore::run(adb, "-s " + p.serial + " shell pidof " + p.package,
                                                          pid_out, 2500) && !pid_out.empty();
            const ULONGLONG elapsed = GetTickCount64() - p.started;
            if (elapsed < 3000) continue;   // 刚发出/刚重启，给 ADB 与游戏进程一点启动时间
            std::string why;
            bool failed = false;
            if (!online) { failed = true; why = "模拟器设备离线（可能发生图形崩溃）"; }
            else if (elapsed >= 12000 && !has_pid) { failed = true; why = "游戏进程未保持运行"; }
            else if (elapsed >= kStableMs) { finish_launch(id, "游戏已启动"); continue; }
            if (!failed) continue;

            const int failed_attempt = p.attempts;
            if (failed_attempt >= policy.max_attempts) {
                finish_launch(id, "打开游戏失败（已自动重试 " + std::to_string(policy.max_attempts - 1)
                                  + " 次）：" + why);
                continue;
            }
            const int next_attempt = failed_attempt + 1;
            bool gpu_switched = false;
            std::string prefix;
            if (!p.fallback_done && !row.gpu.empty() && gpu_preference_is_integrated(row.gpu)) {
                std::string gerr;
                if (set_gpu(id, "auto", gerr)) {
                    gpu_switched = true;
                    prefix = "检测到核显图形兼容异常，已自动切换为自动 GPU；";
                    util::trace("[emu] " + id + " launch gpu fallback: " + row.gpu + " -> auto");
                } else {
                    util::trace("[emu] " + id + " launch gpu fallback failed: " + gerr);
                }
            }
            util::trace("[emu] " + id + " launch attempt " + std::to_string(failed_attempt) + "/"
                        + std::to_string(policy.max_attempts) + " failed: " + why
                        + (gpu_switched ? " (fallback auto gpu)" : "") + "; retry " + std::to_string(next_attempt));
            std::string rerr;
            const bool restarted = restart(id, rerr, 150);
            if (!restarted) {
                if (next_attempt >= policy.max_attempts) {
                    finish_launch(id, "打开游戏失败（已自动重试 " + std::to_string(policy.max_attempts - 1)
                                      + " 次）：" + why + "；重启失败：" + rerr);
                } else {
                    std::lock_guard<std::mutex> lk(launch_mtx_);
                    auto it = pending_launches_.find(id);
                    if (it != pending_launches_.end()) {
                        it->second.attempts = next_attempt;
                        it->second.started = GetTickCount64();
                        it->second.last_error = rerr;
                        it->second.fallback_done = it->second.fallback_done || gpu_switched;
                        launch_notice_ = prefix + "重启模拟器失败（" + rerr + "），正在自动重试…";
                    }
                }
                continue;
            }
            std::string lerr;
            EmulatorInstance after;
            get(id, after);
            const bool relaunched = launch_package_once(after, p.package, lerr);
            if (!relaunched && lerr.find("未安装游戏") != std::string::npos) {
                finish_launch(id, "打开游戏失败：" + lerr);
                continue;
            }
            {
                std::lock_guard<std::mutex> lk(launch_mtx_);
                auto it = pending_launches_.find(id);
                if (it != pending_launches_.end()) {
                    it->second.attempts = next_attempt;
                    it->second.started = GetTickCount64();
                    it->second.last_error = relaunched ? std::string() : lerr;
                    it->second.fallback_done = it->second.fallback_done || gpu_switched;
                    launch_notice_ = prefix + (relaunched
                        ? ("已自动重启并重试启动游戏（第 " + std::to_string(next_attempt) + "/"
                           + std::to_string(policy.max_attempts) + " 次）…")
                        : ("重新启动游戏指令失败（" + lerr + "），正在继续自动重试…"));
                }
            }
        }
    }

    std::string take_launch_notice() {
        std::lock_guard<std::mutex> lk(launch_mtx_);
        std::string s;
        s.swap(launch_notice_);
        return s;
    }

private:
    static bool gpu_preference_is_integrated(const std::string& pref) {
        std::string device_name, e;
        bool force = true;
        const std::string spec = util::trim_ascii(pref);
        if (spec.empty() || spec == "auto" || spec == "自动") return false;
        if (!gpu_info::resolve(spec, device_name, force, e) || device_name.empty()) return false;
        const auto list = gpu_info::devices(false);
        for (const auto& d : list) if (d.name == device_name) return d.device_type == 1;
        return false;
    }
    bool launch_package_once(const EmulatorInstance& row, const std::string& pkg, std::string& err) const {
        err.clear();
        const std::wstring adb = L"\"" + util::utf8_to_wide(adb_path()) + L"\" -s \"" +
                                 util::utf8_to_wide(row.adb_serial()) + L"\" shell ";
        const auto query = mumu_detail::run_ex(
            adb + L"pm list packages " + util::utf8_to_wide(pkg), 10000);
        if (!query.launched || query.timed_out || query.exit_code != 0) {
            err = "无法查询安装状态，请确认模拟器已启动且 ADB 已连接";
            return false;
        }
        std::istringstream packages(query.out);
        std::string line;
        const std::string expected = "package:" + pkg;
        bool installed = false;
        while (std::getline(packages, line)) {
            if (util::trim_ascii(line) == expected) { installed = true; break; }
        }
        if (!installed) { err = "未安装游戏，请在模拟器内安装官方客户端后重试"; return false; }
        const auto launch = mumu_detail::run_ex(
            adb + L"monkey -p " + util::utf8_to_wide(pkg) +
            L" -c android.intent.category.LAUNCHER 1", 10000);
        if (!launch.launched || launch.timed_out || launch.exit_code != 0 ||
            launch.out.find("Events injected: 1") == std::string::npos ||
            launch.out.find("** ") != std::string::npos) {
            err = "启动指令未成功，请在模拟器画面中尝试手动打开";
            return false;
        }
        return true;
    }
    void finish_launch(const std::string& id, const std::string& notice) {
        std::lock_guard<std::mutex> lk(launch_mtx_);
        pending_launches_.erase(id);
        launch_notice_ = notice;
    }
    struct PendingLaunch {
        std::string id;
        std::string package;
        std::string serial;
        std::string last_error;
        ULONGLONG started = 0;
        ULONGLONG last_check = 0;
        int attempts = 1;
        bool fallback_done = false;
    };
    std::mutex launch_mtx_;
    std::map<std::string, PendingLaunch> pending_launches_;
    std::string launch_notice_;

public:
    bool wait_boot(const std::string& id, int timeout_sec, std::string& err) {
        if (reject_if_frozen(id, err, "等待启动")) return false;
        const bool ok = lifecycle(id, err, [timeout_sec](MumuCore& core, std::string& why,
                                                         const EmulatorInstance&) {
            return core.start(std::clamp(timeout_sec, 1, 300), why, false);
        });
        if (ok) suppress_input_churn(id);
        return ok;
    }

    bool set_gpu(const std::string& id, const std::string& spec, std::string& err) {
        err.clear();
        const std::string trimmed = util::trim_ascii(spec);
        std::string target;
        bool force_dedicated = true;
        if (!gpu_info::resolve(trimmed, target, force_dedicated, err)) return false;
        if (!gpu_info::safe_device_name(target) && !target.empty()) {
            err = "GPU 名称包含不支持的字符";
            return false;
        }
        auto tx = registry_lock(15000);
        if (!tx.acquired) return fail(err, "模拟器管理操作正在进行");
        std::unique_lock<std::mutex> guard(mtx_);
        EmulatorInstance row;
        if (!current_locked(id, row, err)) return false;
        if (row.frozen || row.is_base) return fail(err, "基础镜像已冻结，不能修改 GPU");
        if (gpu_info::intel_gpu_forbidden(row.game, target)) {
            err = "终末地实例不支持 Intel 显卡（MuMu ANGLE/Vulkan 兼容性限制），请选择自动或其他 GPU";
            return false;
        }
        if (row.gpu == target) return true;
        auto next = instances_;
        auto item = std::find_if(next.begin(), next.end(), [&](const auto& e) { return e.id == id; });
        item->gpu = target;
        item->boot_gpu.reset();
        RegistryWrite pending;
        if (!stage_registry(next, pending, err)) return false;
        guard.unlock();  // ADB refresh can take mtx_ while holding VmLock.
        // Serialize with boot/stop before publishing. For a VM from an older build,
        // preserve its pre-edit preference on the first real edit, not on a later retry.
        MumuCore core;
        std::unique_ptr<MumuCore::VmLock> vm;
        std::string why;
        if (open_vm(row, core, false, why)) {
            vm = std::make_unique<MumuCore::VmLock>(core.uuid, 2500);
            if (!vm->acquired) return fail(err, "模拟器正在执行其他操作，请稍后再设置 GPU");
            const auto pid = core.listener();
            if (pid && pid != MAXDWORD && core.owns(pid)) {
                const auto boot = MumuCore::gpu_boot_identity(pid);
                item->boot_gpu = core.gpu_for_boot(boot, &item->boot_gpu_estimated);
                if (!item->boot_gpu) {
                    if (!core.remember_gpu_for_boot(boot, row.gpu, true))
                        return fail(err, "无法记录运行中模拟器的 GPU 状态，请停止该实例后再设置");
                    item->boot_gpu = row.gpu;
                    item->boot_gpu_estimated = true;
                }
            }
        }
        guard.lock();
        if (!pending.commit()) return fail(err, "无法原子保存模拟器登记（原登记未覆盖）");
        for (auto& live : instances_) if (same_vm(live, row)) {
            live.gpu = std::move(item->gpu);
            live.boot_gpu = std::move(item->boot_gpu);
            live.boot_gpu_estimated = item->boot_gpu_estimated;
            break;
        }
        return true;
    }

    // 性能分配（CPU 核数 / 内存）：落盘并同步 .nemu 配置；运行中的实例下次启动/重启生效。
    bool set_performance(const std::string& id, int cpu_cores, int ram_mb, std::string& err) {
        err.clear();
        if (!valid_performance(cpu_cores, ram_mb, err)) return false;
        auto tx = registry_lock(15000);
        if (!tx.acquired) return fail(err, "模拟器管理操作正在进行");
        std::lock_guard<std::mutex> guard(mtx_);
        EmulatorInstance row;
        if (!current_locked(id, row, err)) return false;
        if (row.frozen || row.is_base) return fail(err, "基础镜像已冻结，不能修改性能");
        if (row.cpu_cores == cpu_cores && row.ram_mb == ram_mb) return true;
        const bool running = row.state == "running" || row.state == "starting";
        const std::string path = vm_dir(row.index) + "\\" + MumuCore::vm_name(row.index) + ".nemu";
        std::string old_xml;
        const bool had_file = util::read_file(path, old_xml);
        if (!running && had_file) {
            std::string xml = old_xml;
            if (replace_performance_xml(xml, cpu_cores, ram_mb) && !util::write_file(path, xml))
                return fail(err, "无法写入 VM 性能配置: " + path);
        }
        auto next = instances_;
        for (auto& item : next) {
            if (item.id == id) {
                item.cpu_cores = cpu_cores;
                item.ram_mb = ram_mb;
                break;
            }
        }
        if (!persist(next, err)) {
            if (!running && had_file) util::write_file(path, old_xml);
            return false;
        }
        instances_.swap(next);
        return true;
    }

    // 随绑定执行器启停：只保存勾选标记；勾选时段与执行器忙闲的对齐由 Hub 同步。
    bool set_follow_executor(const std::string& id, bool enabled, std::string& err) {
        err.clear();
        auto tx = registry_lock(15000);
        if (!tx.acquired) return fail(err, "模拟器管理操作正在进行");
        std::lock_guard<std::mutex> guard(mtx_);
        EmulatorInstance row;
        if (!current_locked(id, row, err)) return false;
        if (row.frozen || row.is_base) return fail(err, "基础镜像已冻结，不能修改随执行器启停");
        if (row.follow_executor == enabled) return true;
        auto next = instances_;
        for (auto& item : next) {
            if (item.id == id) { item.follow_executor = enabled; break; }
        }
        if (!persist(next, err)) return false;
        instances_.swap(next);
        return true;
    }

    // 记录某个实例/基础镜像当前安装的官方游戏包签名（归档到 emulators.json）。
    bool set_game_signature(const std::string& id, const std::string& signature, std::string& err) {
        err.clear();
        auto tx = registry_lock(15000);
        if (!tx.acquired) return fail(err, "模拟器管理操作正在进行");
        std::lock_guard<std::mutex> guard(mtx_);
        EmulatorInstance row;
        if (!current_locked(id, row, err)) return false;
        if (row.game_sig == signature) return true;
        auto next = instances_;
        for (auto& item : next) {
            if (item.id == id) { item.game_sig = signature; break; }
        }
        if (!persist(next, err)) return false;
        instances_.swap(next);
        return true;
    }

    // Build from vendor templates. The candidate has no public registry row until commit.
    bool rebuild_base_from_apk(const std::string& game, const std::string& apk_path,
                               const std::string& signature, EmulatorInstance& out, std::string& err,
                               const std::string& revision = {},
                               const std::function<bool(const EmulatorInstance&, std::string&)>& seed = {}) {
        const auto* preset = find_game_preset(game);
        if (!preset || !util::file_exists(apk_path) || (!revision.empty() && !seed))
            return fail(err, "基础镜像安装包或资源版本无效");
        MumuCore::VmLock build("base-build-" + game);
        if (!build.acquired) return fail(err, "该游戏正在构建基础镜像");
        load();
        for (const auto& row : list()) if (row.game == game && row.cloneable() && row.clean_base &&
                row.game_sig == signature && (revision.empty() || row.resource_revision == revision)) {
            out = row;
            return true;
        }
        std::string name = preset->label + "·基础镜像";
        std::set<std::string> names;
        for (const auto& row : list()) names.insert(row.name);
        for (int n = 2; names.count(name); ++n) name = preset->label + "·基础镜像" + std::to_string(n);
        EmulatorInstance candidate;
        if (!create_internal(game, name, "", "", candidate, err, 4, 5120, {}, true)) return false;
        MumuCore core;
        auto cleanup = [&] {
            std::string why;
            if (!open_vm(candidate, core, true, why) || !core.stop(why)) {
                util::trace("[emu-base] candidate retained index=" + std::to_string(candidate.index) + " " + why);
                return;
            }
            auto tx = registry_lock(15000);
            std::lock_guard<std::mutex> lock(mtx_);
            std::string state, parked;
            if (!tx.acquired || !reload_locked(why) ||
                std::any_of(instances_.begin(), instances_.end(), [&](const auto& r) { return r.index == candidate.index; }) ||
                !core.state(state, why) || state != "unregistered" || core.listener() != 0 ||
                !set_base_disks_readonly(candidate.index, false, why) || !recycle(candidate.index, parked, why))
                util::trace("[emu-base] candidate retained index=" + std::to_string(candidate.index) + " " + why);
        };
        const auto build_candidate = [&]() {
            if (!open_vm(candidate, core, true, err) || !start_managed(core, candidate, 180, err)) return false;
            if (!install_apk_guest(candidate, apk_path, err)) return false;
            std::string reply;
            if (!guest(candidate, "shell pm path " + preset->package, reply, 10000) ||
                util::trim_ascii(reply).rfind("package:", 0) != 0) return fail(err, "安装包未包含目标游戏");
            if (seed && !seed(candidate, err)) return false;
            if (!guest(candidate, "shell sync", reply, 30000)) return fail(err, "基础镜像写盘失败");
            if (!core.stop(err)) return false;
            auto tx = registry_lock(15000);
            if (!tx.acquired) return fail(err, "模拟器管理操作正在进行");
            std::lock_guard<std::mutex> lock(mtx_);
            if (!reload_locked(err)) return false;
            std::string state;
            if (!open_vm(candidate, core, true, err) || !core.state(state, err) || state != "unregistered" ||
                core.listener() != 0 || std::any_of(instances_.begin(), instances_.end(), [&](const auto& r) {
                    return r.index == candidate.index || r.id == candidate.id || r.vm_uuid == candidate.vm_uuid ||
                           MumuCore::same_name(r.name, candidate.name);
                })) return fail(err, "基础镜像候选身份或状态已变化");
            if (!set_base_disks_readonly(candidate.index, true, err)) return false;
            candidate.is_base = candidate.frozen = candidate.clean_base = true;
            candidate.game_sig = signature;
            candidate.resource_revision = revision;
            auto next = instances_;
            for (auto& row : next) if (row.is_base && row.game == game) row.superseded = true;
            next.push_back(candidate);
            if (!persist(next, err)) return false;
            instances_.swap(next);
            return true;
        };
        try {
            if (!build_candidate()) { cleanup(); return false; }
        } catch (const std::exception& e) {
            cleanup();
            return fail(err, e.what());
        }
        out = std::move(candidate);
        util::trace("[emu-base] published game=" + game + " id=" + out.id + " resources=" + revision);
        return true;
    }

    // Read-only against the source instance; no app lifecycle changes, no private files.
    bool arknights_snapshot(const EmulatorInstance& row, const arknights_resources::Version& version,
                            arknights_resources::Files& files, std::string& hot, std::string& local) const {
        using namespace arknights_resources;
        if (row.game != "arknights" || !arknights_client_matches(row, version.client)) return false;
        const std::string root = bundles;
        std::string pending;
        if (!guest(row, "shell \"cd " + root + "/.. && for d in HGGameUpdate/gameupdate HGDownload; do "
                        "if test -d $d; then find $d -type f -print; fi; done\"", pending, 8000) ||
            !util::trim_ascii(pending).empty()) return false;
        return guest(row, "exec-out cat " + root + "/" + hot_list, hot, 20000, manifest_limit + 1) &&
               guest(row, "exec-out cat " + root + "/" + local_list, local, 20000, manifest_limit + 1) &&
               expected_files(hot, local, version.resources, files) && arknights_inventory(row, files);
    }
    bool seed_arknights(const EmulatorInstance& source, const EmulatorInstance& candidate,
                       const arknights_resources::Version& version, const arknights_resources::Files& files,
                       const std::string& hot, const std::string& local, std::string& err,
                       const std::atomic<bool>* cancel = nullptr) const {
        using namespace arknights_resources;
        if (!arknights_client_matches(candidate, version.client)) return fail(err, "候选 APK 版本与热更不匹配");
        const auto scratch = util::runtime_temp_dir();
        if (scratch.empty()) return fail(err, "资源暂存目录不可用");
        const std::string stage = scratch + "\\ark-assets-" + util::random_hex(12);
        const auto wstage = util::utf8_to_wide(stage);
        if (!CreateDirectoryW(wstage.c_str(), nullptr)) return fail(err, "无法创建临时资源目录");
        struct Temp {
            std::wstring path;
            ~Temp() { std::error_code ec; std::filesystem::remove_all(path, ec); }
        } temp{wstage};
        std::string reply;
        const std::string root = bundles;
        if (!arknights_inventory(source, files)) return fail(err, "更新尚未完整落盘");
        namespace fs = std::filesystem;
        const auto tree = fs::path(wstage) / L"Bundles";
        const auto batch_dir = fs::path(wstage) / L"batch";
        fs::create_directory(batch_dir);
        const auto destination = " \"" + batch_dir.u8string() + "\"";
        std::vector<fs::path> batch;
        std::set<std::string> leaf_names;
        std::string command = "pull";
        const auto deadline = GetTickCount64() + 20 * 60 * 1000;
        auto transfer = [&] {
            if (batch.empty()) return true;
            const auto now = GetTickCount64();
            if (now >= deadline || (cancel && cancel->load()) ||
                !guest(source, command + destination, reply,
                       static_cast<DWORD>((std::min)(deadline - now, 300000ULL)), 1024 * 1024, cancel)) return false;
            for (const auto& item : batch) {
                const auto downloaded = batch_dir / item.filename();
                const auto attrs = GetFileAttributesW(downloaded.c_str());
                if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)))
                    return false;
                fs::create_directories((tree / item).parent_path());
                fs::rename(downloaded, tree / item);
            }
            batch.clear();
            leaf_names.clear();
            command = "pull";
            return true;
        };
        for (const auto& entry : files) {
            const auto path = fs::u8path(entry.first);
            const auto leaf = path.filename().u8string();
            if ((command.size() + root.size() + entry.first.size() > 8000 || leaf_names.count(leaf)) && !transfer())
                return fail(err, "读取已验证的明日方舟公共资源失败");
            leaf_names.insert(leaf);
            batch.push_back(path);
            command += " \"" + root + "/" + entry.first + "\"";
        }
        if (!transfer()) return fail(err, "读取已验证的明日方舟公共资源失败");
        arknights_resources::Files actual;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(tree)) {
            const auto attrs = GetFileAttributesW(entry.path().c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
                return fail(err, "资源目录包含链接或无法读取");
            if (entry.is_directory()) continue;
            if (!entry.is_regular_file()) return fail(err, "资源目录包含非普通文件");
            actual.emplace(entry.path().lexically_relative(tree).generic_u8string(), entry.file_size());
        }
        if (actual != files) return fail(err, "读取后的资源清单不完整");
        const std::string parent = root.substr(0, root.find_last_of('/'));
        // Android scoped storage allows shell mkdir, but ADB sync may reject creating
        // nested app-owned directories during a recursive push. Create only allowlisted parents.
        auto shell_quote = [](const std::string& s) {
            std::string q = "'";
            for (char c : s) { if (c == '\'') q += "'\\''"; else q += c; }
            return q + "'";
        };
        std::set<std::string> dirs{root};
        for (const auto& entry : files) {
            const auto separator = entry.first.find_last_of('/');
            if (separator != std::string::npos) dirs.insert(root + "/" + entry.first.substr(0, separator));
        }
        std::string mkdir = "mkdir -p";
        auto create_dirs = [&] {
            if (mkdir == "mkdir -p") return true;
            const bool ok = guest(candidate, "shell \"" + mkdir + "\"", reply, 30000, 1024 * 1024, cancel);
            mkdir = "mkdir -p";
            return ok;
        };
        for (const auto& dir : dirs) {
            const auto quoted = shell_quote(dir);
            if (mkdir.size() + quoted.size() > 8000 && !create_dirs())
                return fail(err, "无法创建候选资源目录");
            mkdir += " " + quoted;
        }
        if (!create_dirs() ||
            !guest(candidate, "push \"" + tree.u8string() + "\" " + parent + "/", reply, 20 * 60 * 1000, 1024 * 1024, cancel))
            return fail(err, "写入候选的明日方舟公共资源失败");
        std::string new_hot, new_local, source_hot, source_local;
        Files copied;
        if (!arknights_snapshot(candidate, version, copied, new_hot, new_local) || copied != files ||
            new_hot != hot || new_local != local ||
            !arknights_snapshot(source, version, copied, source_hot, source_local) || copied != files ||
            source_hot != hot || source_local != local)
            return fail(err, "热更资源在复制期间变化，保留原基础镜像");
        return true;
    }

    // MuMu Core 以 headless 启动时 guest 的 nemuinput 服务会每 5 秒重启一次，短暂创建
    // 带 TOUCH 能力的 uinput 触屏（Xiaomi Input）后退出；触屏有无切换触发 Android
    // TOUCHSCREEN 配置变更，未声明 configChanges 的 Activity（如米哈游 SDK 登录页）被销毁
    // 重建并清空输入。运行期通过 init 控制属性停用该服务，而非用户主动触发，不涉及宿主窗口。
    bool suppress_input_churn(const std::string& id) {
        EmulatorInstance row;
        if (!get(id, row)) return false;
        std::string out;
        return MumuCore::run(adb_path(), "-s " + row.adb_serial() +
                             " shell setprop ctl.stop nemuinput", out, 2500);
    }

    bool package_running(const EmulatorInstance& row, const std::string& pkg) const {
        if (pkg.empty()) return false;
        std::string out;
        return MumuCore::run(adb_path(), "-s " + row.adb_serial() + " shell pidof " + pkg, out, 2500) &&
               !util::trim_ascii(out).empty();
    }

    // 前台包名判断：游戏进程可能留在后台（甚至只有 PushService），此时 pidof 仍为真。
    // 自动化前必须确认游戏 Activity 在前台；否则先带回前台，避免 SRC 等只凭进程或
    // am start 的 Warning 误判成功，随后却一直看到 Chrome/桌面。
    bool package_foreground(const EmulatorInstance& row, const std::string& pkg) const {
        if (pkg.empty()) return false;
        std::string out;
        if (!MumuCore::run(adb_path(), "-s " + row.adb_serial() +
                              " shell dumpsys activity activities", out, 3500))
            return package_running(row, pkg);
        std::istringstream lines(out);
        std::string line;
        bool saw_top = false;
        const std::string needle = " " + pkg + "/";
        while (std::getline(lines, line)) {
            if (line.find("topResumedActivity") == std::string::npos &&
                line.find("mResumedActivity") == std::string::npos &&
                line.find("ResumedActivity:") == std::string::npos)
                continue;
            saw_top = true;
            if (line.find(needle) != std::string::npos ||
                line.find("{" + pkg + "/") != std::string::npos)
                return true;
        }
        return saw_top ? false : package_running(row, pkg);
    }

    // 启动自动化前的托管准备：确保模拟器就绪并把游戏切到前台；仅在后台有进程时也重新拉起。
    bool ensure_package_running(const std::string& id, const std::string& pkg, int wait_sec,
                                bool& opened, std::string& err) {
        opened = false;
        err.clear();
        if (pkg.empty()) { err = "未配置游戏包名"; return false; }
        EmulatorInstance row;
        if (!get(id, row)) { err = "模拟器实例不存在"; return false; }
        if (row.frozen || row.is_base) { err = "基础镜像已冻结，不能打开游戏"; return false; }
        if (!start(id, err, 120)) { err = "模拟器未就绪：" + err; return false; }
        if (!get(id, row)) { err = "模拟器实例不存在"; return false; }
        if (package_foreground(row, pkg)) return true;
        opened = true;
        std::string lerr;
        if (!launch_package_once(row, pkg, lerr)) { err = lerr; return false; }
        const ULONGLONG deadline = GetTickCount64() + (ULONGLONG)(std::max)(1, wait_sec) * 1000ULL;
        while (GetTickCount64() < deadline) {
            if (package_foreground(row, pkg)) return true;
            Sleep(500);
        }
        err = "等待游戏进入前台超时";
        return false;
    }

    bool install_apk(const std::string& id, const std::string& apk_path, std::string& err) {
        err.clear();
        EmulatorInstance inst;
        if (!get(id, inst)) { err = "模拟器实例不存在: " + id; return false; }
        if (inst.frozen || inst.is_base) { err = "基础镜像已冻结，不能安装 APK"; return false; }
        return install_apk_guest(inst, apk_path, err);
    }

    bool remove(const std::string& id, std::string& err) {
        err.clear();
        auto tx = registry_lock(15000);
        if (!tx.acquired) return fail(err, "模拟器管理操作正在进行");
        std::lock_guard<std::mutex> guard(mtx_);
        EmulatorInstance row;
        if (!current_locked(id, row, err)) return false;
        if (row.frozen || row.is_base) return fail(err, "基础镜像已冻结，请先解冻后再删除");
        for (const auto& other : instances_) {
            if (other.id != id && other.base_image_id == id)
                return fail(err, "存在基于该基础镜像创建的模拟器，不能删除基础镜像");
        }
        if (row.vm_uuid.empty()) return fail(err, "旧登记未绑定 VM UUID，不能安全删除");
        MumuCore core;
        if (!open_vm(row, core, true, err)) return false;
        MumuCore::VmLock vm(core.uuid, 10000);
        if (!vm.acquired) return fail(err, "模拟器正在执行其他操作");
        std::string status;
        if (!open_vm(row, core, true, err) || !core.state(status, err)) return false;
        if (status == "aborted") return fail(err, "VM 已异常退出 (aborted)，请先停止后再删除");
        if (status != "poweroff" && status != "unregistered") return fail(err, "VM 未停止: " + status);

        // 先读取磁盘 UUID：注销 VM 后释放其媒体表登记，防止槽位复用/新路径注册时冲突。
        uint32_t d_type = 0, o_type = 0;
        GUID d_uuid{}, d_mod{}, o_uuid{}, o_mod{};
        std::string ierr;
        const bool have_data = mumu_provision::inspect_vdi(vm_dir(row.index) + "\\data.vdi", d_type, d_uuid, d_mod, ierr);
        const bool have_ota = mumu_provision::inspect_vdi(vm_dir(row.index) + "\\ota.vdi", o_type, o_uuid, o_mod, ierr);

        auto next = instances_;
        next.erase(std::remove_if(next.begin(), next.end(), [&](const auto& item) { return item.id == id; }), next.end());
        RegistryWrite pending;
        if (!stage_registry(next, pending, err)) return false;
        if (!core.unregister_stopped(err) || !open_vm(row, core, true, err)) return false;
        std::string cerr;
        if (have_data && !mumu_provision::close_medium(d_uuid, cerr))
            util::trace("[emu] " + id + " close_medium(data) skipped: " + util::trim_ascii(cerr));
        if (have_ota && !mumu_provision::close_medium(o_uuid, cerr))
            util::trace("[emu] " + id + " close_medium(ota) skipped: " + util::trim_ascii(cerr));
        std::string parked;
        if (!prepare_recycle(row.index, parked, err)) return false;
        // Precompute both names. After the rename neither commit nor rollback allocates.
        RecycleMove move{util::utf8_to_wide(vm_dir(row.index)), util::utf8_to_wide(parked)};
        if (!move.park()) return fail(err, "不能移入回收区，目录可能被占用: " + std::to_string(GetLastError()));
        if (!pending.commit()) {
            const bool restored = move.restore();
            return fail(err, restored ? "无法原子保存模拟器登记，已恢复原目录" :
                "无法原子保存模拟器登记；无法恢复原目录，实例数据仍在: " + parked);
        }
        move.armed = false;
        instances_.swap(next);
        return true;
    }

    void refresh_status() {
        std::vector<EmulatorInstance> snap;
        uint64_t seq;
        {
            auto tx = registry_lock();
            if (!tx.acquired) return;
            std::lock_guard<std::mutex> lk(mtx_);
            std::string err;
            if (!reload_locked(err)) return;
            seq = ++refresh_seq_;
            snap = instances_;
            // Rotate only the private snapshot so a persistently offline VM cannot starve others.
            if (!snap.empty()) std::rotate(snap.begin(), snap.begin() + refresh_cursor_++ % snap.size(), snap.end());
        }
        if (snap.empty()) return;

        emulator_detail::AdbDevices devices;
        if (util::file_exists(adb_path())) {
            std::string out;
            if (MumuCore::run(adb_path(), "devices", out, 5000)) devices.parse(out);
        }

        bool tried = false;
        for (auto& item : snap) {
            item.boot_gpu.reset();
            item.boot_gpu_estimated = false;
            if (item.frozen || item.is_base) {
                item.state = "stopped";
                item.adb_online = false;
                item.last_error.clear();
                continue;
            }
            MumuCore core;
            std::string status, why;
            item.adb_online = false;
            item.last_error.clear();
            if (!open_vm(item, core, false, why) || !core.state(status, why)) {
                item.state = "error";
                item.last_error = why;
            } else if (status == "unregistered" || status == "poweroff") {
                item.state = "stopped";
            } else if (status == "aborted") {
                item.state = "running";  // Keep the GUI Stop action available.
                item.last_error = "VM 已异常退出 (aborted)，请先停止";
            } else if (status == "running" || status == "starting") {
                const auto pid = emulator_detail::refresh_adb(item, core, status, devices, [&](DWORD pid) {
                    // Periodic refresh runs on the backend. Never add ADB waits on the UI thread.
                    if (tried || (GetCurrentThreadId() == creator_thread_ && IsGUIThread(FALSE))) return false;
                    std::lock_guard<std::mutex> lk(mtx_);
                    tried = adb_retry_[item.index].claim(pid, GetTickCount64());
                    return tried;
                });
                if (pid) item.boot_gpu = core.gpu_for_boot(MumuCore::gpu_boot_identity(pid), &item.boot_gpu_estimated);
            } else if (MumuCore::transitional_state(status)) {
                item.state = "starting";   // busy transition (stopping/saving/restoring), not an error
            } else {
                item.state = "error";
                item.last_error = "MuMu VM state: " + status;
            }
        }
        std::lock_guard<std::mutex> lk(mtx_);
        if (seq <= last_refresh_seq_) return;
        last_refresh_seq_ = seq;
        for (auto& row : instances_) {
            const auto it = std::find_if(snap.begin(), snap.end(), [&](const auto& item) { return same_vm(row, item); });
            if (it != snap.end()) {
                row.state = it->state;
                row.adb_online = it->adb_online;
                row.last_error = it->last_error;
                if (row.gpu == it->gpu) {
                    row.boot_gpu = it->boot_gpu;
                    row.boot_gpu_estimated = it->boot_gpu_estimated;
                }
            }
        }
    }

    void load() {
        auto tx = registry_lock(5000);   // brief wait: never leave instances_ empty on a startup collision
        if (!tx.acquired) return;
        std::lock_guard<std::mutex> lk(mtx_);
        std::string err;
        reload_locked(err);
    }

private:
    bool guest(const EmulatorInstance& row, const std::string& args, std::string& out,
               DWORD timeout, size_t limit = 1024 * 1024, const std::atomic<bool>* cancel = nullptr) const {
        MumuCore core;
        if (row.vm_uuid.empty() || !open_vm(row, core, false, out)) return false;
        const auto pid = core.listener();
        if (!pid || pid == MAXDWORD || !core.owns(pid)) return false;
        const auto r = mumu_detail::run_ex(util::utf8_to_wide("\"" + adb_path() + "\" -s " + row.adb_serial() + " " + args), timeout, limit, cancel);
        out = r.out;
        return r.launched && !r.timed_out && r.exit_code == 0 && core.listener() == pid && core.owns(pid);
    }
    bool install_apk_guest(const EmulatorInstance& row, const std::string& apk_path, std::string& err) const {
        if (!util::file_exists(apk_path)) return fail(err, "安装包不存在: " + apk_path);
        std::string out;
        const bool installed = guest(row, "install -r \"" + apk_path + "\"", out, 300000);
        out = util::trim_ascii(out);
        const auto last = out.find_last_of('\n');
        if (!installed || out.substr(last == std::string::npos ? 0 : last + 1) != "Success")
            return fail(err, out.empty() ? "ADB 安装失败" : out);

        return true;
    }
    bool arknights_client_matches(const EmulatorInstance& row, const std::string& version) const {
        std::string out;
        return guest(row, "shell \"dumpsys package com.hypergryph.arknights | grep versionName=\"", out, 10000) &&
               util::trim_ascii(out) == "versionName=" + version;
    }
    bool arknights_inventory(const EmulatorInstance& row, const arknights_resources::Files& files) const {
        std::string out;
        // Reject links and non-regular entries; verify every member before ADB copies the tree.
        const std::string root = arknights_resources::bundles;
        return guest(row, "shell \"test ! -L " + root + " && cd " + root +
                          " && test -z \\\"$(find . ! -type d ! -type f -print)\\\""
                          " && find . -type f -exec stat -c '%s %n' {} +\"",
                     out, 45000, 8 * 1024 * 1024) && arknights_resources::matches_inventory(out, files);
    }
    // One per host: VMM VM names and host ADB ports are shared across data roots.
    static MumuCore::VmLock registry_lock(DWORD wait_ms = 0) { return MumuCore::VmLock("emulator-registry-v1", wait_ms); }
    static bool fail(std::string& err, const std::string& message) { err = message; return false; }
    static bool same_vm(const EmulatorInstance& a, const EmulatorInstance& b) {
        return a.id == b.id && a.index == b.index && a.port == b.port && a.vm_uuid == b.vm_uuid;
    }
    std::string vm_dir(int index) const { return core_root() + "\\vms\\" + MumuCore::vm_name(index); }

    static std::string guid_text(const GUID& guid) {
        char text[37];
        std::snprintf(text, sizeof(text), "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
            static_cast<unsigned long>(guid.Data1), unsigned(guid.Data2), unsigned(guid.Data3),
            unsigned(guid.Data4[0]), unsigned(guid.Data4[1]), unsigned(guid.Data4[2]),
            unsigned(guid.Data4[3]), unsigned(guid.Data4[4]), unsigned(guid.Data4[5]),
            unsigned(guid.Data4[6]), unsigned(guid.Data4[7]));
        return text;
    }
    static std::string new_guid() {
        GUID guid{};
        wchar_t text[39]{};
        if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, text, 39)) return {};
        return util::wide_to_utf8(std::wstring(text + 1, 36));
    }

    // Inspect the original path, not its canonical (junction-resolved) spelling.
    static bool safe_path(const std::string& path, bool directory) {
        const auto p = std::filesystem::u8path(path);
        if (!p.is_absolute() || p.root_name().native().size() != 2 || p.root_name().native()[1] != L':') return false;
        if (GetDriveTypeW(p.root_path().c_str()) != DRIVE_FIXED) return false;
        for (auto q = p; ; q = q.parent_path()) {
            if (q.filename() == L".." || q.filename() == L".") return false;
            const auto attrs = GetFileAttributesW(q.c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) ||
                ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) != (q != p || directory)) return false;
            if (q == q.root_path()) return true;
            if (q.parent_path() == q || q.parent_path().empty()) return false;
        }
    }
    static bool safe_tree(const std::string& dir) {
        if (!safe_path(dir, true)) return false;
        std::error_code ec;
        const std::filesystem::recursive_directory_iterator end;
        for (auto it = std::filesystem::recursive_directory_iterator(std::filesystem::u8path(dir), ec);
             !ec && it != end; it.increment(ec)) {
            const auto attrs = GetFileAttributesW(it->path().c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))) return false;
        }
        return !ec;
    }
    static bool replace_performance_xml(std::string& xml, int cpu_cores, int ram_mb) {
        auto replace_attr = [&](const std::string& open, const std::string& close, const std::string& value) {
            const size_t p = xml.find(open);
            if (p == std::string::npos) return false;
            const size_t begin = p + open.size();
            const size_t q = xml.find(close, begin);
            if (q == std::string::npos) return false;
            if (xml.compare(begin, q - begin, value) == 0) return false;
            xml.replace(begin, q - begin, value);
            return true;
        };
        const bool cpu_changed = replace_attr("<CPU count=\"", "\"", std::to_string(cpu_cores));
        const bool ram_changed = replace_attr("<Memory RAMSize=\"", "\"", std::to_string(ram_mb));
        return cpu_changed || ram_changed;
    }
    // Recheck on every registration, including after a failed launch rolls back.
    bool start_managed(MumuCore& core, const EmulatorInstance& row, int seconds, std::string& err) const {
        return core.start(std::clamp(seconds, 1, 300), err, true, [&](std::string& why) {
            try { return repair_vm_media_registry(row, core.uuid, why); }
            catch (const std::exception& e) { return fail(why, e.what()); }
        });
    }
    bool repair_vm_media_registry(const EmulatorInstance& row, const std::string& vm, std::string& err) const {
        err.clear();
        const std::string dir = vm_dir(row.index);
        const std::string path = dir + "\\" + MumuCore::vm_name(row.index) + ".nemu";
        std::string xml;
        if (!util::read_file(path, xml)) return fail(err, "无法读取 VM 配置: " + path);
        const auto original = xml;
        const auto disk_path = std::filesystem::u8path(core_root()) / L"system.vdi";
        if (!mumu_media::ensure_system(xml, disk_path, vm, err)) return false;
        const bool missing_system = original != xml;
        EmulatorInstance base;
        bool has_base = false;
        if (!row.base_image_id.empty()) {
            EmulatorInstance found;
            if (get(row.base_image_id, found)) { base = found; has_base = true; }
        }
        std::string added;
        for (const auto& filename : { std::string("data.vdi"), std::string("ota.vdi") }) {
            const std::string disk = dir + "\\" + filename;
            uint32_t dtype = 0;
            GUID duuid{}, dmod{};
            if (!mumu_provision::inspect_vdi(disk, dtype, duuid, dmod, err)) return false;
            const std::string uuid_text = mumu_provision::detail::uuid(duuid);
            if (xml.find("<HardDisk uuid=\"{" + uuid_text + "}\"") != std::string::npos)
                continue;
            if ((dtype == 4) != has_base || (!row.base_image_id.empty() && !has_base))
                return fail(err, "VM 磁盘与父盘登记不符: " + filename);
            if (has_base) {
                const std::string parent = vm_dir(base.index) + "\\" + filename;
                if (!util::file_exists(parent))
                    return fail(err, "基础镜像缺少磁盘，无法修复 VM 媒体表: " + parent);
                const auto pi = mumu_provision::detail::vdi_info(std::filesystem::u8path(parent));
                const auto ci = mumu_provision::detail::vdi_info(std::filesystem::u8path(disk));
                if (!IsEqualGUID(pi.uuid, ci.parent)) return fail(err, "VM 父盘 UUID 不符: " + filename);
                added += "\n        " + mumu_provision::diff_registry_xml(parent, disk);
            } else {
                added += "\n        " + mumu_provision::normal_registry_xml(duuid, filename.c_str());
            }
        }
        if (!added.empty()) {
            const auto close_pos = xml.find("</HardDisks>");
            xml.insert(close_pos, added + "\n      ");
        }
        replace_performance_xml(xml, row.cpu_cores, row.ram_mb);
        if (xml == original) return true;
        auto verified = xml;
        if (!mumu_media::ensure_system(verified, disk_path, vm, err) || verified != xml) return false;
        if (!mumu_media::commit(path, original, xml)) return fail(err, "VM 配置已变化或无法原子保存: " + path);
        if (missing_system || !added.empty()) util::trace("[emu] repaired media registry index=" +
            std::to_string(row.index) + (missing_system ? " system.vdi" : "") + (!added.empty() ? " data/ota" : ""));
        return true;
    }
    bool open_vm(const EmulatorInstance& row, MumuCore& core, bool inspect_tree, std::string& err, const std::string& expected_uuid = {}) const {
        const auto path = vm_dir(row.index);
        if (!safe_path(path + "\\" + MumuCore::vm_name(row.index) + ".nemu", false) ||
            !safe_path(path + "\\data.vdi", false) || !safe_path(path + "\\ota.vdi", false) ||
            (inspect_tree && !safe_tree(path))) return fail(err, "VM 目录缺失或不安全: " + path);
        if (!core.select(row.index) || core.addr != row.adb_serial() ||
            (!row.vm_uuid.empty() && core.uuid != row.vm_uuid) ||
            (!expected_uuid.empty() && core.uuid != expected_uuid)) return fail(err, "VM 配置、UUID 或 ADB 端口与登记不符: " + row.id);
        return true;
    }
    struct RecycleMove {
        std::wstring source, destination;
        bool armed = false;
        bool park() noexcept {
            armed = MoveFileExW(source.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE;
            return armed;
        }
        bool restore() noexcept {
            if (!armed) return true;
            if (!MoveFileExW(destination.c_str(), source.c_str(), MOVEFILE_WRITE_THROUGH)) return false;
            armed = false;
            return true;
        }
        ~RecycleMove() { restore(); }
    };
    bool prepare_recycle(int index, std::string& dest, std::string& err) const {
        const auto source = vm_dir(index);
        if (!safe_tree(source)) return fail(err, "VM 目录已变化或不安全: " + source);
        for (const auto& basename : {MumuCore::vm_name(index) + ".nemu", std::string("data.vdi"), std::string("ota.vdi")}) {
            const auto file = util::utf8_to_wide(source + "\\" + basename);
            HANDLE probe = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                       FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (probe == INVALID_HANDLE_VALUE) return fail(err, "VM 配置或虚拟磁盘被占用或不可读: " + basename);
            CloseHandle(probe);
        }
        const auto dir = core_root() + "\\recycle";
        if (!CreateDirectoryW(util::utf8_to_wide(dir).c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
            return fail(err, "不能创建回收目录: " + std::to_string(GetLastError()));
        if (!safe_path(dir, true)) return fail(err, "回收目录不安全: " + dir);
        const auto suffix = new_guid();
        if (suffix.empty()) return fail(err, "不能生成回收目录名");
        dest = dir + "\\" + MumuCore::vm_name(index) + "-" + suffix;
        return true;
    }
    bool recycle(int index, std::string& dest, std::string& err) const {
        if (!prepare_recycle(index, dest, err)) return false;
        if (!MoveFileExW(util::utf8_to_wide(vm_dir(index)).c_str(), util::utf8_to_wide(dest).c_str(), MOVEFILE_WRITE_THROUGH))
            return fail(err, "不能移入回收区，目录可能被占用: " + std::to_string(GetLastError()));
        return true;
    }

    // VDI 1.x stores the logical disk size at 0x170, not the sparse file length.
    static bool read_disk_capacity(const std::string& path, int& mb) {
        HANDLE file = CreateFileW(util::utf8_to_wide(path).c_str(), GENERIC_READ, FILE_SHARE_READ,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        unsigned char bytes[0x178]{};
        DWORD count = 0;
        const bool ok = ReadFile(file, bytes, sizeof(bytes), &count, nullptr) && count == sizeof(bytes);
        CloseHandle(file);
        if (!ok || bytes[64] != 0x7f || bytes[65] != 0x10 || bytes[66] != 0xda || bytes[67] != 0xbe ||
            bytes[70] != 1 || bytes[71] != 0) return false;
        uint64_t capacity = 0;
        for (int i = 0; i < 8; ++i) capacity |= static_cast<uint64_t>(bytes[0x170 + i]) << (8 * i);
        const auto capacity_mb = capacity / (1024 * 1024);
        if (!capacity_mb || capacity_mb > 0x7fffffff) return false;
        mb = static_cast<int>(capacity_mb);
        return true;
    }
    static bool read_registry(const std::string& path, std::string& out) {
        HANDLE file = CreateFileW(util::utf8_to_wide(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER size{};
        BY_HANDLE_FILE_INFORMATION info{};
        bool ok = GetFileInformationByHandle(file, &info) &&
                  !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
                  GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart <= 1024 * 1024;
        if (ok) {
            out.resize(static_cast<size_t>(size.QuadPart));
            DWORD count = 0;
            ok = ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &count, nullptr) && count == out.size();
        }
        CloseHandle(file);
        return ok;
    }
    bool reload_locked(std::string& err) {
        const auto path = dir_ + "\\emulators.json";
        if (!safe_path(dir_, true)) return fail(err, "模拟器登记目录不安全或不存在");
        auto attrs = GetFileAttributesW(util::utf8_to_wide(path).c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            if (GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND)
                return fail(err, "无法检查模拟器登记");
            instances_.clear();
            return true;
        }
        std::string content;
        mj::Value doc;
        if (!safe_path(path, false) || !read_registry(path, content) || !mj::try_parse(content, doc))
            return fail(err, "模拟器登记不可读、不安全或已损坏");
        const auto* arr = doc.find("emulators");
        if (!arr || !arr->is_array()) return fail(err, "模拟器登记格式错误");
        std::vector<EmulatorInstance> next;
        std::set<int> slots;
        std::set<std::string> uuids;
        for (const auto& value : arr->items()) {
            const auto* port = value.find("port");
            const auto* index = value.find("index");
            const auto* uuid = value.find("vm_uuid");
            const auto* name = value.find("name");
            const auto* game = value.find("game");
            const auto* gpu = value.find("gpu");
            const auto* is_base = value.find("is_base");
            const auto* frozen = value.find("frozen");
            const auto* base_image = value.find("base_image_id");
            if (!port || !port->is_int() || port->as_int() < kPortBase || port->as_int() >= kPortBase + kMaxInstances ||
                (index && (!index->is_int() || index->as_int() != port->as_int() - kPortBase)) ||
                (name && !name->is_string()) || (game && !game->is_string()) || (uuid && !uuid->is_string()) ||
                (is_base && !is_base->is_bool()) || (frozen && !frozen->is_bool()) ||
                (base_image && !base_image->is_string()) ||
                (gpu && (!gpu->is_string() || !gpu_info::safe_device_name(gpu->as_string()) &&
                        !gpu->as_string().empty())))
                return fail(err, "模拟器登记包含无效索引、端口或字段");
            auto row = EmulatorInstance::from_json(value);
            if (row.id.empty() || row.id.size() > 128 || row.id.find_first_not_of(
                    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") != std::string::npos ||
                util::trim_ascii(row.name).empty() || std::any_of(row.name.begin(), row.name.end(), [](unsigned char ch) {
                    return ch < 32 || ch == 127;
                }) || (!row.game.empty() && !find_game_preset(row.game)) ||
                !slots.insert(row.index).second ||
                (!row.vm_uuid.empty() && (!valid_mumu_vm_id(row.vm_uuid) || !uuids.insert(row.vm_uuid).second)) ||
                std::any_of(next.begin(), next.end(), [&](const auto& prior) {
                    return MumuCore::same_name(prior.id, row.id) || MumuCore::same_name(prior.name, row.name);
                })) return fail(err, "模拟器登记含无效或重复的实例: " + row.id);
            const auto prior = std::find_if(instances_.begin(), instances_.end(), [&](const auto& item) { return same_vm(row, item); });
            if (prior != instances_.end()) {
                row.state = prior->state;
                row.adb_online = prior->adb_online;
                row.last_error = prior->last_error;
                row.boot_gpu = prior->boot_gpu;
                row.boot_gpu_estimated = prior->boot_gpu_estimated;
            }
            next.push_back(std::move(row));
        }
        instances_.swap(next);
        return true;
    }
    bool current_locked(const std::string& id, EmulatorInstance& out, std::string& err) {
        const auto old = std::find_if(instances_.begin(), instances_.end(), [&](const auto& row) { return row.id == id; });
        const bool seen = old != instances_.end();
        const EmulatorInstance expected = seen ? *old : EmulatorInstance{};
        if (!reload_locked(err)) return false;
        for (const auto& row : instances_) if (row.id == id) {
            if (seen && !same_vm(expected, row)) return fail(err, "模拟器登记已变化，请刷新并重新确认: " + id);
            out = row;
            return true;
        }
        return fail(err, "模拟器实例不存在: " + id);
    }
    struct RegistryWrite {
        std::wstring path, temp;
        bool owned = false;
        bool commit() noexcept {
            if (!owned || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                return false;
            owned = false;
            return true;
        }
        ~RegistryWrite() { if (owned) DeleteFileW(temp.c_str()); }
    };
    bool stage_registry(const std::vector<EmulatorInstance>& rows, RegistryWrite& pending, std::string& err) const {
        if (!safe_path(dir_, true)) return fail(err, "模拟器登记目录不安全或不存在");
        auto doc = mj::Value::object(), arr = mj::Value::array();
        for (const auto& row : rows) {
            auto item = row.to_json(false);
            // Keep the runtime-only fields neutral even when other VMs are up.
            item.set("state", "stopped"); item.set("adb_online", false); item.set("last_error", "");
            arr.push(std::move(item));
        }
        doc.set("emulators", std::move(arr));
        doc.set("updated_at", util::now_sec());
        const auto bytes = mj::Value::dump_pretty(doc);
        const auto suffix = new_guid();
        if (suffix.empty() || bytes.size() > 1024 * 1024) return fail(err, "不能生成模拟器登记文件");
        pending.path = util::utf8_to_wide(dir_ + "\\emulators.json");
        pending.temp = pending.path + L"." + util::utf8_to_wide(suffix) + L".tmp";
        HANDLE file = CreateFileW(pending.temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return fail(err, "无法创建模拟器登记临时文件");
        pending.owned = true;
        DWORD written = 0;
        const bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
                        written == bytes.size() && FlushFileBuffers(file);
        CloseHandle(file);
        return ok || fail(err, "无法准备模拟器登记（原登记未覆盖）");
    }
    bool persist(const std::vector<EmulatorInstance>& rows, std::string& err) const {
        RegistryWrite pending;
        if (!stage_registry(rows, pending, err)) return false;
        return pending.commit() || fail(err, "无法原子保存模拟器登记（原登记未覆盖）");
    }
    template<class Action>
    bool lifecycle(const std::string& id, std::string& err, Action action) {
        err.clear();
        MumuCore core;
        std::unique_ptr<MumuCore::VmLock> vm;
        EmulatorInstance row;
        {
            auto tx = registry_lock(15000);
            if (!tx.acquired) return fail(err, "模拟器管理操作正在进行");
            {
                std::lock_guard<std::mutex> guard(mtx_);
                if (!current_locked(id, row, err)) return false;
            }
            if (!core.installed() || !open_vm(row, core, false, err)) {
                if (err.empty()) err = "MuMu Core 未部署";
                return false;
            }
            if (gpu_info::intel_gpu_forbidden(row.game, row.gpu)) {
                err = "终末地实例不支持 Intel 显卡（MuMu ANGLE/Vulkan 兼容性限制），请先在模拟器页把模拟 GPU 改为自动选择或其他 GPU";
                return false;
            }
            core.gpu_preference = row.gpu;
            vm = std::make_unique<MumuCore::VmLock>(core.uuid, 15000);
            if (!vm->acquired) return fail(err, "模拟器正在执行其他操作");
        }
        const bool ok = action(core, err, row);
        vm.reset();
        refresh_status();
        return ok;
    }

    std::string dir_;
    std::string root_;
    mutable std::mutex mtx_;
    const DWORD creator_thread_ = GetCurrentThreadId();
    size_t refresh_cursor_ = 0;
    uint64_t refresh_seq_ = 0, last_refresh_seq_ = 0;
    emulator_detail::AdbRetry adb_retry_[kMaxInstances]{};
    std::vector<EmulatorInstance> instances_;
};

}  // namespace hub
