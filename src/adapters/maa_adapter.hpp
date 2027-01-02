// MAA (MaaAssistantArknights) 适配器 —— 直接调用 MaaCore.dll 的 AsstApi
// 签名依据：MAA 官方 include/AsstCaller.h 与本机 Python 封装 asst.py（v6.13.0）
#include "../adapters/adapter.hpp"
#include "../util.hpp"
#include "../mumu_manager.hpp"

#include <windows.h>
#include <dxgi.h>
#include <cctype>
#include <cstdio>
#pragma comment(lib, "dxgi.lib")

namespace hub {


// AsstWin32ScreencapMethod / AsstWin32InputMethod
constexpr uint64_t SCREENCAP_SCREENDC = 32;
constexpr uint64_t INPUT_SEIZE = 1;

// AsstInstanceOpt::TouchMode（实测 MaaCore v6.13.0：仅接受小写 maatouch / minitouch）
constexpr int INST_TOUCH_MODE = 2;

class MaaAdapter : public IAdapter {
public:
    MaaAdapter() { kind_ = "maa"; }

    // ------------------------------------------------------------ 发现
    bool discover(const mj::Value& cfg) override {
        cfg_ = cfg;
        st_.kind = "maa";
        st_.name = cfg.get_str("display_name", "MAA");
        st_.install_dir = cfg.get_str("install_dir", "");
        st_.core_dll = st_.install_dir + "\\MaaCore.dll";
        if (!util::file_exists(st_.core_dll)) {
            st_.available = false;
            st_.error = "MaaCore.dll not found in " + st_.install_dir;
            return false;
        }
        st_.available = true;
        st_.error.clear();
        st_.task_count = (int64_t)catalog_.size();
        return true;
    }

    // ------------------------------------------------------------ 加载
    bool load() override {
        if (!st_.available) return false;
        std::wstring dll = util::utf8_to_wide(st_.core_dll);
        // r24 顺序修正：原先先 LoadLibrary、成功后才 AddDllDirectory/改 PATH——顺序
        // 颠倒，且 PATH 永久污染进程环境从不还原。改为：先设默认搜索策略并注册安装
        // 目录，再加载（参照 main.cpp core_version_mode 的既有正确做法）。
        static std::once_flag s_dll_dirs_once;
        std::call_once(s_dll_dirs_once, [] {
            SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS
                                     | LOAD_LIBRARY_SEARCH_USER_DIRS);
        });
        cookie_ = AddDllDirectory(util::utf8_to_wide(st_.install_dir).c_str());
        // 限定安全搜索目录加载（禁止回退到裸 LoadLibraryW 以免受当前目录/PATH DLL 劫持）
        HMODULE h = LoadLibraryExW(dll.c_str(), nullptr,
                                   LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR
                                   | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS
                                   | LOAD_LIBRARY_SEARCH_USER_DIRS);
        if (!h) {
            h = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        }
        if (!h) {
            st_.error = "LoadLibrary failed: " + st_.core_dll + " err=" + std::to_string(GetLastError());
            if (cookie_) { RemoveDllDirectory(cookie_); cookie_ = nullptr; }
            return false;
        }
        lib_ = h;
        if (!resolve_symbols()) {
            st_.error = "missing AsstApi exports";
            return false;
        }
        // user_dir 必须按执行器隔离：多个 maa worker 共享同一 install_dir 时，
        // MaaCore 各自的 asst.log（同一文件名）会因独占句柄竞争而集体静默丢日志
        // （2026-11-11 ENG01 实测：3 worker 共用 cache\autohub，仅 1 份日志幸存）。
        std::string exec_id = cfg_.get_str("exec_id", "");
        std::string user_dir = util::data_sub("state") + "\\worker-cache\\"
            + util::worker_data_key("maa", exec_id);
        util::ensure_dir(user_dir);
        fn_.AsstSetUserDir(user_dir.c_str());
        apply_inference_backend();
        if (!fn_.AsstLoadResource(st_.install_dir.c_str())) {
            st_.error = "AsstLoadResource failed";
            return false;
        }
        const char* ver = fn_.AsstGetVersion();
        st_.version = ver ? ver : "";
        cb_ = make_callback();
        handle_ = fn_.AsstCreateEx((void*)cb_, (void*)this);
        if (!handle_) {
            st_.error = "AsstCreateEx returned null";
            return false;
        }
        return true;
    }

    void unload() override {
        std::lock_guard<std::mutex> op_lk(op_mtx_);
        accepting_events_.store(false, std::memory_order_release);
        void* old = nullptr;
        {
            std::lock_guard<std::mutex> lk(st_mtx_);
            old = handle_;
            handle_ = nullptr;
        }
        if (old) { fn_.AsstDestroy(old); }
        if (cookie_) { RemoveDllDirectory(cookie_); cookie_ = nullptr; }
        if (lib_) { FreeLibrary(lib_); lib_ = nullptr; }
    }

