// StarRailCopilot（崩坏：星穹铁道，Alas 框架）适配器。
// AutoHub 负责配置/进程/日志/模拟器连接；具体任务识别与操作由核心目录中的
// StarRailCopilot Python 运行时执行，通过内置桥接脚本以 JSON 行事件回传结果。
#pragma once
#include <atomic>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

#include "adapter.hpp"
#include "../util.hpp"

namespace hub {

class StarRailAdapter : public IAdapter {
public:
    StarRailAdapter() { kind_ = "src"; catalog_ = build_catalog(); groups_ = build_groups(); }

    bool discover(const mj::Value& cfg) override {
        cfg_ = cfg;
        std::lock_guard<std::mutex> lk(st_mtx_);
        st_ = AppStatus{};
        st_.kind = "src";
        st_.name = "StarRailCopilot";
        st_.install_dir = cfg.get_str("install_dir", "");
        st_.core_dll = "src.py";
        st_.conn = "disconnected";
        st_.run = "idle";
        st_.task_count = (int64_t)catalog_.size();
        src_dir_ = util::trim_ascii(st_.install_dir);
        while (!src_dir_.empty() && (src_dir_.back() == '\\' || src_dir_.back() == '/')) src_dir_.pop_back();
        refresh_catalog();
        python_exe_ = find_python(src_dir_);
        bridge_ok_ = !src_dir_.empty() && util::file_exists(src_dir_ + "\\src.py") &&
                     util::file_exists(src_dir_ + "\\module\\alas.py") && !python_exe_.empty();
        st_.available = bridge_ok_;
        if (!bridge_ok_) {
            st_.error = "未找到有效的 StarRailCopilot 目录（需要 src.py、module/alas.py 与 toolkit/python.exe）";
        } else {
            std::string ver = cfg.get_str("core_version", "");
            if (ver.empty()) ver = version_from_path(src_dir_);
            st_.version = ver;
        }
        return bridge_ok_;
    }

    bool load() override {
        if (cfg_.is_object() && !cfg_.get_str("install_dir", "").empty()) discover(cfg_);
        if (!bridge_ok_) return false;
        loaded_ = true;
        std::string path = util::absolute_path("src_bridge.py");
        if (!util::write_file(path, kBridgeScript)) {
            std::lock_guard<std::mutex> lk(st_mtx_);
            st_.last_error = "无法写入 StarRailCopilot 桥接脚本";
            st_.error = st_.last_error;
            loaded_ = false;
            return false;
        }
        bridge_path_ = path;
        config_name_ = make_config_name(cfg_.get_str("exec_id", "src"));
        std::lock_guard<std::mutex> lk(st_mtx_);
        st_.available = true;
        st_.task_count = (int64_t)catalog_.size();
        return true;
    }

    void unload() override {
        stop();
        if (reader_.joinable()) reader_.join();
        loaded_ = false;
        std::lock_guard<std::mutex> lk(st_mtx_);
        st_.conn = "disconnected";
        st_.run = "idle";
    }

    bool connect() override {
        if (!loaded_ && !load()) return false;
        if (!bridge_ok_) { set_conn_failed("未找到有效的 StarRailCopilot 核心目录"); return false; }
        adb_path_ = cfg_.get_path_str("adb.adb_path", "");
        address_ = cfg_.get_path_str("adb.address", "");
        if (adb_path_.empty() || address_.empty()) {
            set_conn_failed("未配置 ADB：请先绑定托管模拟器或填写 ADB 路径与连接地址");
            return false;
        }
        if (!util::file_exists(adb_path_)) {
            set_conn_failed("ADB 不存在: " + adb_path_);
            return false;
        }
        package_ = cfg_.get_str("package_name", "");
        server_ = cfg_.get_str("src_server", "");
        if (server_.empty()) server_ = server_from_package(package_);
        if (package_.empty()) package_ = package_from_server(server_);
        if (package_.empty()) package_ = "com.miHoYo.hkrpg";
        if (server_.empty()) server_ = "CN-Official";

        std::string out;
        const std::wstring adb_cmd = L"\"" + util::utf8_to_wide(adb_path_) + L"\" -s \"" +
                                     util::utf8_to_wide(address_) + L"\" get-state";
        if (!util::run_capture(adb_cmd, out, 8000) || util::trim_ascii(out) != "device") {
            std::string why = util::trim_ascii(out);
            set_conn_failed("模拟器 ADB 不可用" + (why.empty() ? std::string() : (": " + why)));
            return false;
        }
        std::string pkgs;
        const std::wstring pkg_cmd = L"\"" + util::utf8_to_wide(adb_path_) + L"\" -s \"" +
                                     util::utf8_to_wide(address_) + L"\" shell pm list packages";
        if (util::run_capture(pkg_cmd, pkgs, 10000)) {
            const std::string needle = "package:" + package_;
            bool installed = false;
            std::istringstream lines(pkgs);
            std::string row;
            while (std::getline(lines, row)) {
                if (util::trim_ascii(row) == needle) { installed = true; break; }
            }
            if (!installed) {
                set_conn_failed("模拟器内未安装游戏包 " + package_ + "（" + server_ + "）");
                return false;
            }
        }
        std::string cfg_err;
        if (!write_config("", mj::Value::object(), cfg_err)) {
            set_conn_failed(cfg_err);
            return false;
        }
        {
            std::lock_guard<std::mutex> lk(st_mtx_);
            st_.conn = "connected";
            st_.ctrl_mode = "adb";
            st_.ctrl_hwnd = 0;
            st_.last_error.clear();
            st_.game_running = true;
        }
        return true;
    }

    void disconnect() override {
        stop();
        std::lock_guard<std::mutex> lk(st_mtx_);
        st_.conn = "disconnected";
    }

    bool is_connected() override {
        std::lock_guard<std::mutex> lk(st_mtx_);
        return st_.conn == "connected";
    }

