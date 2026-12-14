// 自托管模拟器：只支持 MuMu Core（纯内核，无厂商 UI）。AVD 分支已移除。
// 目录布局：
//   <emulators>\mumu-core\{system.vdi,device\,vms\MaaHub-MuMu-<n>\}
//   <emulators>\sdk\platform-tools\adb.exe
//   <state>\emulators.json
#pragma once
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "json.hpp"
#include "mumu_manager.hpp"
#include "util.hpp"

namespace hub {

struct EmulatorGamePreset {
    std::string key;
    std::string label;
    std::string package;
    int width = 1280;
    int height = 720;
};

struct EmulatorRuntimeStatus {
    std::string root;
    bool adb_ready = false;
    bool core_ready = false;

    mj::Value to_json() const {
        mj::Value v = mj::Value::object();
        v.set("ready", adb_ready && core_ready);
        v.set("adb_ready", adb_ready);
        v.set("core_ready", core_ready);
        v.set("mode", "mumu-core");
        v.set("root", root);
        return v;
    }
};

struct EmulatorInstance {
    std::string id;                 // 稳定标识（执行器按它绑定）
    int index = 0;                  // MuMu 内核实例序号 → MaaHub-MuMu-<index>
    std::string name;
    std::string game;               // 游戏预设 key，空 = 未指定
    int port = 16484;               // ADB 转发端口
    int width = 1280;
    int height = 720;
    int dpi = 240;
    int cpu_cores = 4;
    int ram_mb = 4096;
    int disk_mb = 32768;
    bool headless = true;
    double created_at = 0;

    // 运行时（不持久化）
    std::string state = "stopped";  // stopped | starting | running | error
    bool adb_online = false;
    std::string last_error;

    std::string adb_serial() const { return "127.0.0.1:" + std::to_string(port); }

    mj::Value to_json() const {
        mj::Value v = mj::Value::object();
        v.set("id", id);
        v.set("index", (int64_t)index);
        v.set("name", name);
        v.set("game", game);
        v.set("port", (int64_t)port);
        v.set("width", (int64_t)width);
        v.set("height", (int64_t)height);
        v.set("dpi", (int64_t)dpi);
        v.set("cpu_cores", (int64_t)cpu_cores);
        v.set("ram_mb", (int64_t)ram_mb);
        v.set("disk_mb", (int64_t)disk_mb);
        v.set("headless", headless);
        v.set("image_tag", "mumu-core");
        v.set("adb_serial", adb_serial());
        v.set("created_at", created_at);
        v.set("state", state);
        v.set("adb_online", adb_online);
        v.set("last_error", last_error);
        return v;
    }

    static EmulatorInstance from_json(const mj::Value& v) {
        EmulatorInstance e;
        e.id = v.get_str("id", "");
        e.index = (int)v.get_int("index", -1);
        e.name = v.get_str("name", e.id);
        e.game = v.get_str("game", "");
        e.port = (int)v.get_int("port", 0);
        e.width = (int)v.get_int("width", 1280);
        e.height = (int)v.get_int("height", 720);
        e.dpi = (int)v.get_int("dpi", 240);
        e.cpu_cores = (int)v.get_int("cpu_cores", 4);
        e.ram_mb = (int)v.get_int("ram_mb", 4096);
        e.disk_mb = (int)v.get_int("disk_mb", 32768);
        e.headless = v.get_bool("headless", true);
        e.created_at = (double)v.get_int("created_at", 0);
        if (e.index < 0 && e.port >= 16484) e.index = e.port - 16484;
        return e;
    }
};

class EmulatorManager {
public:
    static constexpr int kPortBase = 16484;
    static constexpr int kMaxInstances = 16;

    static const char* default_emulators_root() { return ""; }

    EmulatorManager(std::string state_dir, std::string)
        : dir_(std::move(state_dir)), root_(util::data_sub("emulators")) {}

    std::string root() const { return root_; }
    std::string core_root() const { return root_ + "\\mumu-core"; }
    std::string adb_path() const { return root_ + "\\sdk\\platform-tools\\adb.exe"; }

    static const EmulatorGamePreset* find_game_preset(const std::string& key) {
        static const EmulatorGamePreset presets[] = {
            { "arknights", "明日方舟", "com.hypergryph.arknights", 1080, 1920 },
            { "endfield", "终末地", "com.hypergryph.endfield", 1920, 1080 },
        };
        for (const auto& p : presets) if (key == p.key) return &p;
        return nullptr;
    }