    // ------------------------------------------------------------ 连接
    bool connect() override {
        std::lock_guard<std::mutex> op_lk(op_mtx_);
        void* old = nullptr;
        bool need_recreate = false;
        {
            std::lock_guard<std::mutex> lk(st_mtx_);
            if (!handle_) { st_.last_error = "not loaded"; return false; }
            if (st_.conn != "unknown") {
                old = handle_;
                handle_ = nullptr;
                need_recreate = true;
            }
            st_.conn = "connecting";
        }
        if (need_recreate) {
            // 销毁旧实例前屏蔽回调，防止旧实例尾回调在 clear() 之后污染 events_
            accepting_events_.store(false, std::memory_order_release);
            if (old) {
                fn_.AsstStop(old);
                fn_.AsstDestroy(old);
            }
            {
                std::lock_guard<std::mutex> lk(ev_mtx_);
                events_.clear();
            }
            accepting_events_.store(true, std::memory_order_release);
            void* fresh = cb_ ? fn_.AsstCreateEx((void*)cb_, (void*)this) : nullptr;
            std::lock_guard<std::mutex> lk(st_mtx_);
            handle_ = fresh;
            if (!handle_) {
                st_.conn = "failed";
                st_.last_error = "AsstCreateEx returned null on reconnect";
                return false;
            }
        }
        std::string mode = cfg_.get_path_str("connect.mode", "win32");
        if (mode == "adb") {
            std::string adb = cfg_.get_path_str("adb.adb_path", "");
            std::string addr = cfg_.get_path_str("adb.address", "");
            std::string conf = cfg_.get_path_str("adb.config", "General");
            std::string touch = cfg_.get_path_str("connect.touch_mode", "");
            if (adb.empty() || addr.empty()) {
                st_.conn = "failed";
                st_.last_error = "ADB 未配置（adb_path / address 为空）";
                return false;
            }
            // 触控方式必须在连接前设置；仿真触控 = maatouch
            std::string touch_note;
            if (!touch.empty()) {
                bool set_ok = fn_.AsstSetInstanceOption(handle_, INST_TOUCH_MODE, touch.c_str());
                touch_note = " touch_mode=" + touch + (set_ok ? "" : "(核心不接受)");
            }
            // 自动拉起模拟器（对齐 MAA GUI「启动设置」）：设备未就绪时先启动再连，
            // 避免模拟器崩溃/未开机导致整轮 connect-failed。180s 内只触发一次防风暴。
            bool emu_launch = false;
            if (const mj::Value* v = cfg_.find_path("connect.emulator_launch")) {
                emu_launch = (v->is_bool() && v->as_bool())
                          || (v->is_int() && v->as_int(0) != 0);
            }
            if (emu_launch) {
                auto addr_ready = [&]() -> bool {
                    std::string out;
                    std::wstring cmd = L"\"" + util::utf8_to_wide(adb) + L"\" devices";
                    if (!util::run_capture(cmd, out, 5000)) return false;
                    return out.find(addr + "\tdevice") != std::string::npos;
                };
                std::string path = cfg_.get_path_str("connect.emulator_path", "");
                std::string eargs = cfg_.get_path_str("connect.emulator_args", "");
                std::string why;
                bool allow_start = util::now_sec() - last_emu_launch_ >= 180.0;
                if (path.empty() || util::is_mumu_command(conf) || util::is_mumu_command(path + " " + eargs)) {
                    int wait = (int)cfg_.get_path_int("connect.emulator_wait_sec", 90);
                    if (!MumuCore::start_address(addr, why, allow_start, std::clamp(wait, 10, 300))) {
                        if (allow_start) last_emu_launch_ = util::now_sec();
                        st_.conn = "failed";
                        st_.last_error = "MuMu Core: " + why;
                        util::trace("[connect] " + st_.last_error);
                        return false;
                    }
                    adb = util::data_sub("emulators") + "\\sdk\\platform-tools\\adb.exe";
                } else if (!addr_ready() && allow_start) {
                    if (eargs.empty()) why = "emulator_args empty";
                    if (why.empty() && util::spawn_emulator(path, eargs, why)) {
                        last_emu_launch_ = util::now_sec();
                        util::trace("[connect] emulator launch: " + path + " " + eargs);
                        int wait_sec = (int)cfg_.get_path_int("connect.emulator_wait_sec", 90);
                        if (wait_sec < 10) wait_sec = 10;
                        if (wait_sec > 300) wait_sec = 300;
                        const double t0 = util::now_sec();
                        while (util::now_sec() - t0 < wait_sec && !addr_ready()) Sleep(2000);
                        util::trace("[connect] emulator wait done after "
                                    + std::to_string((int)(util::now_sec() - t0)) + "s addr=" + addr);
                        why.clear();
                    }
                    if (!why.empty()) util::trace("[connect] emulator launch failed: " + why);
                }
            }
            int r = fn_.AsstAsyncConnect(handle_, adb.c_str(), addr.c_str(), conf.c_str(), true);
            if (r <= 0) {
                st_.conn = "failed";
                st_.last_error = "AsstAsyncConnect 返回 " + std::to_string(r)
                                 + " (adb=" + adb + ", addr=" + addr + ", config=" + conf + ")"
                                 + touch_note;
                return false;
            }
            bool connected = fn_.AsstConnected(handle_) != 0;
            for (int i = 0; i < 80 && !connected; ++i) {   // 20s：装 mini-program + 首帧截图
                Sleep(250);
                connected = fn_.AsstConnected(handle_) != 0;
            }
            st_.ctrl_mode = "adb";
            if (!connected) {
                st_.conn = "failed";
                std::string why;
                {
                    std::lock_guard<std::mutex> lk(ev_mtx_);
                    for (auto it = events_.rbegin(); it != events_.rend(); ++it) {
                        if (it->category == "connection" || it->category == "error") {
                            why = it->what + " " + it->raw;
                            break;
                        }
                    }
                }
                st_.last_error = "连接失败：设备 " + addr + " 未就绪。" + why + touch_note;
                return false;
            }
            {   // 设备信息（uuid / 分辨率）来自 ConnectionInfo 事件
                std::lock_guard<std::mutex> lk(ev_mtx_);
                for (auto it = events_.rbegin(); it != events_.rend(); ++it) {
                    std::string u = it->details.get_str("uuid", "");
                    if (u.empty()) continue;
                    st_.uuid = u;
                    break;
                }
            }
            st_.conn = "connected";
            st_.last_error.clear();
            return true;
        }
        // Win32 挂窗
        std::string cls = cfg_.get_str("game_window_class", "UnityWndClass");
        std::string title = cfg_.get_str("game_window_title_regex", "Arknights");
        util::WindowInfo wi;
        if (!util::find_window(cls, title, wi)) {
            st_.conn = "failed";
            st_.last_error = "game window not found (class=" + cls + ", title~/" + title + "/). 请先启动游戏客户端。";
            return false;
        }
        uint64_t sc = (uint64_t)cfg_.get_path_int("connect.screencap_method", (int64_t)SCREENCAP_SCREENDC);
        uint64_t mm = (uint64_t)cfg_.get_path_int("connect.mouse_method", (int64_t)INPUT_SEIZE);
        uint64_t km = (uint64_t)cfg_.get_path_int("connect.keyboard_method", (int64_t)INPUT_SEIZE);
        int call_id = fn_.AsstAsyncAttachWindow(handle_, (void*)wi.hwnd, sc, mm, km, true);
        if (call_id <= 0) {
            st_.conn = "failed";
            st_.last_error = "AsstAsyncAttachWindow returned " + std::to_string(call_id);
            return false;
        }
        // 等待 AsyncCallInfo 回执（r24：收到明确的 ret=false 立刻结束，
        // 不再干等 75×200ms；关联键按 taskid/call_id 双口径匹配——不同 MaaCore
        // 版本 AsyncCallInfo 的字段名不一致，单认 taskid 可能永远匹配不上）
        bool ok = false, answered = false;
        for (int i = 0; i < 75 && !answered; ++i) {   // 最多 15s
            {
                std::lock_guard<std::mutex> lk(ev_mtx_);
                for (auto it = events_.rbegin(); it != events_.rend(); ++it) {
                    if (it->what != "AttachWindow") continue;
                    bool match = it->task_id == call_id;
                    if (auto* dd = it->details.find("details")) {
                        if (!match && dd->get_int("call_id", -1) == call_id) match = true;
                        if (!match && dd->get_int("callid", -1) == call_id) match = true;
                    }
                    if (!match) continue;
                    auto* d = it->details.find("details");
                    ok = d && d->get_bool("ret", false);
                    answered = true;
                    break;
                }
            }
            if (!answered) Sleep(200);
        }
        st_.ctrl_mode = "win32";
        st_.ctrl_hwnd = (int64_t)(intptr_t)wi.hwnd;
        if (ok) {
            st_.conn = "connected";
            st_.last_error.clear();
        } else {
            st_.conn = "failed";
            // r24：区分「核心明确拒绝」与「15 秒无回执」（原先两者报同一句话）
            st_.last_error = answered
                ? "attach rejected by MaaCore"
                : "attach callback timeout (15s, no AsyncCallInfo)";
        }
        return ok;
    }