    bool run_task(const std::string& task, const mj::Value& params, int64_t& out_task_id) override {
        out_task_id = 0;
        std::lock_guard<std::mutex> op_lk(op_mtx_);
        if (running_.load()) return false;
        if (!is_connected()) return false;
        if (!known_task(task)) { fail("StarRailCopilot 不支持任务: " + task); return false; }
        std::string err;
        if (!write_config(task, params, err)) { fail(err); return false; }
        if (reader_.joinable()) reader_.join();
        util::ProcHandle proc;
        const std::wstring env = util::make_env_block(
            util::utf8_to_wide(parent_dir(adb_path_)), util::utf8_to_wide(util::runtime_temp_dir()),
            util::utf8_to_wide(adb_path_));
        std::wstring cmd = L"\"" + util::utf8_to_wide(python_exe_) + L"\" -I -u -X utf8 \"" +
                           util::utf8_to_wide(bridge_path_) + L"\" --src-dir \"" +
                           util::utf8_to_wide(src_dir_) + L"\" --config \"" +
                           util::utf8_to_wide(config_name_) + L"\" --task \"" +
                           util::utf8_to_wide(task) + L"\" --adb \"" +
                           util::utf8_to_wide(adb_path_) + L"\" --package \"" +
                           util::utf8_to_wide(package_) + L"\" --server \"" +
                           util::utf8_to_wide(server_) + L"\"";
        if (!util::spawn_process(cmd, util::utf8_to_wide(src_dir_), env, proc, false)) {
            fail("无法启动 StarRailCopilot Python 进程");
            return false;
        }
        if (proc.stdin_write) { CloseHandle(proc.stdin_write); proc.stdin_write = nullptr; }
        const int64_t tid = ++task_seq_;
        {
            std::lock_guard<std::mutex> lk(st_mtx_);
            st_.run = "running";
            st_.last_error.clear();
        }
        {
            std::lock_guard<std::mutex> lk(proc_mtx_);
            process_ = proc.process;
            stdout_read_ = proc.stdout_read;
        }
        running_.store(true);
        stop_requested_.store(false);
        current_task_ = task;
        current_task_id_ = tid;
        out_task_id = tid;
        emit_event("task", "SrcTaskStart", "开始执行 StarRailCopilot 任务: " + display_label(task),
                   "StarRailCopilot 开始执行任务: " + display_label(task), tid, task);
        reader_ = std::thread([this, task, tid] { read_loop(task, tid); });
        return true;
    }

    bool stop() override {
        stop_requested_.store(true);
        {
            std::lock_guard<std::mutex> lk(proc_mtx_);
            if (process_) {
                const DWORD pid = GetProcessId(process_);
                if (pid) {
                    std::string ignored;
                    util::run_capture(L"taskkill /PID " + std::to_wstring(pid) + L" /T /F",
                                      ignored, 5000);
                }
                TerminateProcess(process_, 1);
            }
        }
        if (reader_.joinable() && reader_.get_id() != std::this_thread::get_id()) reader_.join();
        if (running_.load()) {
            running_.store(false);
            std::lock_guard<std::mutex> lk(st_mtx_);
            st_.run = "idle";
        }
        return true;
    }

    bool is_running() override { return running_.load(); }

    AppStatus status() const override {
        std::lock_guard<std::mutex> lk(st_mtx_);
        return st_;
    }

    std::vector<mj::Value> task_catalog() const override { return catalog_; }
    mj::Value task_groups() const override { return groups_; }
    mj::Value task_presets() const override { return mj::Value::array(); }