    EmulatorRuntimeStatus runtime_status() const {
        EmulatorRuntimeStatus rt;
        rt.root = root_;
        rt.adb_ready = util::file_exists(adb_path());
        std::string config = core_root() + "\\vms\\MaaHub-MuMu-0\\MaaHub-MuMu-0.nemu";
        rt.core_ready = util::file_exists(config) && util::file_exists(core_root() + "\\system.vdi");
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

    bool find_by_key(const std::string& key, EmulatorInstance& out) const {
        std::lock_guard<std::mutex> lk(mtx_);
        for (const auto& x : instances_) if (x.id == key) { out = x; return true; }
        for (const auto& x : instances_) if (x.name == key) { out = x; return true; }
        for (const auto& x : instances_) {
            if (x.adb_serial() == key || std::to_string(x.index) == key) { out = x; return true; }
        }
        return false;
    }

    // 启动内核实例；seconds 是等待 Android 完全就绪的上限。
    bool start(const std::string& id, std::string& err) {
        EmulatorInstance inst;
        if (!get(id, inst)) { err = "模拟器实例不存在: " + id; return false; }
        MumuCore core;
        if (!core.select(inst.index)) { err = "MuMu 内核实例缺失: " + inst.name; return false; }
        err.clear();
        const bool ok = core.start(120, err, true);
        refresh_status();
        return ok;
    }

    bool stop(const std::string& id, std::string& err) {
        EmulatorInstance inst;
        if (!get(id, inst)) { err = "模拟器实例不存在: " + id; return false; }
        err.clear();
        const bool ok = MumuCore::managed(inst.adb_serial(), true, err);
        refresh_status();
        return ok;
    }

    bool restart(const std::string& id, std::string& err) {
        std::string ignored;
        stop(id, ignored);
        return start(id, err);
    }

    bool wait_boot(const std::string& id, int timeout_sec, std::string& err) {
        EmulatorInstance inst;
        if (!get(id, inst)) { err = "模拟器实例不存在: " + id; return false; }
        err.clear();
        return MumuCore::start_address(inst.adb_serial(), err, false,
                                       std::clamp(timeout_sec, 10, 300));
    }

    bool install_apk(const std::string& id, const std::string& apk_path, std::string& err) {
        err.clear();
        EmulatorInstance inst;
        if (!get(id, inst)) { err = "模拟器实例不存在: " + id; return false; }
        if (!util::file_exists(apk_path)) { err = "安装包不存在: " + apk_path; return false; }
        std::string out;
        const std::wstring cmd = L"\"" + util::utf8_to_wide(adb_path()) + L"\" -s "
            + util::utf8_to_wide(inst.adb_serial()) + L" install -r \""
            + util::utf8_to_wide(apk_path) + L"\"";
        if (!util::run_capture(cmd, out, 180000) || out.find("Success") == std::string::npos) {
            err = util::trim_ascii(out);
            return false;
        }
        return true;
    }

    // 删除实例：先停内核，再删虚拟机目录。调用方负责解除执行器绑定。
    bool remove(const std::string& id) {
        EmulatorInstance inst;
        if (!get(id, inst)) return false;
        std::string ignored;
        stop(id, ignored);
        MumuCore core;
        if (core.select(inst.index)) {
            const std::string name = core.name;
            std::string dummy;
            core.state(dummy, dummy);   // 确保已停机
        }
        const std::string vm_dir = core_root() + "\\vms\\MaaHub-MuMu-" + std::to_string(inst.index);
        if (util::dir_exists(vm_dir)) {
            std::error_code ec;
            std::filesystem::remove_all(std::filesystem::u8path(vm_dir), ec);
            if (ec) return false;
        }
        std::lock_guard<std::mutex> lk(mtx_);
        instances_.erase(std::remove_if(instances_.begin(), instances_.end(),
                                        [&](const EmulatorInstance& x) { return x.id == id; }),
                         instances_.end());
        save_locked();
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

        std::map<int, bool> running;
        for (const auto& item : snap) {
            MumuCore core;
            if (!core.select(item.index)) { running[item.index] = false; continue; }
            std::string status;
            std::string why;
            running[item.index] = core.state(status, why) && status == "running";
        }

        std::lock_guard<std::mutex> lk(mtx_);
        for (auto& x : instances_) {
            const bool vm_up = running[x.index];
            const auto it = adb_states.find(x.adb_serial());
            x.adb_online = vm_up && it != adb_states.end() && it->second == "device";
            x.state = x.adb_online ? "running" : (vm_up ? "starting" : "stopped");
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

    void save() {
        std::lock_guard<std::mutex> lk(mtx_);
        save_locked();
    }

private:
    std::string dir_;
    std::string root_;
    mutable std::mutex mtx_;
    std::vector<EmulatorInstance> instances_;
};

}  // namespace hub