    void disconnect() override {
        std::lock_guard<std::mutex> op_lk(op_mtx_);
        // 停止当前任务链并销毁/重建 AsstHandle，彻底关闭 MaaTouch adb shell 子进程，
        // 避免多个 MAA 执行器同时占用同一模拟器 ADB 的 MaaTouch 通道。
        accepting_events_.store(false, std::memory_order_release);
        void* old = nullptr;
        {
            std::lock_guard<std::mutex> lk(st_mtx_);
            old = handle_;
            handle_ = nullptr;
            st_.conn = "disconnected";
            st_.ctrl_hwnd = 0;
            st_.run = "idle";
            chain_err_ = false;
            offline_abort_ = false;
            offline_abort_reason_.clear();
            last_subtask_error_.clear();
        }
        if (old) {
            fn_.AsstStop(old);
            fn_.AsstDestroy(old);
        }
        {
            std::lock_guard<std::mutex> lk(ev_mtx_);
            events_.clear();
        }
        accepting_events_.store(true, std::memory_order_release);
        void* fresh = cb_ ? fn_.AsstCreateEx((void*)cb_, (void*)this) : nullptr;
        {
            std::lock_guard<std::mutex> lk(st_mtx_);
            handle_ = fresh;
        }
    }

    bool is_connected() override {
        std::lock_guard<std::mutex> op_lk(op_mtx_);
        if (!handle_) return false;
        return fn_.AsstConnected(handle_) != 0;
    }