    std::vector<AdapterEvent> drain_events() override {
        std::lock_guard<std::mutex> lk(ev_mtx_);
        std::vector<AdapterEvent> out;
        out.swap(events_);
        return out;
    }

private:
    static std::string parent_dir(const std::string& path) {
        size_t p = path.find_last_of("\\/");
        return p == std::string::npos ? path : path.substr(0, p);
    }
    static std::string find_python(const std::string& dir) {
        if (dir.empty()) return "";
        if (util::file_exists(dir + "\\toolkit\\python.exe")) return dir + "\\toolkit\\python.exe";
        if (util::file_exists(dir + "\\python.exe")) return dir + "\\python.exe";
        return "";
    }
    static std::string version_from_path(const std::string& path) {
        std::string base = path;
        size_t s = base.find_last_of("\\/");
        if (s != std::string::npos) base = base.substr(s + 1);
        for (size_t i = 0; i < base.size(); ++i) {
            if (base[i] < '0' || base[i] > '9') continue;
            if (i > 0 && ((base[i-1] >= '0' && base[i-1] <= '9') || base[i-1] == '.')) continue;
            size_t j = i, dots = 0, digits = 0;
            while (j < base.size()) {
                if (base[j] >= '0' && base[j] <= '9') { ++digits; ++j; }
                else if (base[j] == '.' && dots < 2 && j + 1 < base.size() &&
                         base[j+1] >= '0' && base[j+1] <= '9') { ++dots; ++j; }
                else break;
            }
            if (dots == 2 && digits >= 3 && (j >= base.size() || base[j] != '.')) return base.substr(i, j - i);
        }
        return "";
    }
    static std::string make_config_name(const std::string& exec_id) {
        std::string out = "autohub_";
        for (unsigned char c : exec_id) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
                out += (char)std::tolower(c);
            else if (!out.empty() && out.back() != '_') out += '_';
        }
        if (out.size() > 48) out.resize(48);
        return out;
    }
    static std::string server_from_package(const std::string& pkg) {
        if (pkg == "com.miHoYo.hkrpg") return "CN-Official";
        if (pkg == "com.miHoYo.hkrpg.bilibili") return "CN-Bilibili";
        if (pkg == "com.HoYoverse.hkrpgvn") return "VN-Official";
        if (pkg == "com.HoYoverse.hkrpgoversea") return "OVERSEA-Asia";
        return "";
    }
    static std::string package_from_server(const std::string& server) {
        if (server == "CN-Official") return "com.miHoYo.hkrpg";
        if (server == "CN-Bilibili") return "com.miHoYo.hkrpg.bilibili";
        if (server == "VN-Official") return "com.HoYoverse.hkrpgvn";
        if (server == "OVERSEA-America" || server == "OVERSEA-Asia" ||
            server == "OVERSEA-Europe" || server == "OVERSEA-TWHKMO") return "com.HoYoverse.hkrpgoversea";
        return "";
    }
    static std::string task_label(const std::string& name) {
        if (name == "Dungeon") return "每日副本";
        if (name == "Ornament") return "饰品提取";
        if (name == "DailyQuest") return "每日任务";
        if (name == "BattlePass") return "无名勋礼";
        if (name == "Assignment") return "委托";
        if (name == "DataUpdate") return "仪表盘更新";
        if (name == "Freebies") return "白嫖奖励";
        if (name == "Weekly") return "历战余响";
        if (name == "Rogue") return "模拟宇宙";
        if (name == "Daemon") return "剧情连点器";
        if (name == "PlannerScan") return "角色养成规划";
        if (name == "Start") return "启动游戏";
        if (name == "Stop") return "关闭游戏";
        if (name == "Restart") return "重启游戏";
        return name;
    }
    std::string display_label(const std::string& name) const { return task_label(name); }
    bool known_task(const std::string& name) const {
        for (const auto& t : catalog_) if (t.get_str("name", "") == name) return true;
        return false;
    }
    void fail(const std::string& why) {
        std::lock_guard<std::mutex> lk(st_mtx_);
        st_.last_error = why;
    }
    void set_conn_failed(const std::string& why) {
        std::lock_guard<std::mutex> lk(st_mtx_);
        st_.conn = "failed";
        st_.last_error = why;
    }
    void emit_event(const char* category, const char* what, const std::string& raw,
                    const std::string& details_text, int64_t task_id = 0,
                    const std::string& task = "") {
        AdapterEvent ev;
        ev.app = "src";
        ev.source = "src";
        ev.category = category;
        ev.what = what;
        ev.task = task;
        ev.task_id = task_id;
        ev.raw = raw;
        mj::Value d = mj::Value::object();
        d.set("text", details_text.empty() ? raw : details_text);
        ev.details = std::move(d);
        emit(std::move(ev));
    }
    static std::string clean_line(const std::string& in) {
        std::string out;
        out.reserve(in.size());
        for (size_t i = 0; i < in.size(); ++i) {
            unsigned char c = (unsigned char)in[i];
            if (c == 0x1b) {
                if (i + 1 < in.size() && in[i + 1] == '[') {
                    i += 2;
                    while (i < in.size() && !((in[i] >= 'A' && in[i] <= 'Z') || (in[i] >= 'a' && in[i] <= 'z')))
                        ++i;
                    continue;
                }
                continue;
            }
            if (c == '\r') continue;
            out += (char)c;
        }
        while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
        return out;
    }
    static std::string trim_copy(const std::string& in) {
        size_t a = 0, b = in.size();
        while (a < b && (in[a] == ' ' || in[a] == '\t' || in[a] == '\r' || in[a] == '\n')) ++a;
        while (b > a && (in[b - 1] == ' ' || in[b - 1] == '\t' || in[b - 1] == '\r' || in[b - 1] == '\n')) --b;
        return in.substr(a, b - a);
    }
    // StarRailCopilot 日志行：'2026-... 00:09:29.599 | INFO | 消息'。
    // 兼容日志文件（时间 | LEVEL | 消息）和进程 stdout（LEVEL 时间 │ 消息）两种格式。
    static bool split_src_log(const std::string& line, std::string& level, std::string& message) {
        const std::string bar = " \xE2\x94\x82 ";
        size_t bar_pos = line.find(bar);
        if (bar_pos != std::string::npos) {
            std::string left = trim_copy(line.substr(0, bar_pos));
            size_t eol = left.find_first_of(" \t\r\n");
            level = trim_copy(eol == std::string::npos ? left : left.substr(0, eol));
            for (char& c : level) c = (char)std::toupper((unsigned char)c);
            message = trim_copy(line.substr(bar_pos + bar.size()));
            return !level.empty() && !message.empty();
        }
        const std::string sep = " | ";
        size_t p1 = line.find(sep);
        if (p1 == std::string::npos) return false;
        size_t p2 = line.find(sep, p1 + sep.size());
        if (p2 == std::string::npos) return false;
        level = trim_copy(line.substr(p1 + sep.size(), p2 - p1 - sep.size()));
        for (char& c : level) c = (char)std::toupper((unsigned char)c);
        message = trim_copy(line.substr(p2 + sep.size()));
        return !level.empty() && !message.empty();
    }
    static bool set_db_path(mj::Value& doc, const std::string& path, const mj::Value& val) {
        if (!doc.is_object()) return false;
        mj::Value* cur = &doc;
        size_t pos = 0;
        while (true) {
            size_t dot = path.find('.', pos);
            std::string key = path.substr(pos, dot == std::string::npos ? std::string::npos : dot - pos);
            if (key.empty()) return false;
            if (dot == std::string::npos) {
                cur->set(key, val);
                return true;
            }
            auto& mem = cur->members();
            auto it = mem.find(key);
            if (it == mem.end() || !it->second.is_object()) {
                cur->set(key, mj::Value::object());
                it = cur->members().find(key);
            }
            if (it == cur->members().end() || !it->second.is_object()) return false;
            cur = &it->second;
            pos = dot + 1;
        }
    }
    bool write_config(const std::string& task, const mj::Value& params, std::string& err) {
        if (src_dir_.empty()) { err = "StarRailCopilot 目录为空"; return false; }
        const std::string cfg_dir = src_dir_ + "\\config";
        const std::string tpl = cfg_dir + "\\template.json";
        const std::string path = cfg_dir + "\\" + config_name_ + ".json";
        std::string content;
        if (!util::read_file(path, content)) {
            if (!util::read_file(tpl, content)) {
                err = "StarRailCopilot 缺少 config/template.json";
                return false;
            }
        }
        mj::Value doc;
        if (!mj::try_parse(content, doc) || !doc.is_object()) {
            err = "StarRailCopilot 配置文件无法解析";
            return false;
        }
        auto setv = [&](const char* p, mj::Value v) { set_db_path(doc, p, std::move(v)); };
        setv("Alas.Emulator.Serial", mj::Value(address_));
        setv("Alas.Emulator.GameClient", mj::Value("android"));
        setv("Alas.Emulator.PackageName", mj::Value(server_));
        // 保留核心已识别并写回的游戏语言（cn/en），仅在未识别时使用 auto；
        // 否则任务从非主界面开始时核心会以 lang=auto 初始化 OCR 并报 ScriptError。
        std::string keep_lang = doc.get_path_str("Alas.Emulator.GameLanguage", "");
        const bool keep_lang_ok = (keep_lang == "cn" || keep_lang == "en");
        setv("Alas.Emulator.GameLanguage", mj::Value(keep_lang_ok ? keep_lang : std::string("auto")));
        setv("Alas.Emulator.ScreenshotMethod", mj::Value("scrcpy"));
        setv("Alas.Emulator.ControlMethod", mj::Value("MaaTouch"));
        setv("Alas.Emulator.CloudPriorQueue", mj::Value(false));
        setv("Alas.Emulator.AdbRestart", mj::Value(false));
        setv("Alas.EmulatorInfo.Emulator", mj::Value("MuMuPlayer12"));
        setv("Alas.Error.Restart", mj::Value("game"));
        setv("Alas.Optimization.WhenTaskQueueEmpty", mj::Value("goto_main"));
        if (!task.empty()) {
            auto apply_one = [&](const std::string& key, const mj::Value& v) {
                std::string p = field_path(task, key);
                if (!p.empty()) set_db_path(doc, p, v);
            };
            const mj::Value* overrides = nullptr;
            if (params.is_object()) {
                for (const auto& kv : params.members()) {
                    if (kv.first == "overrides" && kv.second.is_object()) {
                        overrides = &kv.second;
                    } else {
                        apply_one(kv.first, kv.second);
                    }
                }
            }
            // overrides 必须最后应用：面板默认值（catalog fill_defaults 补齐的
            // support_use 等）会走普通字段分支，先应用会被默认值覆盖。
            if (overrides) {
                for (const auto& ov : overrides->members())
                    if (ov.first.find('.') != std::string::npos) set_db_path(doc, ov.first, ov.second);
            }
        }
        if (!util::write_file(path, mj::Value::dump_pretty(doc))) {
            err = "无法写入 StarRailCopilot 配置: " + path;
            return false;
        }
        return true;
    }
    void read_loop(const std::string& task, int64_t tid) {
        HANDLE out_read = nullptr, process = nullptr;
        {
            std::lock_guard<std::mutex> lk(proc_mtx_);
            out_read = stdout_read_;
            process = process_;
        }
        std::string buf, line;
        bool done_seen = false, done_ok = false;
        std::string done_err, last_error, last_warning;
        char chunk[4096];
        const std::string prefix = "@@AUTOHUB@@";
        auto handle_line = [&](const std::string& raw_line) {
            if (raw_line.empty()) return;
            if (raw_line.rfind(prefix, 0) == 0) {
                mj::Value ev;
                if (mj::try_parse(raw_line.substr(prefix.size()), ev)) {
                    if (ev.get_str("event", "") == "done") {
                        done_seen = true;
                        done_ok = ev.get_bool("ok", false);
                        done_err = ev.get_str("error", "");
                    }
                }
                return;
            }
            std::string clean = clean_line(raw_line);
            if (clean.empty()) return;
            std::string level, message;
            const bool structured = split_src_log(clean, level, message);
            const std::string text = structured ? message : trim_copy(clean);
            std::string low = clean;
            for (char& c : low) c = (char)std::tolower((unsigned char)c);
            const bool is_error = structured
                ? (level == "ERROR" || level == "CRITICAL" || level == "FATAL")
                : (low.find("error") != std::string::npos || low.find("traceback") != std::string::npos
                   || low.find("critical") != std::string::npos);
            const bool is_warning = !is_error && (structured ? level == "WARNING"
                : low.find("warning") != std::string::npos);
            const bool ignored = text.rfind("Unable to use NemuIpc", 0) == 0 ||
                                 text.rfind("No emulator instance with", 0) == 0 ||
                                 text.rfind("Failed to check check_mumu_app_keep_alive", 0) == 0;
            if (is_error) {
                if (!ignored) last_error = text;
            } else if (is_warning) {
                if (!ignored) last_warning = text;
            }
            const char* cat = is_error ? "error" : (is_warning ? "warning" : "info");
            // 详情只写日志文件（trace.log 的 [src-log] 行），事件流只保留错误/警告；成功/失败由 SrcTaskDone/SrcTaskError 表示。
            util::trace("[src-log] " + task + " " + clean);
            if (is_error || is_warning) emit_event(cat, "SrcLog", clean, clean, tid, task);
        };
        while (out_read) {
            DWORD n = 0;
            BOOL ok = ReadFile(out_read, chunk, sizeof(chunk), &n, nullptr);
            if (!ok || n == 0) break;
            buf.append(chunk, n);
            size_t pos;
            while ((pos = buf.find('\n')) != std::string::npos) {
                line = buf.substr(0, pos);
                buf.erase(0, pos + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                handle_line(line);
            }
        }
        if (!buf.empty()) handle_line(buf);
        DWORD code = 1;
        if (process) {
            WaitForSingleObject(process, 30000);
            GetExitCodeProcess(process, &code);
        }
        if (out_read) CloseHandle(out_read);
        if (process) CloseHandle(process);
        {
            std::lock_guard<std::mutex> lk(proc_mtx_);
            if (process_ == process) process_ = nullptr;
            if (stdout_read_ == out_read) stdout_read_ = nullptr;
        }
        const bool ok = done_seen ? (done_ok && code == 0) : (code == 0 && !stop_requested_.load());
        std::string why = done_err;
        if (!ok) {
            if (why.empty()) {
                if (stop_requested_.load()) why = "已停止";
                else if (!done_seen) why = "StarRailCopilot 进程异常退出（exit=" + std::to_string((unsigned)code) + "）";
                else why = "StarRailCopilot 任务失败（exit=" + std::to_string((unsigned)code) + "）";
            }
            const std::string detail = last_error.empty() ? last_warning : last_error;
            if (!detail.empty() && why.find(detail) == std::string::npos) {
                if (why == "task returned False" || why == "exit 1" ||
                    why.rfind("StarRailCopilot 任务失败", 0) == 0)
                    why += "：" + detail;
            }
        }
        {
            std::lock_guard<std::mutex> lk(st_mtx_);
            st_.run = ok ? "idle" : "failed";
            st_.last_error = ok ? std::string() : why;
        }
        if (ok) emit_event("task", "SrcTaskDone", "任务完成: " + display_label(task),
                           "StarRailCopilot 任务完成: " + display_label(task), tid, task);
        else emit_event("error", "SrcTaskError", "任务失败: " + display_label(task) + " (" + why + ")",
                        "StarRailCopilot 任务失败: " + why, tid, task);
        running_.store(false);
    }

    struct SrcField {
        const char* key;
        const char* group;
        const char* field;
        const char* path;
        const char* label;
        bool hidden = false;
    };

    static const std::vector<SrcField>& task_fields(const std::string& task) {
        static const std::map<std::string, std::vector<SrcField>> table = {
            { "Dungeon", {
                { "scheduler_enable", "Scheduler", "Enable", "Dungeon.Scheduler.Enable", "启用该功能" },
                { "dungeon", "Dungeon", "Name", "Dungeon.Dungeon.Name", "副本名称" },
                { "double_calyx", "Dungeon", "NameAtDoubleCalyx", "Dungeon.Dungeon.NameAtDoubleCalyx", "有双倍花活动时，选择副本" },
                { "double_relic", "Dungeon", "NameAtDoubleRelic", "Dungeon.Dungeon.NameAtDoubleRelic", "有遗器活动时，选择副本" },
                { "team", "Dungeon", "Team", "Dungeon.Dungeon.Team", "打本队伍" },
                { "support_use", "DungeonSupport", "Use", "Dungeon.DungeonSupport.Use", "使用支援" },
                { "support_character", "DungeonSupport", "Character", "Dungeon.DungeonSupport.Character", "支援角色" },
                { "support_replace", "DungeonSupport", "Replace", "Dungeon.DungeonSupport.Replace", "支援角色替换位置" },
                { "extract_reserved", "TrailblazePower", "ExtractReservedTrailblazePower", "Dungeon.TrailblazePower.ExtractReservedTrailblazePower", "取出后备开拓力" },
                { "use_fuel", "TrailblazePower", "UseFuel", "Dungeon.TrailblazePower.UseFuel", "使用燃料" },
                { "fuel_only_planner", "TrailblazePower", "FuelOnlyPlanner", "Dungeon.TrailblazePower.FuelOnlyPlanner", "仅在养成规划时使用燃料" },
                { "fuel_reserve", "TrailblazePower", "FuelReserve", "Dungeon.TrailblazePower.FuelReserve", "保留 X 燃料" },
            } },
            { "Ornament", {
                { "scheduler_enable", "Scheduler", "Enable", "Ornament.Scheduler.Enable", "启用该功能" },
                { "dungeon", "Ornament", "Dungeon", "Ornament.Ornament.Dungeon", "副本名称" },
                { "team", "Ornament", "Team40", "Ornament.Ornament.Team40", "打本队伍" },
                { "use_immersifier", "Ornament", "UseImmersifier", "Ornament.Ornament.UseImmersifier", "使用沉浸器领取遗器" },
                { "double_event", "Ornament", "DoubleEvent", "Ornament.Ornament.DoubleEvent", "参与双倍内圈仪器活动" },
                { "use_stamina", "Ornament", "UseStamina", "Ornament.Ornament.UseStamina", "使用开拓力刷内圈遗器" },
                { "support_use", "DungeonSupport", "Use", "Ornament.DungeonSupport.Use", "使用支援" },
                { "support_character", "DungeonSupport", "Character", "Ornament.DungeonSupport.Character", "支援角色" },
                { "support_replace", "DungeonSupport", "Replace", "Ornament.DungeonSupport.Replace", "支援角色替换位置" },
                { "extract_reserved", "TrailblazePower", "ExtractReservedTrailblazePower", "Ornament.TrailblazePower.ExtractReservedTrailblazePower", "取出后备开拓力" },
                { "use_fuel", "TrailblazePower", "UseFuel", "Ornament.TrailblazePower.UseFuel", "使用燃料" },
                { "fuel_only_planner", "TrailblazePower", "FuelOnlyPlanner", "Ornament.TrailblazePower.FuelOnlyPlanner", "仅在养成规划时使用燃料" },
                { "fuel_reserve", "TrailblazePower", "FuelReserve", "Ornament.TrailblazePower.FuelReserve", "保留 X 燃料" },
            } },
            { "Assignment", {
                { "scheduler_enable", "Scheduler", "Enable", "Assignment.Scheduler.Enable", "启用该功能" },
                { "claim_all", "Assignment", "ClaimAll", "Assignment.Assignment.ClaimAll", "再次派遣先前委托" },
                { "name_1", "Assignment", "Name_1", "Assignment.Assignment.Name_1", "第1个委托选择" },
                { "name_2", "Assignment", "Name_2", "Assignment.Assignment.Name_2", "第2个委托选择" },
                { "name_3", "Assignment", "Name_3", "Assignment.Assignment.Name_3", "第3个委托选择" },
                { "name_4", "Assignment", "Name_4", "Assignment.Assignment.Name_4", "第4个委托选择" },
                { "duration", "Assignment", "Duration", "Assignment.Assignment.Duration", "派遣时长" },
                { "event", "Assignment", "Event", "Assignment.Assignment.Event", "有活动时参加活动委托" },
            } },
            { "Freebies", {
                { "scheduler_enable", "Scheduler", "Enable", "Freebies.Scheduler.Enable", "启用该功能" },
                { "support_reward", "Freebies", "SupportReward", "Freebies.Freebies.SupportReward", "领取支援奖励" },
                { "mail_reward", "Freebies", "MailReward", "Freebies.Freebies.MailReward", "领取邮件奖励" },
                { "redemption_code", "Freebies", "RedemptionCode", "Freebies.Freebies.RedemptionCode", "领取前瞻兑换码" },
            } },
            { "Weekly", {
                { "scheduler_enable", "Scheduler", "Enable", "Weekly.Scheduler.Enable", "启用该功能" },
                { "weekly", "Weekly", "Name", "Weekly.Weekly.Name", "副本名称" },
                { "team", "Weekly", "Team", "Weekly.Weekly.Team", "打本队伍" },
                { "support_use", "DungeonSupport", "Use", "Weekly.DungeonSupport.Use", "使用支援" },
                { "support_character", "DungeonSupport", "Character", "Weekly.DungeonSupport.Character", "支援角色" },
                { "support_replace", "DungeonSupport", "Replace", "Weekly.DungeonSupport.Replace", "支援角色替换位置" },
            } },
            { "Rogue", {
                { "scheduler_enable", "Scheduler", "Enable", "Rogue.Scheduler.Enable", "启用该功能" },
                { "world", "RogueWorld", "World", "Rogue.RogueWorld.World", "模拟宇宙关卡" },
                { "path", "RogueWorld", "Path", "Rogue.RogueWorld.Path", "命途" },
                { "bonus", "RogueWorld", "Bonus", "Rogue.RogueWorld.Bonus", "开拓祝福三选一" },
                { "domain_strategy", "RogueWorld", "DomainStrategy", "Rogue.RogueWorld.DomainStrategy", "区域策略" },
                { "use_immersifier", "RogueWorld", "UseImmersifier", "Rogue.RogueWorld.UseImmersifier", "使用沉浸器领取遗器" },
                { "double_event", "RogueWorld", "DoubleEvent", "Rogue.RogueWorld.DoubleEvent", "参与双倍内圈遗器活动" },
                { "weekly_farming", "RogueWorld", "WeeklyFarming", "Rogue.RogueWorld.WeeklyFarming", "每周刷100精英怪" },
                { "use_stamina", "RogueWorld", "UseStamina", "Rogue.RogueWorld.UseStamina", "使用开拓力刷内圈遗器" },
                { "preset_blessing_filter", "RogueBlessing", "PresetBlessingFilter", "Rogue.RogueBlessing.PresetBlessingFilter", "祝福过滤器" },
                { "custom_blessing_filter", "RogueBlessing", "CustomBlessingFilter", "Rogue.RogueBlessing.CustomBlessingFilter", "自定义祝福过滤器" },
                { "preset_curio_filter", "RogueBlessing", "PresetCurioFilter", "Rogue.RogueBlessing.PresetCurioFilter", "奇物过滤器" },
                { "custom_curio_filter", "RogueBlessing", "CustomCurioFilter", "Rogue.RogueBlessing.CustomCurioFilter", "自定义奇物过滤器" },
                { "preset_resonance_filter", "RogueBlessing", "PresetResonanceFilter", "Rogue.RogueBlessing.PresetResonanceFilter", "回响构音过滤器" },
                { "custom_resonance_filter", "RogueBlessing", "CustomResonanceFilter", "Rogue.RogueBlessing.CustomResonanceFilter", "自定义回响构音过滤器" },
                { "selection_strategy", "RogueBlessing", "SelectionStrategy", "Rogue.RogueBlessing.SelectionStrategy", "对于未解锁的图鉴" },
                { "debug_mode", "RogueDebug", "DebugMode", "Rogue.RogueDebug.DebugMode", "调试模式" },
                { "team", "RogueWorld", "Team", "Rogue.RogueWorld.Team", "模拟宇宙队伍", true },
            } },
            { "Daemon", {
                { "enable", "Daemon", "Enable", "Daemon.Daemon.Enable", "启用剧情连点器" },
                { "aim_clicker", "Daemon", "AimClicker", "Daemon.Daemon.AimClicker", "点击被瞄准破坏物和敌人" },
            } },
            { "DailyQuest", {
                { "scheduler_enable", "Scheduler", "Enable", "DailyQuest.Scheduler.Enable", "启用该功能" },
            } },
            { "BattlePass", {
                { "scheduler_enable", "Scheduler", "Enable", "BattlePass.Scheduler.Enable", "启用该功能" },
            } },
            { "DataUpdate", {
                { "scheduler_enable", "Scheduler", "Enable", "DataUpdate.Scheduler.Enable", "启用该功能" },
            } },
            { "Restart", {
                { "scheduler_enable", "Scheduler", "Enable", "Restart.Scheduler.Enable", "启用该功能" },
            } },
            { "PlannerScan", {
                { "result_add", "PlannerScan", "ResultAdd", "PlannerScan.PlannerScan.ResultAdd", "累加多次扫描结果" },
            } },
        };
        static const std::vector<SrcField> empty;
        auto it = table.find(task);
        return it == table.end() ? empty : it->second;
    }

    static std::string field_path(const std::string& task, const std::string& key) {
        for (const auto& f : task_fields(task)) {
            if (key == f.key) return f.path;
        }
        return "";
    }

    static const mj::Value& zh_field(const mj::Value& zh, const char* group, const char* field) {
        static const mj::Value empty = mj::Value::object();
        const mj::Value* g = zh.find(group);
        if (!g || !g->is_object()) return empty;
        const mj::Value* f = g->find(field);
        return (f && f->is_object()) ? *f : empty;
    }

    void refresh_catalog() {
        if (src_dir_.empty()) return;
        std::string args_txt, zh_txt, tpl_txt;
        if (!util::read_file(src_dir_ + "\\module\\config\\argument\\args.json", args_txt)) return;
        mj::Value args;
        if (!mj::try_parse(args_txt, args) || !args.is_object()) return;
        mj::Value zh, tpl;
        bool have_zh = util::read_file(src_dir_ + "\\module\\config\\i18n\\zh-CN.json", zh_txt) &&
                       mj::try_parse(zh_txt, zh) && zh.is_object();
        bool have_tpl = util::read_file(src_dir_ + "\\config\\template.json", tpl_txt) &&
                        mj::try_parse(tpl_txt, tpl) && tpl.is_object();
        std::vector<mj::Value> cat = build_catalog();
        for (auto& t : cat) {
            const std::string task = t.get_str("name", "");
            t.set("label", mj::Value(task_label(task)));
            t.set("description", mj::Value(task_label(task)));
            mj::Value params = mj::Value::array();
            for (const auto& f : task_fields(task)) {
                if (f.hidden) continue;
                const mj::Value* g = args.find(task);
                const mj::Value* gg = (g && g->is_object()) ? g->find(f.group) : nullptr;
                const mj::Value* spec = (gg && gg->is_object()) ? gg->find(f.field) : nullptr;
                if (!spec || !spec->is_object()) continue;
                mj::Value p = mj::Value::object();
                p.set("name", mj::Value(f.key));
                p.set("required", false);
                p.set("group", mj::Value(f.group));
                std::string label = f.label, help, glabel = f.group, ghelp;
                if (have_zh) {
                    const mj::Value* zg = zh.find(f.group);
                    if (zg && zg->is_object()) {
                        if (const mj::Value* gi = zg->find("_info"); gi && gi->is_object()) {
                            glabel = gi->get_str("name", glabel);
                            ghelp = gi->get_str("help", "");
                        }
                    }
                    const mj::Value& zf = zh_field(zh, f.group, f.field);
                    label = zf.get_str("name", label);
                    help = zf.get_str("help", "");
                }
                p.set("description", mj::Value(label));
                if (!help.empty()) p.set("help", mj::Value(help));
                p.set("group_label", mj::Value(glabel));
                if (!ghelp.empty()) p.set("group_help", mj::Value(ghelp));
                const std::string otype = spec->get_str("type", "");
                const mj::Value* op = spec->find("option");
                const bool has_opts = op && op->is_array() && !op->items().empty();
                std::string ptype = "string";
                if (otype == "checkbox" || otype == "state") ptype = "bool";
                else if (otype == "select" || (otype == "input" && has_opts)) ptype = "select";
                else if (otype == "input" || otype == "lock") {
                    const mj::Value* vv = spec->find("value");
                    ptype = (vv && vv->is_number()) ? "number" : "string";
                } else if (otype == "textarea") {
                    ptype = "text";
                }
                p.set("type", mj::Value(ptype));
                bool has_def = false;
                mj::Value defv;
                if (have_tpl) {
                    if (const mj::Value* tv = tpl.find_path(task + "." + f.group + "." + f.field);
                        tv && !tv->is_null()) {
                        defv = *tv;
                        has_def = true;
                    }
                }
                if (!has_def) {
                    if (const mj::Value* av = spec->find("value"); av && !av->is_null()) {
                        defv = *av;
                        has_def = true;
                    }
                }
                if (ptype == "bool" && !has_def) { defv = mj::Value(false); has_def = true; }
                if (has_def) p.set("default", defv);
                if (ptype == "select" && has_opts) {
                    mj::Value opts = mj::Value::array();
                    const mj::Value& zf = have_zh ? zh_field(zh, f.group, f.field) : mj::Value::object();
                    for (auto& o : op->items()) {
                        mj::Value oo = mj::Value::object();
                        oo.set("value", o);
                        std::string okey;
                        if (o.is_bool()) okey = o.as_bool() ? "True" : "False";
                        else if (o.is_number()) okey = std::to_string(o.as_int());
                        else okey = o.as_string();
                        std::string olab = okey;
                        if (const mj::Value* lv = zf.find(okey); lv && lv->is_string()) {
                            olab = lv->as_string();
                        }
                        oo.set("label", mj::Value(olab));
                        opts.push(std::move(oo));
                    }
                    p.set("options", mj::Value(std::move(opts)));
                }
                params.push(std::move(p));
            }
            t.set("params", mj::Value(std::move(params)));
        }
        catalog_ = std::move(cat);
    }

    static mj::Value mk_param(const char* name, const char* type, mj::Value defv, const char* desc) {
        mj::Value p = mj::Value::object();
        p.set("name", mj::Value(name));
        p.set("type", mj::Value(type));
        p.set("required", mj::Value(false));
        p.set("default", std::move(defv));
        p.set("description", mj::Value(desc));
        return p;
    }
    static std::vector<mj::Value> build_catalog() {
        std::vector<mj::Value> v;
        auto add = [&](const char* name, const char* group, int order, const char* desc,
                       std::vector<mj::Value> params) {
            mj::Value t = mj::Value::object();
            t.set("app", mj::Value("src"));
            t.set("name", mj::Value(name));
            t.set("label", mj::Value(desc));
            t.set("kind", mj::Value("task"));
            t.set("description", mj::Value(desc));
            t.set("group", mj::Value(group));
            t.set("group_label", mj::Value(group == std::string("Daily") ? "每日" :
                                           group == std::string("Weekly") ? "每周" :
                                           group == std::string("Tool") ? "工具" : "系统"));
            t.set("group_order", (int64_t)order);
            t.set("params", mj::Value::array());
            for (auto& p : params) t["params"].push(std::move(p));
            v.push_back(std::move(t));
        };
        add("Dungeon", "Daily", 1, "每日副本", {
            mk_param("dungeon", "string", mj::Value("Calyx_Golden_Treasures_Jarilo_VI"), "副本关卡名"),
            mk_param("team", "number", mj::Value((int64_t)1), "使用编队"),
            mk_param("use_fuel", "bool", mj::Value(false), "使用燃料补充开拓力"),
            mk_param("fuel_reserve", "number", mj::Value((int64_t)5), "保留燃料数量"),
        });
        add("Ornament", "Daily", 1, "饰品提取", {
            mk_param("dungeon", "string", mj::Value("Divergent_Universe_Eternal_Comedy"), "副本关卡名"),
            mk_param("use_stamina", "bool", mj::Value(false), "使用开拓力"),
            mk_param("use_immersifier", "bool", mj::Value(true), "使用沉浸器"),
        });
        add("DailyQuest", "Daily", 1, "每日任务", {});
        add("BattlePass", "Daily", 1, "无名勋礼", {});
        add("Assignment", "Daily", 1, "委托", {
            mk_param("claim_all", "bool", mj::Value(true), "一键领取"),
            mk_param("duration", "number", mj::Value((int64_t)20), "委托时长（小时）"),
            mk_param("event", "bool", mj::Value(true), "活动委托"),
        });
        add("DataUpdate", "Daily", 1, "仪表盘更新", {});
        add("Freebies", "Daily", 1, "白嫖奖励", {
            mk_param("support_reward", "bool", mj::Value(true), "支援奖励"),
            mk_param("mail_reward", "bool", mj::Value(true), "邮件奖励"),
            mk_param("redemption_code", "bool", mj::Value(true), "兑换码"),
        });
        add("Weekly", "Weekly", 2, "历战余响", {
            mk_param("weekly", "string", mj::Value("Echo_of_War_The_Comedy_of_Doom"), "周本关卡名"),
            mk_param("team", "number", mj::Value((int64_t)1), "使用编队"),
        });
        add("Rogue", "Weekly", 2, "模拟宇宙", {
            mk_param("world", "string", mj::Value("Simulated_Universe_World_8"), "模拟宇宙世界"),
            mk_param("path", "string", mj::Value("The_Hunt"), "命途"),
            mk_param("bonus", "string", mj::Value("Blessing Universe"), "奖励类型"),
            mk_param("use_immersifier", "bool", mj::Value(true), "使用沉浸器"),
            mk_param("weekly_farming", "bool", mj::Value(false), "每周积分 farming"),
            mk_param("team", "string", mj::Value(""), "使用编队"),
        });
        add("Daemon", "Tool", 3, "剧情连点器", {});
        add("PlannerScan", "Tool", 3, "角色养成规划", {
            mk_param("result_add", "bool", mj::Value(false), "把扫描结果加入规划"),
        });
        add("Start", "System", 4, "启动游戏", {});
        add("Stop", "System", 4, "关闭游戏", {});
        add("Restart", "System", 4, "重启游戏", {});
        return v;
    }
    static mj::Value build_groups() {
        mj::Value arr = mj::Value::array();
        auto add = [&](const char* name, const char* label, int order) {
            mj::Value g = mj::Value::object();
            g.set("name", mj::Value(name));
            g.set("label", mj::Value(label));
            g.set("order", (int64_t)order);
            g.set("default_expand", mj::Value(true));
            arr.push(std::move(g));
        };
        add("Daily", "每日", 1);
        add("Weekly", "每周", 2);
        add("Tool", "工具", 3);
        add("System", "系统", 4);
        return arr;
    }

    mj::Value cfg_ = mj::Value::object();
    std::vector<mj::Value> catalog_;
    mj::Value groups_ = mj::Value::array();
    std::string src_dir_, python_exe_, bridge_path_, config_name_, adb_path_, address_, package_, server_;
    bool bridge_ok_ = false;
    bool loaded_ = false;
    mutable std::mutex st_mtx_;
    AppStatus st_;
    std::mutex op_mtx_;
    std::mutex proc_mtx_;
    HANDLE process_ = nullptr;
    HANDLE stdout_read_ = nullptr;
    std::thread reader_;
    std::atomic<bool> running_{ false };
    std::atomic<bool> stop_requested_{ false };
    int64_t task_seq_ = 0;
    std::string current_task_;
    int64_t current_task_id_ = 0;

    static constexpr const char* kBridgeScript = R"PYSRC(
import argparse, json, os, sys, traceback

def emit(kind, **kw):
    data = {"event": kind}
    data.update(kw)
    sys.stdout.write("@@AUTOHUB@@" + json.dumps(data, ensure_ascii=False) + "\n")
    sys.stdout.flush()

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src-dir", required=True)
    ap.add_argument("--config", required=True)
    ap.add_argument("--task", required=True)
    ap.add_argument("--adb", default="")
    ap.add_argument("--package", default="")
    ap.add_argument("--server", default="")
    args = ap.parse_args()
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass
    try:
        sys.stderr = sys.stdout
    except Exception:
        pass
    root = os.path.abspath(args.src_dir)
    os.chdir(root)
    if root not in sys.path:
        sys.path.insert(0, root)
    if args.adb:
        os.environ["ADBUTILS_ADB_PATH"] = args.adb
        os.environ["ADB"] = args.adb.replace("\\", "/")
        try:
            from module.webui.setting import State
            want_adb = args.adb.replace("\\", "/")
            if State.deploy_config.AdbExecutable != want_adb:
                State.deploy_config.AdbExecutable = want_adb
        except Exception:
            pass
    ok = False
    err = ""
    try:
        from module.config.config import name_to_function
        from src import StarRailCopilot
        from inflection import underscore
        src = StarRailCopilot(config_name=args.config)
        src.config.bind(name_to_function(args.task))
        emit("start", task=args.task)
        try:
            res = src.run(underscore(args.task))
            ok = bool(res)
            if not ok:
                err = "task returned False"
        except SystemExit as e:
            code = e.code
            ok = code in (0, None)
            if not ok:
                err = "exit " + str(code)
        except BaseException as e:
            err = "%s: %s" % (type(e).__name__, e)
            traceback.print_exc()
    except SystemExit as e:
        code = e.code
        ok = code in (0, None)
        if not ok:
            err = "exit " + str(code)
    except BaseException as e:
        err = "%s: %s" % (type(e).__name__, e)
        traceback.print_exc()
    emit("done", task=args.task, ok=ok, error=err)
    return 0 if ok else 1

if __name__ == "__main__":
    sys.exit(main())
)PYSRC";
};

} // namespace hub