    // ------------------------------------------------------------ 任务
    bool run_task(const std::string& task, const mj::Value& params, int64_t& out) override {
        std::lock_guard<std::mutex> op_lk(op_mtx_);
        out = 0;
        if (!handle_) { st_.last_error = "not loaded"; return false; }
        if (st_.conn != "connected" && (!fn_.AsstConnected || fn_.AsstConnected(handle_) == 0)) {
            st_.last_error = "not connected";
            return false;
        }
        std::string p = mj::Value::dump(params);
        int tid = fn_.AsstAppendTask(handle_, task.c_str(), p.c_str());
        if (tid <= 0) {
            st_.last_error = "AsstAppendTask(" + task + ") failed";
            return false;
        }
        if (!fn_.AsstStart(handle_)) {
            std::lock_guard<std::mutex> lk(st_mtx_);
            st_.last_error = "AsstStart failed";
            return false;
        }
        {
            std::lock_guard<std::mutex> lk(st_mtx_);
            st_.run = "running";
            st_.last_error.clear();
            chain_err_ = false;
            offline_abort_ = false;
            offline_abort_reason_.clear();
            last_subtask_error_.clear();
        }
        out = tid;
        return true;
    }

    bool stop() override {
        std::lock_guard<std::mutex> op_lk(op_mtx_);
        if (!handle_) return false;
        bool ok = fn_.AsstStop(handle_) != 0;
        if (ok) {
            std::lock_guard<std::mutex> lk(st_mtx_);
            st_.run = "idle";
            chain_err_ = false;
            offline_abort_ = false;
            offline_abort_reason_.clear();
        }
        return ok;
    }

    bool is_running() override {
        if (!handle_) return false;
        return fn_.AsstRunning(handle_) != 0;
    }

    AppStatus status() const override {
        // 未连接时不调用 AsstConnected：MaaCore 会对未初始化 controller 反复写
        // “m_controller is not inited” ERR 日志（快照 0.4s 轮询会刷屏）。
        bool conn_live = false;
        {
            std::lock_guard<std::mutex> lk(st_mtx_);
            conn_live = (st_.conn == "connected");
        }
        bool ctrl_alive = handle_ && conn_live && fn_.AsstConnected && (fn_.AsstConnected(handle_) != 0);
        double now = util::now_sec();
        bool need_probe = false;
        {
            std::lock_guard<std::mutex> lk(st_mtx_);
            need_probe = (now - last_win_probe_) >= 1.0;
        }
        bool win_alive = false;
        std::string win_title;
        if (need_probe) {
            util::WindowInfo wi;
            if (cfg_.get_path_str("connect.mode", "win32") == "win32") {
                win_alive = util::find_window(
                    cfg_.get_str("game_window_class", "UnityWndClass"),
                    cfg_.get_str("game_window_title_regex", "Arknights"), wi);
            } else {
                win_alive = util::find_emulator_window(wi) || ctrl_alive;
            }
            if (win_alive && wi.hwnd) win_title = util::window_title(wi.hwnd);
        }
        std::lock_guard<std::mutex> lk(st_mtx_);
        st_.offline_abort = offline_abort_;
        if (need_probe) {
            cached_win_running_ = win_alive;
            cached_win_title_ = win_title;
            last_win_probe_ = now;
        }
        st_.game_running = cached_win_running_;
        st_.game_title = cached_win_title_;
        if (st_.conn == "connected" && !ctrl_alive) {
            st_.conn = "disconnected";
            st_.ctrl_hwnd = 0;
        }
        return st_;
    }

    std::vector<mj::Value> task_catalog() const override { return catalog_; }

    std::vector<AdapterEvent> drain_events() override {
        std::lock_guard<std::mutex> lk(ev_mtx_);
        std::vector<AdapterEvent> out;
        out.swap(events_);
        return out;
    }

private:
    // MAA 的推理后端由 Hub 设置页下发（auto/cpu/directml/webgpu）。
    // MaaCore 走进程级静态选项：1=cpu_ocr，2=gpu_ocr；GPU 选择器格式为
    // "<directml|webgpu>:<index|luid:16位十六进制>"，与官方 GUI 的 Performance 设置一致。
    // 这里默认选显存最大的非软件 DXGI 适配器（LUID 唯一对应，DirectML/WebGPU 通用）。
    static std::string preferred_gpu_selector() {
        IDXGIFactory1* factory = nullptr;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1),
                                      reinterpret_cast<void**>(&factory))) || !factory) {
            return "0";
        }
        bool found = false;
        LONGLONG best_mem = -1;
        DXGI_ADAPTER_DESC1 best{};
        for (UINT i = 0;; ++i) {
            IDXGIAdapter1* adapter = nullptr;
            if (factory->EnumAdapters1(i, &adapter) != S_OK || !adapter) break;
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc))) {
                const bool software = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
                const LONGLONG mem = static_cast<LONGLONG>(desc.DedicatedVideoMemory);
                if (!software && (!found || mem > best_mem)) {
                    best = desc;
                    best_mem = mem;
                    found = true;
                }
            }
            adapter->Release();
        }
        factory->Release();
        if (!found) return "0";
        char buf[32];
        std::snprintf(buf, sizeof(buf), "luid:%08X%08X",
                      static_cast<unsigned>(best.AdapterLuid.HighPart),
                      static_cast<unsigned>(best.AdapterLuid.LowPart));
        return buf;
    }

    void apply_inference_backend() {
        std::string backend = cfg_.get_str("inference_backend", "auto");
        for (char& c : backend) c = (char)tolower((unsigned char)c);
        if (backend != "cpu" && backend != "directml" && backend != "webgpu") backend = "auto";
        if (backend == "auto") {
            util::trace("maa inference backend=auto (core default)");
            return;
        }
        if (!fn_.AsstSetStaticOption) {
            util::trace("maa inference backend=" + backend + " skipped: AsstSetStaticOption missing");
            return;
        }
        if (backend == "cpu") {
            const bool ok = fn_.AsstSetStaticOption(1, "");
            util::trace(std::string("maa inference backend=cpu ret=") + (ok ? "1" : "0"));
            return;
        }
        const std::string selector = backend + ":" + preferred_gpu_selector();
        const bool ok = fn_.AsstSetStaticOption(2, selector.c_str());
        util::trace("maa inference backend=" + backend + " selector=" + selector
                    + " ret=" + (ok ? "1" : "0"));
    }

    // ------------------------------------------------------------ 符号
    struct Fn {
        void* (*AsstCreate)() = nullptr;
        void* (*AsstCreateEx)(void*, void*) = nullptr;
        void (*AsstDestroy)(void*) = nullptr;
        bool (*AsstSetUserDir)(const char*) = nullptr;
        bool (*AsstLoadResource)(const char*) = nullptr;
        bool (*AsstSetInstanceOption)(void*, int, const char*) = nullptr;
        bool (*AsstSetStaticOption)(int, const char*) = nullptr;
        int (*AsstAppendTask)(void*, const char*, const char*) = nullptr;
        bool (*AsstSetTaskParams)(void*, int, const char*) = nullptr;
        bool (*AsstStart)(void*) = nullptr;
        bool (*AsstStop)(void*) = nullptr;
        bool (*AsstRunning)(void*) = nullptr;
        bool (*AsstConnected)(void*) = nullptr;
        const char* (*AsstGetVersion)() = nullptr;
        void (*AsstLog)(const char*, const char*) = nullptr;
        int (*AsstAsyncConnect)(void*, const char*, const char*, const char*, bool) = nullptr;
        int (*AsstAsyncAttachWindow)(void*, void*, uint64_t, uint64_t, uint64_t, bool) = nullptr;
        uint64_t (*AsstGetImage)(void*, void*, uint64_t) = nullptr;
        uint64_t (*AsstGetNullSize)() = nullptr;
    };

    template <typename T>
    bool sym(T& target, const char* name) {
        target = reinterpret_cast<T>(GetProcAddress(lib_, name));
        return target != nullptr;
    }

    bool resolve_symbols() {
        bool ok = true;
        ok &= sym(fn_.AsstCreate, "AsstCreate");
        ok &= sym(fn_.AsstCreateEx, "AsstCreateEx");
        ok &= sym(fn_.AsstDestroy, "AsstDestroy");
        ok &= sym(fn_.AsstSetUserDir, "AsstSetUserDir");
        ok &= sym(fn_.AsstLoadResource, "AsstLoadResource");
        ok &= sym(fn_.AsstSetInstanceOption, "AsstSetInstanceOption");
        ok &= sym(fn_.AsstSetStaticOption, "AsstSetStaticOption");
        ok &= sym(fn_.AsstAppendTask, "AsstAppendTask");
        ok &= sym(fn_.AsstSetTaskParams, "AsstSetTaskParams");
        ok &= sym(fn_.AsstStart, "AsstStart");
        ok &= sym(fn_.AsstStop, "AsstStop");
        ok &= sym(fn_.AsstRunning, "AsstRunning");
        ok &= sym(fn_.AsstConnected, "AsstConnected");
        ok &= sym(fn_.AsstGetVersion, "AsstGetVersion");
        ok &= sym(fn_.AsstLog, "AsstLog");
        ok &= sym(fn_.AsstAsyncConnect, "AsstAsyncConnect");
        ok &= sym(fn_.AsstAsyncAttachWindow, "AsstAsyncAttachWindow");
        ok &= sym(fn_.AsstGetImage, "AsstGetImage");
        ok &= sym(fn_.AsstGetNullSize, "AsstGetNullSize");
        return ok;
    }

    // ------------------------------------------------------------ 回调
    // AsstApiCallback: void(AsstMsgId msg, const char* details_json, void* custom_arg)
    // x64 Windows 单一调用约定，直接用普通函数指针即可。
    using CallbackT = void (*)(int, const char*, void*);
    static void trampoline(int msg, const char* details_json, void* arg) {
        auto* self = reinterpret_cast<MaaAdapter*>(arg);
        self->on_callback(msg, details_json ? details_json : "");
    }

    CallbackT make_callback() { return &MaaAdapter::trampoline; }

public:
    // 识别 MaaCore 在“资源载入异常/离线确认”弹窗上的中止特征：这类中止 MaaCore
    // 仍会发 TaskChainCompleted，只能按子任务详情区分，不能当作成功完成。
    // 正常完成时 StartUp 也会出现 “exec times exceeded”（task=StartUp），而正常停止
    // （如理智不足的 Fight）的 action=Stop 并不匹配 OfflineConfirm.png，均不误判。
    static std::string offline_confirm_abort_reason(const std::string& what,
                                                    const mj::Value& details) {
        const mj::Value* inner = details.find("details");
        if (!inner || !inner->is_object()) return "";
        const std::string itask = inner->get_str("task", "");
        if (what == "SubTaskStart") {
            const std::string action = inner->get_str("action", "");
            const mj::Value* res = inner->find("result");
            const std::string tmpl = (res && res->is_object()) ? res->get_str("template", "") : "";
            if (action == "Stop" && tmpl == "OfflineConfirm.png")
                return "资源载入异常弹窗（OfflineConfirm）中止了任务";
        }
        if (what == "ExceededLimit" || what == "SubTaskExtraInfo") {
            const std::string w = details.get_str("what", "");
            if ((what == "ExceededLimit" || w == "ExceededLimit") &&
                itask.rfind("OfflineConfirm", 0) == 0)
                return "资源载入异常弹窗重试超限（OfflineConfirmImpl），未能回到主界面";
        }
        return "";
    }

    static std::string subtask_error_summary(const std::string& raw,
                                             const mj::Value& details) {
        const mj::Value* inner = details.find("details");
        std::string sub = details.get_str("subtask", "");
        std::string cls = details.get_str("class", "");
        if (sub.empty() && inner && inner->is_object()) sub = inner->get_str("subtask", "");
        if (!sub.empty()) return sub + (cls.empty() ? "" : " (" + cls + ")");
        std::string s = raw.substr(0, 240);
        return s.empty() ? std::string("SubTaskError") : s;
    }

private:
    void on_callback(int msg, const std::string& raw) {
        if (!accepting_events_.load(std::memory_order_acquire)) return;
        static const std::map<int, std::pair<const char*, const char*>> kMsg = {
            { 0, {"error", "InternalError"} },
            { 1, {"error", "InitFailed"} },
            { 2, {"connection", "ConnectionInfo"} },
            { 3, {"task", "AllTasksCompleted"} },
            { 4, {"connection", "AsyncCallInfo"} },
            { 5, {"info", "Destroyed"} },
            { 10000, {"error", "TaskChainError"} },
            { 10001, {"task", "TaskChainStart"} },
            { 10002, {"task", "TaskChainCompleted"} },
            { 10003, {"task", "TaskChainExtraInfo"} },
            { 10004, {"task", "TaskChainStopped"} },
            { 20000, {"error", "SubTaskError"} },
            { 20001, {"subtask", "SubTaskStart"} },
            { 20002, {"subtask", "SubTaskCompleted"} },
            { 20003, {"subtask", "SubTaskExtraInfo"} },
            { 20004, {"subtask", "SubTaskStopped"} },
            { 30000, {"info", "ReportRequest"} },
        };
        auto it = kMsg.find(msg);
        const char* cat = "info";
        const char* fallback_what = "Msg";
        if (it != kMsg.end()) { cat = it->second.first; fallback_what = it->second.second; }
        AdapterEvent ev;
        ev.source = "maa:" + std::to_string(msg);
        ev.category = cat;
        ev.raw = raw;
        if (!raw.empty()) {
            mj::Value d;
            if (mj::try_parse(raw, d)) {
                ev.details = std::move(d);
                std::string w = ev.details.get_str("what", "");
                ev.what = w.empty() ? fallback_what : w;
                ev.task = ev.details.get_str("taskchain", "");
                if (ev.task.empty()) ev.task = ev.details.get_str("subtask", "");
                ev.task_id = ev.details.get_int("taskid", 0);
            } else {
                ev.what = fallback_what;
                ev.details.set("_raw", mj::Value(raw));
            }
        } else {
            ev.what = fallback_what;
        }
        // 运行状态维护
        const std::string offline_why = offline_confirm_abort_reason(ev.what, ev.details);
        const std::string sub_err = ev.what == "SubTaskError"
            ? subtask_error_summary(raw, ev.details) : std::string();
        std::lock_guard<std::mutex> lk(st_mtx_);
        if (ev.what == "TaskChainStart") {
            offline_abort_ = false;
            offline_abort_reason_.clear();
            last_subtask_error_.clear();
            st_.run = "running";
        }
        if (!offline_why.empty()) {
            offline_abort_ = true;
            offline_abort_reason_ = offline_why;
        }
        if (!sub_err.empty()) last_subtask_error_ = sub_err;
        if (ev.what == "TaskChainError") {
            chain_err_ = true;
            st_.run = "failed";
            const std::string chain = ev.task;
            const std::string detail = last_subtask_error_.empty() ? raw.substr(0, 400)
                                                                   : last_subtask_error_;
            st_.last_error = chain.empty() ? detail : (chain + ": " + detail);
        }
        if (ev.what == "TaskChainCompleted" || ev.what == "AllTasksCompleted") {
            if (offline_abort_) {
                st_.run = "failed";
                st_.last_error = offline_abort_reason_.empty()
                    ? std::string("资源载入异常弹窗导致任务中止") : offline_abort_reason_;
            } else {
                st_.run = chain_err_ ? "failed" : "idle";
            }
        }
        emit(std::move(ev));
    }

    // ------------------------------------------------------------ 任务目录（与官方文档一致）
    static std::vector<mj::Value> build_catalog() {
        std::vector<mj::Value> v;
        auto add = [&](const char* name, const char* desc, std::vector<mj::Value> params) {
            mj::Value t = mj::Value::object();
            t.set("app", mj::Value("maa"));
            t.set("name", mj::Value(name));
            t.set("kind", mj::Value("task"));
            t.set("description", mj::Value(desc));
            t.set("params", mj::Value::array());
            for (auto& p : params) t["params"].push(std::move(p));
            v.push_back(std::move(t));
        };
        auto p = [](const char* n, const char* type, bool req, mj::Value def, const char* d,
                    std::vector<std::string> en = {}) {
            mj::Value pv = mj::Value::object();
            pv.set("name", mj::Value(n));
            pv.set("type", mj::Value(type));
            pv.set("required", mj::Value(req));
            pv.set("default", std::move(def));
            pv.set("description", mj::Value(d));
            if (!en.empty()) {
                pv.set("enum", mj::Value::array());
                for (auto& e : en) pv["enum"].push(mj::Value(e));
            }
            return pv;
        };

        add("StartUp", "开始唤醒（启动/切换账号/进入游戏）", {
            p("client_type", "string", true, mj::Value("Official"), "客户端版本",
              { "Official", "Bilibili", "txwy", "YoStarEN", "YoStarJP", "YoStarKR" }),
            p("start_game_enabled", "bool", false, mj::Value(true), "是否自动启动客户端（MAA 默认开启）"),
            p("account_name", "string", false, mj::Value(""), "切换账号（登录名片段）"),
        });
        add("Recruit", "公开招募", {
            p("refresh", "bool", false, mj::Value(true), "刷新三星 Tag"),
            p("select", "array", true, [&] {
                mj::Value a = mj::Value::array();
                a.push((int64_t)5); a.push((int64_t)4); a.push((int64_t)3);
                return a;
            }(), "点击的 Tag 等级"),
            p("confirm", "array", true, [&] {
                mj::Value a = mj::Value::array();
                a.push((int64_t)3); a.push((int64_t)4); a.push((int64_t)5);
                return a;
            }(), "确认的 Tag 等级"),
            p("times", "number", false, mj::Value(4), "招募次数，0=仅计算"),
        });
        add("Infrast", "基建换班", {
            p("mode", "number", false, mj::Value(0), "0默认 10000自定义 20000轮换"),
            p("facility", "array", true, [&] {
                mj::Value a = mj::Value::array();
                for (const char* f : { "Control", "Mfg", "Trade", "Power",
                                       "Reception", "Office", "Training", "Processing" })
                    a.push(mj::Value(f));
                return a;
            }(), "设施列表"),
            p("drones", "string", false, mj::Value("_NotUse"), "无人机用途",
              { "_NotUse", "Money", "SyntheticJade", "CombatRecord", "Chip", "PureGold", "OriginStone" }),
            p("filename", "string", false, mj::Value(""), "自定义排班 JSON 路径"),
            p("plan_index", "number", false, mj::Value(0), "自定义排班方案索引"),
            p("continue_training", "bool", false, mj::Value(false), "继续当前专精训练"),
            p("replenish", "bool", false, mj::Value(false), "源石碎片自动补货"),
            p("fiammetta_recovery_enabled", "bool", false, mj::Value(false), "使用菲亚梅塔恢复心情"),
            p("fiammetta_targets", "array", false, mj::Value::array(), "菲亚梅塔指定干员"),
        });
        add("Fight", "理智作战（刷关卡/掉落统计）", {
            p("stage", "string", false, mj::Value(""), "关卡名，空=当前/上次"),
            p("medicine", "number", false, mj::Value(0), "最大理智药数量"),
            p("stone", "number", false, mj::Value(0), "最大吃石头数量"),
            p("times", "number", false, mj::Value(2147483647), "战斗次数"),
            p("series", "number", false, mj::Value(-1), "代理倍率 -1~6（-1=AUTO）"),
            p("drops", "object", false, mj::Value::object(), "指定掉落即停 {item_id: qty}"),
            p("report_to_penguin", "bool", false, mj::Value(false), "上报企鹅数据"),
        });
        add("Mall", "领取信用并购物", {
            p("visit_friends", "bool", false, mj::Value(true), "访问好友基建"),
            p("shopping", "bool", false, mj::Value(true), "购物"),
            p("buy_first", "array", false, [&] {
                mj::Value a = mj::Value::array();
                a.push(mj::Value("招聘许可"));
                return a;
            }(), "优先购买"),
            p("blacklist", "array", false, [&] {
                mj::Value a = mj::Value::array();
                a.push(mj::Value("加急许可"));
                return a;
            }(), "黑名单"),
        });
        add("Award", "领取日常/邮件等奖励", {
            p("award", "bool", false, mj::Value(true), "每日/每周任务奖励"),
            p("mail", "bool", false, mj::Value(true), "邮件奖励"),
            p("recruit", "bool", false, mj::Value(false), "每日免费单抽"),
        });
        add("Roguelike", "集成战略（肉鸽）", {
            p("theme", "string", false, mj::Value("Sami"), "主题",
              { "Phantom", "Mizuki", "Sami", "Sarkaz", "JieGarden", "BlackFlow" }),
            p("difficulty", "number", false, mj::Value(0), "难度"),
            p("mode", "number", false, mj::Value(0), "模式"),
            p("squad", "string", false, mj::Value(""), "开局分队"),
            p("starts_count", "number", false, mj::Value(2147483647), "探索次数"),
            p("investment_enabled", "bool", false, mj::Value(false), "投资源石锭"),
        });
        add("Copilot", "自动抄作业", {
            p("filename", "string", false, mj::Value(""), "作业 JSON 路径"),
            p("stage_name", "string", false, mj::Value(""), "关卡名（可选）"),
            p("formation", "bool", false, mj::Value(false), "自动编队"),
            p("add_trust", "bool", false, mj::Value(false), "补充低信赖干员"),
            p("ignore_requirements", "bool", false, mj::Value(false), "忽略干员属性要求"),
            p("use_sanity_potion", "bool", false, mj::Value(false), "自动使用理智药"),
            p("support_unit_usage", "number", false, mj::Value(0), "借助战策略 0不借 1补漏 2指定助战 3补漏否则随机"),
            p("support_unit_name", "string", false, mj::Value(""), "指定助战干员"),
            p("loop_times", "number", false, mj::Value(1), "循环次数"),
        });
        add("Depot", "仓库识别（数据采集）", {});
        add("OperBox", "干员 box 识别（数据采集）", {});
        add("Reclamation", "生息演算", {
            p("theme", "string", false, mj::Value("Tales"), "主题", { "Tales", "Fire" }),
            p("mode", "number", false, mj::Value(0), "模式 0无存档/1读档"),
            p("tools_to_craft", "array", false, mj::Value::array(), "制作工具列表"),
            p("num_craft_batches", "number", false, mj::Value(16), "制作轮数"),
            p("increment_mode", "number", false, mj::Value(0), "增量模式 0次数/1天数"),
            p("clear_store", "bool", false, mj::Value(false), "清空商店"),
        });
        add("Custom", "自定义 pipeline 任务", {
            p("task_names", "array", true, mj::Value::array(), "任务名列表"),
        });
        add("CloseDown", "关闭游戏客户端", {
            p("client_type", "string", true, mj::Value("Official"), "客户端版本"),
        });
        return v;
    }

    mj::Value cfg_;
    double last_emu_launch_ = 0;   // 上次自动拉起模拟器时间（180s 防重）
    mutable AppStatus st_;
    mutable double last_win_probe_ = 0;
    mutable bool cached_win_running_ = false;
    mutable std::string cached_win_title_;
    // MAA 报错链后紧跟 AllTasksCompleted，不锁住失败就会被冲成 idle，整串误报 done
    bool chain_err_ = false;
    // 资源载入异常/OfflineConfirm 弹窗中止（MaaCore 仍发 TaskChainCompleted）需单独判失败
    bool offline_abort_ = false;
    std::string offline_abort_reason_;
    std::string last_subtask_error_;
    mutable std::mutex st_mtx_;
    mutable std::mutex op_mtx_;
    std::atomic<bool> accepting_events_{ true };
    HMODULE lib_ = nullptr;
    DLL_DIRECTORY_COOKIE cookie_ = nullptr;
    void* handle_ = nullptr;
    CallbackT cb_ = nullptr;
    Fn fn_;
    std::vector<mj::Value> catalog_ = build_catalog();
};

} // namespace hub
