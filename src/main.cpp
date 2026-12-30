// AutoHub C++ 入口（原生窗口版）
//   AutoHub.exe                     GUI 模式：原生 Win32 窗口（无任何网页特性）
//   AutoHub.exe --check             干跑自检（控制台输出，不启动 UI）
//   AutoHub.exe --worker K C        worker 子进程模式（内部使用）
//   AutoHub.exe --core-version K D  探测某核心目录的版本（子进程，内部使用）
#ifndef NOMINMAX
#define NOMINMAX
#endif
// GDI+ 需要完整 windows.h，不能定义 WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <gdiplus.h>
#pragma comment(lib, "gdiplus.lib")
#include <algorithm>
#include <cstdio>
#include <iostream>
#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "app_window.hpp"
#include "config_import.hpp"
#include "core_manager.hpp"
#include "hub.hpp"
#include "mumu_manager.hpp"
#include "settings.hpp"
#include "json.hpp"
#include "util.hpp"
#include "worker_main.hpp"
#include "stage_research.hpp"

using namespace hub;


static mj::Value load_config(const std::string& path) {
    std::string content;
    std::string p = path.empty() ? (util::exe_dir() + "\\config.json") : path;
    if (!util::read_file(p, content)) {
        std::string dev = util::parent_dir(util::exe_dir()) + "\\config.example.json";
        if (!util::read_file(dev, content)) {
            mj::Value v = mj::Value::object();
            mj::Value a = mj::Value::object();
            mj::Value maa = mj::Value::object();
            maa.set("enabled", true);
            maa.set("install_dir", "D:\\Application\\MAA");
            maa.set("display_name", "MAA (明日方舟)");
            maa.set("game_window_class", "UnityWndClass");
            maa.set("game_window_title_regex", "Arknights");
            mj::Value c1 = mj::Value::object();
            c1.set("mode", "win32");
            c1.set("screencap_method", 32);
            c1.set("mouse_method", 1);
            c1.set("keyboard_method", 1);
            maa.set("connect", std::move(c1));
            mj::Value end = mj::Value::object();
            end.set("enabled", true);
            end.set("install_dir", "D:\\Application\\MaaEnd");
            end.set("display_name", "MaaEnd (终末地)");
            end.set("game_window_class", "UnityWndClass");
            end.set("game_window_title_regex", "Endfield");
            mj::Value c2 = mj::Value::object();
            c2.set("mode", "win32");
            c2.set("screencap_method", 32);
            c2.set("mouse_method", 1);
            c2.set("keyboard_method", 1);
            end.set("connect", std::move(c2));
            a.set("maa", std::move(maa));
            a.set("maaend", std::move(end));
            v.set("apps", std::move(a));
            mj::Value llm = mj::Value::object();
            llm.set("enabled", false);
            llm.set("base_url", "https://api.deepseek.com");
            llm.set("api_key", "");
            llm.set("model", "deepseek-chat");
            llm.set("temperature", 0.2);
            llm.set("max_tokens", 2000);
            llm.set("timeout_sec", 60);
            v.set("llm", std::move(llm));
            return v;
        }
    }
    mj::Value v;
    if (!mj::try_parse(content, v)) return mj::Value::object();
    return v;
}

static void crash_log(const char* why) noexcept {
    // Do not initialize/migrate the normal data store from an exception handler.
    // An early failure (including one during migration) must not fall back to CWD.
    wchar_t path[32768];
    const DWORD n = GetModuleFileNameW(nullptr, path, _countof(path));
    if (n == 0 || n >= _countof(path)) return;
    wchar_t* end = wcsrchr(path, L'\\');
    if (!end) return;
    const size_t remaining = _countof(path) - (end - path);
    if (wcscpy_s(end, remaining, L"\\AutoHubData") != 0) return;
    struct CrashDirectory {
        HANDLE h = INVALID_HANDLE_VALUE;
        ~CrashDirectory() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
        bool open(const wchar_t* p) noexcept {
            CreateDirectoryW(p, nullptr);
            h = CreateFileW(p, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            BY_HANDLE_FILE_INFORMATION info{};
            return h != INVALID_HANDLE_VALUE && GetFileInformationByHandle(h, &info) &&
                (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE));
        }
    } root, state;
    if (!root.open(path)) return;
    if (wcscpy_s(end, remaining, L"\\AutoHubData\\state") != 0) return;
    if (!state.open(path)) return;
    if (wcscpy_s(end, remaining, L"\\AutoHubData\\state\\autohub-crash.log") != 0) return;
    HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(file) != FILE_TYPE_DISK || !GetFileInformationByHandle(file, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE))) {
        CloseHandle(file);
        return;
    }
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char line[256];
    const int count = snprintf(line, sizeof(line), "[%04u-%02u-%02u %02u:%02u:%02u] %s\r\n",
        (unsigned)t.wYear, (unsigned)t.wMonth, (unsigned)t.wDay, (unsigned)t.wHour,
        (unsigned)t.wMinute, (unsigned)t.wSecond, why);
    DWORD written = 0;
    if (count > 0 && static_cast<size_t>(count) < sizeof(line)) {
        WriteFile(file, line, static_cast<DWORD>(count), &written, nullptr);
    }
    CloseHandle(file);
}

// 子进程模式：加载核心 DLL 查询真实版本
// 注意：必须在核心目录上设置 DLL 搜索目录，否则 MaaCore/MaaFramework 的
// 同目录依赖（MaaUtils/opencv/onnxruntime）无法解析。
static int core_version_mode(const std::string& kind, const std::string& path) {
    std::wstring wpath = util::utf8_to_wide(path);
    // 顺序很重要：先设默认搜索策略，再注册目录；反序会让 cookie 失效（err=87）
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS
                             | LOAD_LIBRARY_SEARCH_USER_DIRS);
    DLL_DIRECTORY_COOKIE cookie = AddDllDirectory(wpath.c_str());
    DLL_DIRECTORY_COOKIE cookie2 = nullptr;
    if (kind == "maaend") {
        cookie2 = AddDllDirectory(util::utf8_to_wide(path + "\\maafw").c_str());
    }
    auto cleanup_cookies = [&]() {
        if (cookie2) { RemoveDllDirectory(cookie2); cookie2 = nullptr; }
        if (cookie) { RemoveDllDirectory(cookie); cookie = nullptr; }
    };
    HMODULE h = nullptr;
    std::wstring dll = util::utf8_to_wide(kind == "maa"
        ? path + "\\MaaCore.dll" : path + "\\maafw\\MaaFramework.dll");
    h = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h) h = LoadLibraryW(dll.c_str());
    if (!h) {
        fprintf(stderr, "[core-version] LoadLibrary failed: %s (err=%lu)\n",
                util::wide_to_utf8(dll).c_str(), GetLastError());
        cleanup_cookies();
        return 1;
    }
    using Fn = const char* (*)();
    auto f = (Fn)GetProcAddress(h, kind == "maa" ? "AsstGetVersion" : "MaaVersion");
    if (!f) {
        fprintf(stderr, "[core-version] export not found (err=%lu)\n", GetLastError());
        FreeLibrary(h);
        cleanup_cookies();
        return 1;
    }
    printf("%s", f());
    FreeLibrary(h);
    cleanup_cookies();
    return 0;
}

// ---------------- 无头设备驱动（不创建任何窗口） ----------------
// AutoHub.exe --cli <cmd> [args]
//   ping / devices / tasks <exec> / connect <exec> / disconnect <exec>
//   run <exec> <task> [params|@file] [--timeout N] / stop <exec>
//   events [n] [exec] / get-connect <exec> / set-connect <exec> <json|@file>
//   override <exec> <task|*> [params|@file]  只映射不执行，回显 entry + pipeline_override
//   accounts / add-account <game> <label> <identifier> [match] [server] [notes]
//   use-account <game> <id> / link <exec> <account_id>
static std::string cli_arg(const std::vector<std::string>& a, size_t i, const std::string& def = "") {
    return i < a.size() ? a[i] : def;
}

// --timeout 60 和 --timeout=60 都得认：命令行是从 mp\cli_cmd.txt 读回来的，
// 写成等号形式时旧代码只认空格形式，超时会静默退回默认值，卡死的任务再也停不下来。
static int cli_flag_int(const std::vector<std::string>& a, const std::string& name, int def) {
    std::string eq = name + "=";
    for (size_t i = 1; i < a.size(); ++i) {
        if (a[i] == name && i + 1 < a.size()) return atoi(a[i + 1].c_str());
        if (a[i].rfind(eq, 0) == 0) return atoi(a[i].c_str() + eq.size());
    }
    return def;
}

static bool cli_has_flag(const std::vector<std::string>& a, const std::string& name) {
    for (size_t i = 1; i < a.size(); ++i) {
        if (a[i] == name) return true;
        if (a[i].rfind(name + "=", 0) == 0) return true;
    }
    return false;
}

static std::string cli_read_blob(const std::string& s) {
    if (!s.empty() && s[0] == '@') {
        std::string c;
        if (util::read_file(s.substr(1), c)) return c;
        return {};  // Do not substitute default options when a requested file is missing.
    }
    return s;
}

static int run_cli(const std::vector<std::string>& args, const mj::Value& config) {
    std::string cmd = args.empty() ? "" : args[0];
    if (cmd.empty() || cmd == "help" || cmd == "--help" || cmd == "-h") {
        printf("usage: AutoHub --cli ping|devices|tasks|presets|import|sched-list|sched-tasks|sched-eval|sched-run|sched-tick|serve|connect|run|seq|stop|events|get-connect|set-connect|override|accounts|add-account|use-account|link|core-check|core-update|core-pull|emulators|mumu\n");
        // help 显式请求返回 0；空命令保持 rc=2 兼容旧脚本
        return cmd.empty() ? 2 : 0;
    }
    if (cmd == "mumu") return MumuCore::cli(args);
    if (cmd == "emulators") {
        const auto sub = cli_arg(args, 1, "status");
        if (sub == "help" || sub == "--help" || sub == "-h") {
            printf("usage: AutoHub --cli emulators status|list|deploy|build-base|create|start|stop|restart|open|delete|install-apk|bind|gpu|gpus|perf|freeze|unfreeze|migrate\n"
                   "  deploy\n  build-base <endfield|arknights|starrail>\n  create <endfield|arknights|starrail> <name>\n  delete <id> --confirm\n  bind <executor> <emulator|none|->\n"
                   "  gpu <emulator> <auto|integrated|dedicated|<GPU名称>>\n  gpus [--json]\n"
                   "  perf <emulator> <cpu_cores> <ram_mb>\n"
                   "  open <emulator> [--wait 90]\n  freeze <emulator>（冻结为基础镜像并隐藏/解绑）\n  unfreeze <emulator>\n"
                   "  status/list [--all] [--json]\n  migrate <emulator|--all>（旧全量磁盘迁移为基础镜像+差分盘）\n");
            return 0;
        }
        if (sub == "build-base" && (args.size() != 3 || !EmulatorManager::find_game_preset(args[2]))) {
            fprintf(stderr, "usage: AutoHub --cli emulators build-base <endfield|arknights|starrail>\n");
            return 2;
        }
        if (sub == "deploy" && args.size() != 2) {
            fprintf(stderr, "usage: AutoHub --cli emulators deploy\n");
            return 2;
        }
        if (sub == "create" && (args.size() != 4 || (args[2] != "endfield" && args[2] != "arknights" && args[2] != "starrail") ||
            util::trim_ascii(args[3]).empty() || args[3].rfind("--", 0) == 0)) {
            fprintf(stderr, "usage: AutoHub --cli emulators create <endfield|arknights|starrail> <name>\n");
            return 2;
        }
        if (sub == "delete" && (args.size() != 4 || args[2].empty() ||
            args[2].rfind("--", 0) == 0 || args[3] != "--confirm")) {
            fprintf(stderr, "usage: AutoHub --cli emulators delete <id> --confirm\n");
            return 2;
        }
        if (sub == "bind" && (args.size() != 4 || util::trim_ascii(args[2]).empty() ||
            util::trim_ascii(args[3]).empty() || args[2].rfind("--", 0) == 0 || args[3].rfind("--", 0) == 0)) {
            fprintf(stderr, "usage: AutoHub --cli emulators bind <executor> <emulator|none|->\n");
            return 2;
        }
        if (sub == "gpu" && (args.size() != 4 || util::trim_ascii(args[2]).empty() ||
            util::trim_ascii(args[3]).empty() || args[2].rfind("--", 0) == 0 || args[3].rfind("--", 0) == 0)) {
            fprintf(stderr, "usage: AutoHub --cli emulators gpu <emulator> <auto|integrated|dedicated|<GPU名称>>\n");
            return 2;
        }
        if (sub == "gpus" && args.size() > 2 && !(args.size() == 3 && args[2] == "--json")) {
            fprintf(stderr, "usage: AutoHub --cli emulators gpus [--json]\n");
            return 2;
        }
        if (sub == "follow" && (args.size() != 4 || util::trim_ascii(args[2]).empty() ||
            (args[3] != "on" && args[3] != "off"))) {
            fprintf(stderr, "usage: AutoHub --cli emulators follow <emulator> <on|off>\n");
            return 2;
        }
        if (sub == "check-update" && (args.size() != 3 || util::trim_ascii(args[2]).empty() ||
            args[2].rfind("--", 0) == 0)) {
            fprintf(stderr, "usage: AutoHub --cli emulators check-update <emulator>\n");
            return 2;
        }
        if (sub == "perf" && (args.size() != 5 || util::trim_ascii(args[2]).empty() ||
            util::trim_ascii(args[3]).empty() || util::trim_ascii(args[4]).empty() ||
            args[2].rfind("--", 0) == 0 || args[3].rfind("--", 0) == 0 || args[4].rfind("--", 0) == 0)) {
            fprintf(stderr, "usage: AutoHub --cli emulators perf <emulator> <cpu_cores> <ram_mb>\n");
            return 2;
        }
        if ((sub == "freeze" || sub == "unfreeze") && (args.size() != 3 ||
            util::trim_ascii(args[2]).empty() || args[2].rfind("--", 0) == 0)) {
            fprintf(stderr, "usage: AutoHub --cli emulators %s <emulator>\n", sub.c_str());
            return 2;
        }
        if (sub == "migrate" && (args.size() != 3 || util::trim_ascii(args[2]).empty() ||
            (args[2] != "--all" && args[2].rfind("--", 0) == 0))) {
            fprintf(stderr, "usage: AutoHub --cli emulators migrate <emulator|--all>\n");
            return 2;
        }
    }
    // Emulator administration must not start the scheduler or provision executors.
    Hub hub(config, cmd != "emulators");
    if (cmd != "emulators") hub.ensure_default_executors();

    auto execs = hub.executors();
    auto resolve = [&](const std::string& key) -> std::string {
        if (key.empty() || key == "auto") {
            // 只有一个执行器时可直接省略
            return execs.size() == 1 ? execs[0].id : std::string();
        }
        auto exact = std::find_if(execs.begin(), execs.end(), [&](const ExecutorEntry& e) { return e.id == key; });
        if (exact != execs.end()) return exact->id;
        auto it = std::find_if(execs.begin(), execs.end(), [&](const ExecutorEntry& e) {
            return e.kind == key
                || e.id.rfind(key, 0) == 0
                || (!e.label.empty() && e.label.find(key) != std::string::npos);
        });
        return it != execs.end() ? it->id : std::string();
    };
    auto show_status = [&](const std::string& id) {
        mj::Value st = hub.executor_status(id, 0.0);
        mj::Value ctrl = st.has("controller") ? st["controller"] : mj::Value::object();
        printf("exec=%s kind=%s conn=%s run=%s version=%s tasks=%lld\n", id.c_str(),
               st.get_str("kind", "?").c_str(), st.get_str("conn", "unknown").c_str(),
               st.get_str("run", "-").c_str(), st.get_str("version", "-").c_str(),
               (long long)st.get_int("task_count", 0));
        std::string err = st.get_str("last_error", "");
        if (!err.empty()) printf("  last_error=%s\n", err.c_str());
        std::string le = st.get_str("error", "");
        if (!le.empty()) printf("  load_error=%s\n", le.c_str());
        std::string fl = st.get_str("fw_log", "");
        if (!fl.empty()) printf("  fw_log=%s\n", fl.c_str());
        if (ctrl.is_object()) {
            printf("  ctrl mode=%s screencap=%lld mouse=%lld keyboard=%lld touch=%s"
                   " adb=%s addr=%s config=%s uuid=%s\n",
                   ctrl.get_str("mode", "-").c_str(),
                   (long long)ctrl.get_int("screencap_method", 0),
                   (long long)ctrl.get_int("mouse_method", 0),
                   (long long)ctrl.get_int("keyboard_method", 0),
                   ctrl.get_str("touch_mode", "-").c_str(),
                   ctrl.get_str("adb_path", "-").c_str(),
                   ctrl.get_str("address", "-").c_str(),
                   ctrl.get_str("config", "-").c_str(),
                   st.get_str("uuid", "-").c_str());
        }
    };
    auto print_events = [&](int n, const std::string& id) {
        auto evs = hub.recent_events(n, id);
        for (auto& e : evs) {
            std::string line = mj::Value::dump(e->to_json());
            if (line.size() > 400) line = line.substr(0, 400) + "...";
            printf("%s\n", line.c_str());
        }
        printf("events=%zu\n", evs.size());
    };

    // 核心更新：自动更新链路的命令行入口（便于脚本化实测）
    if (cmd == "core-pull") {
        // 直接按 URL 拉取核心（离线回归/镜像测试入口）：core-pull <kind> <url> <release_tag> [sha256]
        if (args.size() < 4) {
            printf("usage: AutoHub --cli core-pull <kind> <url> <release_tag> [sha256] [version]\n");
            return 2;
        }
        const std::string kind = args[1];
        if (kind != "maa" && kind != "maaend" && kind != "src") {
            printf("PULL_FAILED unknown kind=%s\n", kind.c_str());
            return 2;
        }
        const std::string url = args[2], tag = args[3];
        const std::string sha = args.size() > 4 ? args[4] : "";
        const std::string ver_hint = args.size() > 5 ? args[5] : "";
        std::string state = util::data_sub("state");
        util::ensure_dir(state);
        SettingsStore ss(state);
        AppSettings st = ss.get();
        std::atomic<int> prog{ 0 };
        std::string stage, installed;
        bool unchanged = false;
        std::string id = CoreManager::pull_core(kind, url, "", &prog, &stage, &st, tag,
                                                /*set_default=*/true, sha, &installed,
                                                &unchanged, nullptr, ver_hint);
        if (id.empty()) {
            printf("PULL_FAILED stage=%s\n", stage.c_str());
            return 1;
        }
        CoreManager cm2(state, CoreManager::default_cores_root());
        CoreInfo c;
        cm2.get(id, c);
        printf("PULLED id=%s version=%s tag=%s unchanged=%d is_default=%d path=%s\n",
               c.id.c_str(), c.version.c_str(), c.release_tag.c_str(),
               (int)unchanged, (int)c.is_default, c.path.c_str());
        return 0;
    }

    if (cmd == "core-check" || cmd == "core-update") {
        std::string kind = args.size() > 1 ? args[1] : "maaend";
        std::string state = util::data_sub("state");
        util::ensure_dir(state);
        CoreManager cm(state, CoreManager::default_cores_root());
        CoreInfo cur = cm.default_core(kind);
        SettingsStore ss(state);
        AppSettings st = ss.get();
        printf("CURRENT kind=%s id=%s version=%s tag=%s\n", kind.c_str(), cur.id.c_str(),
               cur.version.c_str(), cur.release_tag.c_str());
        UpdateInfo ui = CoreManager::check_update(kind, cur.version, cur.release_tag, &st);
        if (!ui.ok) {
            printf("CHECK_FAILED %s\n", ui.error.c_str());
            return 1;
        }
        printf("CHECK source=%s latest=%s latest_tag=%s has_update=%d tag_mismatch=%d"
               " asset=%s size=%lld sha=%s\n",
               ui.source_name.c_str(), ui.latest.c_str(), ui.latest_tag.c_str(),
               (int)ui.has_update, (int)ui.tag_mismatch, ui.asset_name.c_str(),
               (long long)ui.asset_size, ui.asset_sha256.c_str());
        if (cmd == "core-check") return 0;
        if (!ui.has_update) { printf("ALREADY_LATEST\n"); return 0; }
        if (ui.download_url.empty()) { printf("NO_DOWNLOAD_URL\n"); return 1; }
        std::atomic<int> prog{ 0 };
        std::string stage, installed;
        bool unchanged = false;
        std::string id = CoreManager::pull_core(kind, ui.download_url, "", &prog, &stage, &st,
                                                ui.latest_tag, /*set_default=*/true,
                                                ui.asset_sha256, &installed, &unchanged, nullptr,
                                                ui.latest);
        if (id.empty()) {
            printf("UPDATE_FAILED stage=%s\n", stage.c_str());
            return 1;
        }
        // pull_core 内部另建 CoreManager 写盘，这里要重新加载才能读到新核心
        CoreManager cm2(state, CoreManager::default_cores_root());
        CoreInfo c;
        cm2.get(id, c);
        printf("UPDATED id=%s version=%s tag=%s unchanged=%d is_default=%d\n",
               c.id.c_str(), c.version.c_str(), c.release_tag.c_str(),
               (int)unchanged, (int)c.is_default);
        return 0;
    }

    if (cmd == "emulators") {
        std::string sub = cli_arg(args, 1, "status");
        auto has_flag = [&](const std::string& f) {
            return std::find(args.begin() + 1, args.end(), f) != args.end();
        };
        auto& em = hub.emulators();

        if (sub == "build-base") {
            std::string err;
            if (!hub.build_clean_game_base(args[2], err)) {
                fprintf(stderr, "BUILD_BASE_FAILED %s\n", err.c_str());
                return 1;
            }
            printf("BASE_READY id=%s\n", em.default_base_id(args[2]).c_str());
            return 0;
        }
        if (sub == "deploy") {
            std::string err;
            if (!em.deploy(err)) { fprintf(stderr, "DEPLOY_FAILED %s\n", err.c_str()); return 1; }
            printf("DEPLOYED\n");
            return 0;
        }
        if (sub == "create") {
            EmulatorInstance inst;
            std::string err;
            if (!em.create(args[2], args[3], inst, err)) {
                fprintf(stderr, "CREATE_FAILED %s\n", err.c_str());
                return 1;
            }
            printf("CREATED id=%s game=%s\n", inst.id.c_str(), inst.game.c_str());
            return 0;
        }
        if (sub == "status" || sub == "list") {
            em.refresh_status();
            EmulatorRuntimeStatus rt = em.runtime_status();
            auto list = em.list();
            const bool show_all = has_flag("--all");
            if (!show_all) {
                list.erase(std::remove_if(list.begin(), list.end(), [](const EmulatorInstance& inst) {
                    return inst.is_base || inst.frozen;
                }), list.end());
            }
            if (has_flag("--json")) {
                mj::Value out = mj::Value::object();
                out.set("runtime", rt.to_json());
                mj::Value arr = mj::Value::array();
                for (const auto& inst : list) arr.push(inst.to_json());
                out.set("instances", std::move(arr));
                printf("%s\n", mj::Value::dump_pretty(out).c_str());
                return 0;
            }
            printf("RUNTIME root=%s adb_ready=%d core_ready=%d mode=mumu-core\n",
                   rt.root.c_str(), (int)rt.adb_ready, (int)rt.core_ready);
            for (const auto& inst : list) {
                printf("%s\t%s\tstate=%s\tadb=%s\tonline=%d\tindex=%d\tgame=%s\tgpu=%s\t%dx%d%s\n",
                       inst.id.c_str(), inst.name.c_str(), inst.state.c_str(),
                       inst.adb_serial().c_str(), (int)inst.adb_online, inst.index,
                       inst.game.empty() ? "-" : inst.game.c_str(),
                       inst.gpu.empty() ? "auto" : inst.gpu.c_str(), inst.width, inst.height,
                       (show_all && (inst.is_base || inst.frozen)) ? "\tfrozen=1" : "");
            }
            printf("instances=%zu\n", list.size());
            return 0;
        }
        if (sub == "gpus") {
            const auto gpus = hub::gpu_info::devices(true);
            if (has_flag("--json")) {
                mj::Value arr = mj::Value::array();
                for (const auto& gpu : gpus) arr.push(gpu.to_json());
                printf("%s\n", mj::Value::dump_pretty(arr).c_str());
                return 0;
            }
            for (size_t i = 0; i < gpus.size(); ++i) {
                printf("%zu\t%s\t%s\tvendor=0x%04x\tdevice=0x%04x\n", i, gpus[i].name.c_str(),
                       gpus[i].type_label().c_str(), gpus[i].vendor_id, gpus[i].device_id);
            }
            printf("gpus=%zu\n", gpus.size());
            return gpus.empty() ? 1 : 0;
        }
        if (sub == "gpu") {
            std::string key = cli_arg(args, 2);
            EmulatorInstance inst;
            if (!em.find_by_key(key, inst)) {
                printf("emulator not found: %s\n", key.c_str());
                return 1;
            }
            std::string err;
            if (!em.set_gpu(inst.id, args[3], err)) {
                fprintf(stderr, "GPU_FAILED %s\n", err.c_str());
                return 1;
            }
            em.get(inst.id, inst);
            printf("GPU_SET id=%s gpu=%s\n", inst.id.c_str(), inst.gpu.empty() ? "auto" : inst.gpu.c_str());
            return 0;
        }
        if (sub == "perf") {
            std::string key = cli_arg(args, 2);
            EmulatorInstance inst;
            if (!em.find_by_key(key, inst)) {
                printf("emulator not found: %s\n", key.c_str());
                return 1;
            }
            int cpu = 0, ram = 0;
            try {
                size_t used_cpu = 0, used_ram = 0;
                cpu = std::stoi(args[3], &used_cpu);
                ram = std::stoi(args[4], &used_ram);
                if (used_cpu != args[3].size() || used_ram != args[4].size()) throw std::invalid_argument("trailing");
            } catch (...) {
                fprintf(stderr, "usage: AutoHub --cli emulators perf <emulator> <cpu_cores> <ram_mb>\n");
                return 2;
            }
            std::string err;
            if (!em.set_performance(inst.id, cpu, ram, err)) {
                fprintf(stderr, "PERF_FAILED %s\n", err.c_str());
                return 1;
            }
            em.get(inst.id, inst);
            printf("PERF_SET id=%s cpu=%d ram_mb=%d\n", inst.id.c_str(), inst.cpu_cores, inst.ram_mb);
            return 0;
        }
        if (sub == "follow") {
            std::string key = cli_arg(args, 2);
            EmulatorInstance inst;
            if (!em.find_by_key(key, inst)) {
                printf("emulator not found: %s\n", key.c_str());
                return 1;
            }
            std::string err;
            const bool enabled = args[3] == "on";
            if (!hub.set_emulator_follow_executor(inst.id, enabled, err)) {
                fprintf(stderr, "FOLLOW_FAILED %s\n", err.c_str());
                return 1;
            }
            em.get(inst.id, inst);
            printf("FOLLOW_SET id=%s follow=%d\n", inst.id.c_str(), (int)inst.follow_executor);
            return 0;
        }
        if (sub == "check-update") {
            std::string key = cli_arg(args, 2);
            EmulatorInstance inst;
            if (!em.find_by_key(key, inst)) {
                printf("emulator not found: %s\n", key.c_str());
                return 1;
            }
            std::string err;
            if (!hub.ensure_emulator_game_latest(inst.id, err)) {
                fprintf(stderr, "GAME_UPDATE_FAILED %s\n", err.c_str());
                return 1;
            }
            em.get(inst.id, inst);
            em.refresh_status();
            printf("GAME_READY id=%s game=%s sig=%s\n", inst.id.c_str(), inst.game.c_str(),
                   inst.game_sig.c_str());
            return 0;
        }
        if (sub == "start" || sub == "restart") {
            std::string key = cli_arg(args, 2);
            EmulatorInstance inst;
            if (!em.find_by_key(key, inst)) {
                printf("emulator not found: %s\n", key.c_str());
                return 1;
            }
            std::string err;
            const int wait_s = cli_flag_int(args, "--wait", 120);
            const int timeout = wait_s > 0 ? wait_s : 120;
            const bool ok = sub == "restart" ? em.restart(inst.id, err, timeout)
                                               : em.start(inst.id, err, timeout);
            if (!ok) { fprintf(stderr, "START_FAILED %s\n", err.c_str()); return 1; }
            em.get(inst.id, inst);
            printf("STARTED id=%s state=%s adb=%s online=%d index=%d\n",
                   inst.id.c_str(), inst.state.c_str(), inst.adb_serial().c_str(),
                   (int)inst.adb_online, inst.index);
            return 0;
        }
        if (sub == "open") {
            std::string key = cli_arg(args, 2);
            EmulatorInstance inst;
            if (!em.find_by_key(key, inst)) {
                printf("emulator not found: %s\n", key.c_str());
                return 1;
            }
            std::string message, err;
            if (!em.launch_game(inst.id, message, err)) {
                fprintf(stderr, "OPEN_FAILED %s\n", err.c_str());
                return 1;
            }
            printf("OPENING %s\n", message.c_str());
            const int wait_s = cli_flag_int(args, "--wait", 90);
            const ULONGLONG deadline = GetTickCount64() + (ULONGLONG)(std::max)(wait_s, 1) * 1000ULL;
            while (GetTickCount64() < deadline) {
                em.poll_launches();
                if (std::string notice = em.take_launch_notice(); !notice.empty()) {
                    printf("LAUNCH_NOTICE %s\n", notice.c_str());
                    if (notice.find("失败") != std::string::npos) return 1;
                    if (notice.find("游戏已启动") != std::string::npos) return 0;
                }
                Sleep(500);
            }
            printf("OPEN_TIMEOUT\n");
            return 1;
        }
        if (sub == "migrate") {
            const std::string key = cli_arg(args, 2);
            if (key == "--all") {
                std::vector<std::string> ids;
                for (const auto& inst : em.list())
                    if (!inst.is_base && !inst.frozen && inst.base_image_id.empty()) ids.push_back(inst.id);
                int done = 0;
                for (const auto& id : ids) {
                    std::string err;
                    if (!em.migrate_to_diff(id, err)) {
                        fprintf(stderr, "MIGRATE_FAILED %s: %s\n", id.c_str(), err.c_str());
                        return 1;
                    }
                    ++done;
                    printf("MIGRATED id=%s\n", id.c_str());
                }
                printf("MIGRATED_ALL count=%d\n", done);
                return 0;
            }
            EmulatorInstance inst;
            if (!em.find_by_key(key, inst)) {
                printf("emulator not found: %s\n", key.c_str());
                return 1;
            }
            std::string err;
            if (!em.migrate_to_diff(inst.id, err)) {
                fprintf(stderr, "MIGRATE_FAILED %s\n", err.c_str());
                return 1;
            }
            printf("MIGRATED id=%s\n", inst.id.c_str());
            return 0;
        }
        if (sub == "freeze" || sub == "unfreeze") {
            std::string key = cli_arg(args, 2);
            EmulatorInstance inst;
            if (!em.find_by_key(key, inst)) {
                printf("emulator not found: %s\n", key.c_str());
                return 1;
            }
            std::string err;
            if (sub == "freeze") {
                if (!em.freeze(inst.id, err)) {
                    fprintf(stderr, "FREEZE_FAILED %s\n", err.c_str());
                    return 1;
                }
                std::string berr;
                hub.set_emulator_binding(inst.id, "", berr);
                em.get(inst.id, inst);
                printf("FROZEN id=%s name=%s\n", inst.id.c_str(), inst.name.c_str());
            } else {
                if (!em.unfreeze(inst.id, err)) {
                    fprintf(stderr, "UNFREEZE_FAILED %s\n", err.c_str());
                    return 1;
                }
                em.get(inst.id, inst);
                printf("UNFROZEN id=%s name=%s\n", inst.id.c_str(), inst.name.c_str());
            }
            return 0;
        }
        if (sub == "stop") {
            std::string key = cli_arg(args, 2);
            EmulatorInstance inst;
            if (!em.find_by_key(key, inst)) {
                printf("emulator not found: %s\n", key.c_str());
                return 1;
            }
            std::string err;
            if (!em.stop(inst.id, err)) { printf("STOP_FAILED %s\n", err.c_str()); return 1; }
            em.get(inst.id, inst);
            printf("STOPPED id=%s state=%s\n", inst.id.c_str(), inst.state.c_str());
            return 0;
        }
        if (sub == "delete") {
            std::string err;
            if (!hub.remove_emulator(args[2], err)) {
                fprintf(stderr, "DELETE_FAILED %s\n", err.c_str());
                return 1;
            }
            printf("DELETED id=%s\n", args[2].c_str());
            return 0;
        }
        if (sub == "install-apk") {
            std::string key = cli_arg(args, 2);
            std::string apk = cli_arg(args, 3);
            EmulatorInstance inst;
            if (!em.find_by_key(key, inst)) {
                printf("emulator not found: %s\n", key.c_str());
                return 1;
            }
            std::string err;
            if (!em.install_apk(inst.id, apk, err)) {
                printf("APK_FAILED %s\n", err.c_str());
                return 1;
            }
            printf("APK_OK id=%s\n", inst.id.c_str());
            return 0;
        }
        if (sub == "bind") {
            std::string eid = resolve(cli_arg(args, 2));
            if (eid.empty()) { printf("executor not found: %s\n", cli_arg(args, 2).c_str()); return 1; }
            std::string emu_key = cli_arg(args, 3);
            std::string emu_id;
            if (emu_key != "none" && emu_key != "-") {
                EmulatorInstance inst;
                if (!em.find_by_key(emu_key, inst)) {
                    printf("emulator not found: %s\n", emu_key.c_str());
                    return 1;
                }
                emu_id = inst.id;
            }
            mj::Value patch = mj::Value::object();
            patch.set("emulator_id", emu_id);
            std::string err;
            if (!hub.update_executor(eid, patch, mj::Value::object(), err)) {
                fprintf(stderr, "BIND_FAILED %s\n", err.c_str());
                return 1;
            }
            printf("BOUND exec=%s emulator=%s\n", eid.c_str(), emu_id.empty() ? "none" : emu_id.c_str());
            return 0;
        }
        printf("unknown emulators subcommand: %s\n", sub.c_str());
        return 2;
    }

    hub.start_all();   // 拉起 worker + discover + load（并行，无窗口）

    if (cmd == "ping") { printf("CLI OK\n"); return 0; }

    if (cmd == "devices") {
        for (auto& e : execs) show_status(e.id);
        return 0;
    }
    if (cmd == "tasks") {
        std::string id = resolve(cli_arg(args, 1));
        if (id.empty()) { printf("executor not found: %s\n", cli_arg(args, 1).c_str()); return 1; }
        hub.refresh_catalogs();
        mj::Value cat = hub.executor_catalog(id, 0.0);
        if (cat.is_array()) {
            // --json 把整份 catalog 吐出来（含 entry 与 params 的 option 规格），
            // 无头测试靠它核对 #33 的 entry 映射和 #34/#35 的 option 类型
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--json") { printf("%s\n", mj::Value::dump(cat).c_str()); return 0; }
            }
            // 第三列给 entry（post 给核心的 pipeline 节点），无头测试靠它核对映射是否断链
            for (auto& t : cat.items()) printf("%s\t%s\t%s\n", t.get_str("name", "?").c_str(),
                                                t.get_str("description", "").c_str(),
                                                t.get_str("entry", "").c_str());
            printf("tasks=%zu\n", cat.items().size());
        }
        return 0;
    }
    if (cmd == "presets") {
        std::string id = resolve(cli_arg(args, 1));
        if (id.empty()) { printf("executor not found: %s\n", cli_arg(args, 1).c_str()); return 1; }
        hub.refresh_catalogs();
        mj::Value ps = hub.executor_task_presets(id, 0.0);
        for (size_t i = 2; i < args.size(); ++i) {
            if (args[i] == "--json") {
                printf("%s\n", mj::Value::dump(ps).c_str());
                return 0;
            }
        }
        if (!ps.is_array()) ps = mj::Value::array();
        for (auto& p : ps.items()) {
            const mj::Value* ts = p.find("tasks");
            size_t total = (ts && ts->is_array()) ? ts->items().size() : 0;
            size_t enabled = 0;
            if (ts && ts->is_array())
                for (auto& t : ts->items()) if (t.get_bool("enabled", true)) ++enabled;
            printf("%s\t%s\t%zu/%zu enabled\t%s\n",
                   p.get_str("name", "").c_str(), p.get_str("label", "").c_str(),
                   enabled, total, p.get_str("description", "").c_str());
        }
        printf("presets=%zu\n", ps.is_array() ? ps.items().size() : 0);
        return 0;
    }
    if (cmd == "get-connect") {
        std::string id = resolve(cli_arg(args, 1));
        for (auto& e : execs) {
            if (!id.empty() && e.id != id) continue;
            printf("%s\t%s\n", e.id.c_str(), mj::Value::dump(e.config.has("connect")
                   ? e.config["connect"] : mj::Value::object()).c_str());
        }
        return 0;
    }
    if (cmd == "set-connect") {
        std::string id = resolve(cli_arg(args, 1));
        if (id.empty()) { printf("executor not found\n"); return 1; }
        std::string raw = cli_read_blob(cli_arg(args, 2, "{}"));
        mj::Value patch;
        if (!mj::try_parse(raw, patch) || !patch.is_object()) {
            printf("bad json: %s\n", raw.c_str()); return 1;
        }
        if (!hub.update_executor_connect(id, patch)) { printf("set failed\n"); return 1; }
        auto execs2 = hub.executors();
        auto it = std::find_if(execs2.begin(), execs2.end(), [&](const ExecutorEntry& e) { return e.id == id; });
        if (it != execs2.end()) {
            printf("%s\t%s\n", it->id.c_str(),
                   mj::Value::dump(it->config.has("connect") ? it->config["connect"] : mj::Value::object()).c_str());
        }
        return 0;
    }
    if (cmd == "accounts") {
        for (auto& a : hub.accounts().list()) {
            printf("%s\t%s\t%s\tenabled=%s\ts=%s\tid=%s\n", a.id.c_str(), a.game.c_str(),
                   a.label.c_str(), a.enabled ? "1" : "0", a.server.c_str(), a.identifier.c_str());
        }
        return 0;
    }
    if (cmd == "add-account") {
        std::string game = cli_arg(args, 1, "maa");
        std::string label = cli_arg(args, 2, game);
        std::string ident = cli_arg(args, 3, "");
        std::string match = cli_arg(args, 4, game == "maa" ? "" : "LastFourDigits");
        std::string server = cli_arg(args, 5, "Official");
        std::string notes = cli_arg(args, 6, "");
        if (ident.empty()) { printf("identifier required\n"); return 1; }
        Account a = hub.accounts().add(label, game, ident, match, server, notes);
        printf("added %s\n", a.id.c_str());
        return 0;
    }
    if (cmd == "use-account") {
        std::string game = cli_arg(args, 1, "maa");
        std::string id = cli_arg(args, 2, "");
        printf("set_active=%s\n", hub.accounts().set_active(game, id) ? "1" : "0");
        return 0;
    }
    if (cmd == "link") {
        std::string id = resolve(cli_arg(args, 1));
        mj::Value patch = mj::Value::object();
        patch.set("account_id", cli_arg(args, 2, ""));
        if (id.empty() || !hub.update_executor(id, patch)) { printf("link failed\n"); return 1; }
        printf("linked %s\n", id.c_str());
        return 0;
    }

    if (cmd == "research") {
        std::string stage = cli_arg(args, 1, "");
        std::string ops = cli_arg(args, 2, "");
        if (stage.empty()) {
            printf("usage: AutoHub --cli research <stage> [operators_csv]\n");
            return 1;
        }
        AppSettings st = hub.settings().get();
        stage_research::ResearchOutput out = stage_research::run(stage, ops, st, "{}");
        mj::Value saved = mj::Value::object();
        saved.set("stage", out.stage);
        saved.set("mode", out.mode);
        saved.set("ok", out.ok);
        saved.set("error", out.error);
        saved.set("model", out.model);
        saved.set("operators_csv", ops);
        saved.set("fetched_at", out.fetched_at);
        saved.set("report", out.report);
        if (!out.ok && !out.llm_raw.empty()) saved.set("raw", out.llm_raw);
        util::write_file(util::data_sub("state") + "\\stage-research.json", mj::Value::dump_pretty(saved));
        if (!out.ok) {
            printf("RESEARCH_FAILED %s\n", out.error.c_str());
            return 1;
        }
        printf("%s\n", mj::Value::dump_pretty(out.report).c_str());
        return 0;
    }

    if (cmd == "import") {
        // 用法：--cli import <kind:auto|maa|maaend> <file-or-install-dir>
        // 无 GUI 的导入入口；CLI 模式没有内存任务列表，task_lists 可直接落盘
        // 注意：放在公共 id 解析之前 —— import 不需要预先存在执行器
        std::string kind_hint = cli_arg(args, 1, "auto");
        std::string file = cli_arg(args, 2);
        if (file.empty()) {
            printf("usage: AutoHub --cli import <kind:auto|maa|maaend> <file-or-install-dir>\n");
            return 2;
        }
        mj::Value rep = import_config::import_from_path(file, hub, kind_hint);
        hub.flush_task_params();   // 批量写入绕过 800ms 节流，防 CLI 退出丢尾
        std::string msg = import_config::report_message(rep);
        printf("%s\n", msg.c_str());
        printf("report=%s\n", mj::Value::dump_pretty(rep).c_str());

        // CLI 口径：task_lists 直接写 state/task-lists.json（与 GUI 保存格式一致）
        if (auto* tl = rep.find("task_lists"); tl && tl->is_object() && !tl->members().empty()) {
            std::string state_dir = util::data_sub("state");
            util::ensure_dir(state_dir);
            std::string tl_path = state_dir + "\\task-lists.json";
            mj::Value disk;
            std::string old;
            if (util::read_file(tl_path, old) && !old.empty()) mj::try_parse(old, disk);
            for (auto& kv : tl->members()) {
                std::set<std::string> merged;
                if (auto* cur = disk.find(kv.first); cur && cur->is_array()) {
                    for (auto& x : cur->items()) if (x.is_string()) merged.insert(x.as_string());
                }
                for (auto& x : kv.second.items()) if (x.is_string()) merged.insert(x.as_string());
                mj::Value arr = mj::Value::array();
                for (auto& s : merged) arr.push(s);
                disk[kv.first] = arr;
            }
            if (util::write_file(tl_path, mj::Value::dump_pretty(disk))) {
                printf("task-lists=%s\n", tl_path.c_str());
            }
        }

        // schedules：合并进 state/schedules.json（按 exec_id+source 去重，保留 last_run_date）
        if (auto* sch = rep.find("schedules"); sch && sch->is_array() && !sch->items().empty()) {
            hub.merge_schedules(*sch);
            printf("schedules-merged=%zu state=%s\\state\\schedules.json\n",
                   sch->items().size(), util::exe_dir().c_str());
        }
        return rep.find("errors") && !rep.find("errors")->items().empty() ? 1 : 0;
    }

    // 调度命令（放在公共 id 解析之前——不针对单个执行器）
    if (cmd == "sched-list") {
        mj::Value snap = hub.schedules_display_snapshot();
        auto* entries = snap.find("entries");
        if (!entries || !entries->is_array()) { printf("schedules=0\n"); return 0; }
        printf("schedules=%zu\n", entries->items().size());
        for (auto& e : entries->items()) {
            if (e.get_bool("smart_agent", false)) {
                double na = 0;
                if (auto* p = e.find("smart_next_at"); p && p->is_number()) na = p->as_double(0);
                printf("%s\t%s\t%s\tenabled=%s\tsmart_agent\tdue=%d\treason=%s\tnext_at=%.0f\tnext_reason=%s\tlast=%s\n",
                       e.get_str("exec_id", "?").c_str(), e.get_str("kind", "?").c_str(),
                       e.get_str("label", "").c_str(),
                       e.get_bool("enabled", false) ? "1" : "0",
                       e.get_bool("smart_due", false) ? 1 : 0,
                       e.get_str("smart_reason", "").c_str(), na,
                       e.get_str("smart_next_reason", "").c_str(),
                       e.get_str("last_run_date", "").c_str());
                continue;
            }
            // 统一模型：两种 kind 都有 weekdays + times（normalize 保证）
            std::string days;
            if (auto* w = e.find("weekdays"); w && w->is_array())
                for (auto& d : w->items()) {
                    if (!days.empty()) days += ",";
                    days += std::to_string(d.as_int(-1));
                }
            std::string ts;
            if (auto* t = e.find("times"); t && t->is_array())
                for (auto& x : t->items()) {
                    if (!ts.empty()) ts += ",";
                    ts += x.as_string();
                }
            if (ts.empty()) {
                char buf[8];
                snprintf(buf, sizeof(buf), "%02d:%02d", (int)e.get_int("hour", -1),
                         (int)e.get_int("min", -1));
                ts = buf;
            }
            std::string when = "wd=[" + days + "] times=[" + ts + "]";
            if (e.get_bool("force_start", false)) when += " force";
            printf("%s\t%s\t%s\tenabled=%s\t%s\tlast=%s\n",
                   e.get_str("exec_id", "?").c_str(), e.get_str("kind", "?").c_str(),
                   e.get_str("label", "").c_str(),
                   e.get_bool("enabled", false) ? "1" : "0", when.c_str(),
                   e.get_str("last_run_date", "").c_str());
        }
        return 0;
    }
    if (cmd == "sched-tasks") {
        std::string target = cli_arg(args, 1);
        if (target.empty()) { printf("executor required\n"); return 1; }
        auto resolved = resolve(target);
        if (resolved.empty()) { printf("executor not found: %s\n", target.c_str()); return 1; }
        auto tasks = hub.schedule_tasks_for(resolved);
        printf("exec=%s tasks=%zu\n", resolved.c_str(), tasks.size());
        for (const auto& t : tasks) printf("  %s\n", t.c_str());
        return 0;
    }
    if (cmd == "sched-eval") {
        // 只读评估智能代理条目（隔离测试/排障用；不触发执行）
        mj::Value snap = hub.schedules_display_snapshot();
        auto* entries = snap.find("entries");
        if (!entries || !entries->is_array()) { printf("smart_entries=0\n"); return 0; }
        int n = 0;
        for (auto& e : entries->items()) {
            if (!e.get_bool("smart_agent", false)) continue;
            mj::Value out = mj::Value::object();
            for (auto* k : { "id", "exec_id", "kind", "label", "enabled",
                             "smart_due", "smart_reason", "smart_trigger",
                             "smart_next_at", "smart_next_reason", "smart_summary",
                             "smart_sanity_current", "smart_sanity_projected",
                             "smart_sanity_max", "smart_full_at", "smart_tasks_empty" }) {
                if (auto* p = e.find(k)) out.set(k, *p);
            }
            printf("%s\n", mj::Value::dump(out).c_str());
            ++n;
        }
        printf("smart_entries=%d\n", n);
        return 0;
    }
    if (cmd == "sched-run") {
        // 手动触发一条：--cli sched-run <schedule_id|exec_id> [source]；
        // 参数是条目 id 时精确匹配；否则按 exec_id（+可选 source）取第一条。
        // 统一走 run_schedule_now（含 close_game_after / force_start 语义），异步派发。
        std::string target = cli_arg(args, 1);
        std::string source = cli_arg(args, 2);
        mj::Value snap = hub.schedules_snapshot();
        auto* entries = snap.find("entries");
        if (!entries || !entries->is_array()) { printf("no schedules\n"); return 1; }
        std::string sid;
        for (auto& e : entries->items()) {
            if (!e.get_str("id", "").empty() && e.get_str("id", "") == target) { sid = target; break; }
            if (e.get_str("exec_id", "") == target
                && (source.empty() || e.get_str("source", "") == source)) {
                sid = e.get_str("id", "");
                break;
            }
        }
        if (sid.empty()) { printf("schedule not found: %s\n", target.c_str()); return 1; }
        if (!hub.run_schedule_now(sid)) {
            printf("sched-run failed (executor busy or empty task list)\n");
            return 1;
        }
        printf("sched-run dispatched id=%s\n", sid.c_str());
        return 0;
    }
    if (cmd == "sched-tick") {
        // 手动跑一次调度扫描（不等待 10s tick）；返回触发的条数
        int fired = hub.scheduler_tick();
        printf("sched-tick fired=%d\n", fired);
        return 0;
    }
    if (cmd == "serve") {
        // 常驻：调度器线程已在 Hub 构造时启动；这里只是不让进程退出。
        // Ctrl+C 或关机时 Hub 析构会 stopping_ + 回收调度线程。
        printf("serve: scheduler running (10s tick). Ctrl+C to exit.\n");
        fflush(stdout);
        while (true) Sleep(3600000);
    }

    std::string id = resolve(cli_arg(args, 1));
    if (id.empty()) { printf("executor not found: %s\n", cli_arg(args, 1).c_str()); return 1; }

    if (cmd == "connect") {
        bool ok = hub.connect_executor(id);
        printf("connect=%s\n", ok ? "1" : "0");
        show_status(id);
        if (!ok) {
            // 连接失败时把整份状态吐出来：load 失败原因分散在 available/error/fw_log 里
            std::string raw = mj::Value::dump(hub.executor_status(id, 5.0));
            if (raw.size() > 900) raw = raw.substr(0, 900);
            printf("  state=%s\n", raw.c_str());
        }
        return ok ? 0 : 1;
    }
    if (cmd == "disconnect") {
        hub.disconnect_executor(id);
        show_status(id);
        return 0;
    }
    if (cmd == "stop") {
        bool ok = hub.stop_executor(id);
        printf("stop=%s\n", ok ? "1" : "0");
        show_status(id);
        return 0;
    }
    if (cmd == "events") {
        // 上面已把 args[1] 当执行器解析过，条数只能取 args[2]
        int n = atoi(cli_arg(args, 2, "50").c_str());
        print_events(n > 0 ? n : 50, id);
        return 0;
    }
    if (cmd == "override") {
        // 只映射不执行：打印 {"entry":...,"override":{...}}。
        // 任务名给 "*" 时按 catalog 顺序全量输出（每行 "任务名<TAB>json"），
        // 本地没有游戏窗口也能把 MaaEnd 全部任务的 entry 映射与 override 构造过一遍。
        std::string task = cli_arg(args, 2);
        if (task.empty()) { printf("task name required\n"); return 1; }
        std::string raw = cli_read_blob(cli_arg(args, 3, "{}"));
        mj::Value params;
        if (!mj::try_parse(raw, params) || !params.is_object()) {
            printf("invalid task parameters\n");
            return 1;
        }
        if (task != "*") {
            mj::Value plan = hub.probe_override(id, task, params);
            if (!plan.is_object() || !plan.has("entry")) {
                printf("override-unsupported exec=%s task=%s\n", id.c_str(), task.c_str());
                return 1;
            }
            printf("%s\n", mj::Value::dump(plan).c_str());
            return 0;
        }
        hub.refresh_catalogs();
        mj::Value cat = hub.executor_catalog(id, 0.0);
        for (auto& t : cat.items()) {
            std::string n = t.get_str("name", "");
            mj::Value one = mj::Value::object();
            const mj::Value* u = params.is_object() ? params.find(n) : nullptr;
            if (u) one = *u;
            mj::Value plan = hub.probe_override(id, n, one);
            printf("%s\t%s\n", n.c_str(), mj::Value::dump(plan).c_str());
        }
        return 0;
    }
    if (cmd == "run") {
        std::string task = cli_arg(args, 2);
        if (task.empty()) { printf("task name required\n"); return 1; }
        std::string raw = cli_read_blob(cli_arg(args, 3, "{}"));
        mj::Value params;
        if (!mj::try_parse(raw, params) || !params.is_object()) {
            printf("invalid task parameters\n");
            return 1;
        }
        int timeout = cli_flag_int(args, "--timeout", 3600);
        if (!hub.connect_executor(id)) {
            printf("connect-failed\n");
            show_status(id);
            return 1;
        }
        double t0 = util::now_sec();
        int64_t tid = hub.run_on_executor(id, task, params);
        if (tid <= 0) {
            printf("run-rejected task=%s\n", task.c_str());
            show_status(id);
            return 1;
        }
        printf("started task=%s id=%lld\n", task.c_str(), (long long)tid);
        int idle_rounds = 0;
        std::string run_state = "running";
        while (util::now_sec() - t0 < timeout) {
            Sleep(1000);
            mj::Value st = hub.executor_status(id, 0.0);
            run_state = st.get_str("run", "unknown");
            if (run_state == "unknown") { printf("worker status missing\n"); return 1; }
            if (run_state != "running") { if (++idle_rounds >= 2) break; }
            else idle_rounds = 0;
        }
        double el = util::now_sec() - t0;
        mj::Value st = hub.executor_status(id, 0.0);
        std::string err = st.get_str("last_error", "");
        printf("finished task=%s state=%s elapsed=%.0fs%s\n", task.c_str(), run_state.c_str(), el,
               err.empty() ? "" : (" error=" + err).c_str());
        if (run_state == "running" || run_state == "stopping" || idle_rounds < 2) {
            hub.stop_executor(id);
            printf("task-timeout task=%s\n", task.c_str());
            return 1;
        }
        return run_state == "idle" && st.get_str("run", "unknown") == "idle" ? 0 : 1;
    }
    if (cmd == "seq") {
        // 外层 :475 已把 args[1] 解析进 id 并做了非空检查；args 至此未被写，
        // 重复 resolve 是同义反复，直接复用外层 id（行为逐字节不变）
        std::string list = cli_arg(args, 2);
        std::vector<std::string> tasks;
        size_t pos = 0;
        while (pos <= list.size()) {
            size_t comma = list.find(',', pos);
            std::string t = list.substr(pos, comma == std::string::npos
                                            ? std::string::npos : comma - pos);
            while (!t.empty() && (t.front() == ' ' || t.front() == '\t')) t.erase(t.begin());
            while (!t.empty() && (t.back() == ' ' || t.back() == '\t' || t.back() == '\r')) t.pop_back();
            if (!t.empty()) tasks.push_back(t);
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
        if (tasks.empty()) { printf("task list required\n"); return 1; }
        int timeout = cli_flag_int(args, "--timeout", 5400);
        printf("seq exec=%s tasks=%zu\n", id.c_str(), tasks.size());
        for (size_t k = 0; k < tasks.size(); ++k) printf("  %zu. %s\n", k + 1, tasks[k].c_str());
        fflush(stdout);
        std::string result;
        std::atomic<bool> finished{ false };
        std::thread worker([&] { result = hub.run_task_sequence(id, tasks); finished = true; });
        double t0 = util::now_sec();
        double last_print = 0;
        while (!finished && util::now_sec() - t0 < timeout) {
            Sleep(2000);
            if (util::now_sec() - t0 - last_print < 10) continue;
            last_print = util::now_sec() - t0;
            mj::Value st = hub.executor_status(id, 0.0);
            printf("t=%.0fs run=%s task=%s conn=%s%s\n", util::now_sec() - t0,
                   st.get_str("run", "-").c_str(), hub.running_task_of(id).c_str(),
                   st.get_str("conn", "?").c_str(),
                   st.get_str("last_error", "").empty() ? "" : " ERR");
            fflush(stdout);
        }
        bool timed_out = !finished;
        if (timed_out) {
            hub.stop_execution();
            hub.stop_executor(id);
        }
        worker.join();
        double el = util::now_sec() - t0;
        if (timed_out) {
            printf("TIMEOUT after %ds\n", timeout);
            result = "timeout";
        }
        printf("SEQ %s elapsed=%.0fs", result.c_str(), el);
        if (result != "done") {
            // 计划里的 error 是失败瞬间抓的，节点级细节要再拉一次 status 才补得上
            mj::Value ls = hub.executor_status(id, 5.0);
            std::string le = ls.get_str("last_error", "");
            if (le.size() > 600) le = le.substr(0, 600);
            if (!le.empty()) printf(" live_err=%s", le.c_str());
            mj::Value ps = hub.plans(1);
            if (ps.is_array() && !ps.items().empty()) {
                std::string pe = ps.items().back().get_str("error", "");
                if (pe.size() > 300) pe = pe.substr(0, 300);
                if (!pe.empty()) printf(" error=%s", pe.c_str());
            }
        }
        printf("\n");
        print_events(200, id);
        return result == "done" ? 0 : 1;
    }
    printf("unknown cli cmd: %s\n", cmd.c_str());
    return 2;
}

static void attach_parent_console_if_needed() {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (out == nullptr || out == INVALID_HANDLE_VALUE || GetFileType(out) == FILE_TYPE_UNKNOWN) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            FILE* f = nullptr;
            freopen_s(&f, "CONOUT$", "w", stdout);
            freopen_s(&f, "CONOUT$", "w", stderr);
        }
    }
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, nullptr, _IONBF, 0);
}

static bool read_preview_json(const std::string& dir, const char* name, mj::Value& out) {
    const auto path = util::utf8_to_wide(dir + "\\" + name);
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const auto err = GetLastError();
        return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    bool ok = GetFileInformationByHandle(file, &info) && !info.nFileSizeHigh &&
        info.nFileSizeLow <= 16 * 1024 * 1024 &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
    std::string bytes;
    char buffer[4096];
    while (ok) {
        DWORD n = 0;
        ok = ReadFile(file, buffer, sizeof(buffer), &n, nullptr) && bytes.size() + n <= info.nFileSizeLow;
        if (!ok || n == 0) break;
        bytes.append(buffer, n);
    }
    CloseHandle(file);
    return ok && mj::try_parse(bytes, out) && out.is_object();
}

static int run_sanity_preview_cli(const std::vector<std::string>& args) {
    if (args.size() > 2) {
        fprintf(stderr, "usage: AutoHub --cli sched-sanity-preview [schedule_id]\n");
        return 2;
    }
    const auto base = util::exe_dir();
    if (base.empty()) return 2;
    const auto root = util::registered_data_path(base);
    const auto dir = root + "\\state";
    util::check_data_dir(util::utf8_to_wide(root), true);
    if (util::ordinary_dir(util::utf8_to_wide(root))) util::check_data_dir(util::utf8_to_wide(dir), true);
    mj::Value schedules, executors, lists, checks, state, emulators;
    const std::pair<const char*, mj::Value*> files[] = {
        {"schedules.json", &schedules}, {"executors.json", &executors},
        {"task-lists.json", &lists}, {"task-checks.json", &checks}, {"smart-agent.json", &state},
        {"emulators.json", &emulators},
    };
    for (const auto& file : files) {
        if (!read_preview_json(dir, file.first, *file.second)) {
            fprintf(stderr, "sched-sanity-preview: cannot read %s\n", file.first);
            return 2;
        }
    }
    const auto* entries = schedules.find("entries");
    const auto* execs = executors.find("executors");
    const auto* instances = emulators.find("emulators");
    if ((!schedules.is_null() && (!entries || !entries->is_array())) ||
        (!executors.is_null() && (!execs || !execs->is_array()))) {
        fprintf(stderr, "sched-sanity-preview: invalid schedule or executor registry\n");
        return 2;
    }

    SYSTEMTIME now{};
    GetLocalTime(&now);
    const double now_ts = util::now_sec();
    auto rows = mj::Value::array();
    if (entries) for (const auto& entry : entries->items()) {
        if (!entry.get_bool("smart_agent", false)) continue;
        const auto id = entry.get_str("id", "");
        if (args.size() == 2 && args[1] != id) continue;
        const auto exec_id = entry.get_str("exec_id", "");
        ExecutorEntry ex;
        if (execs && !exec_id.empty()) for (const auto& row : execs->items()) {
            if (row.get_str("id", "") != exec_id) continue;
            ex = ExecutorEntry::from_json(row);
            break;
        }
        if (!ex.id.empty() && ex.kind == "maaend") {
            const bool managed = instances && instances->is_array() && !ex.emulator_id.empty() &&
                std::any_of(instances->items().begin(), instances->items().end(), [&](const auto& instance) {
                    return instance.get_str("id", "") == ex.emulator_id;
                });
            Hub::set_saved_maaend_close_mode(ex, managed);
        }
        const auto tasks = Hub::resolve_schedule_queue(exec_id, ex.kind, &lists, checks);
        auto result = Hub::smart_snapshot_fields(entry, ex.id.empty() ? nullptr : &ex,
            tasks, state, now, now_ts, false, false);
        if (const auto* preview = result.find("sanity_preview")) {
            auto row = *preview;
            row.set("id", id);
            row.set("exec_id", exec_id);
            row.set("kind", result.get_str("kind", ""));
            rows.push(std::move(row));
        }
    }
    if (args.size() == 2 && rows.items().empty()) {
        fprintf(stderr, "sched-sanity-preview: no matching MAA or MaaEnd smart schedule\n");
        return 1;
    }
    auto out = mj::Value::object();
    out.set("read_only", true);
    out.set("evaluated_at", now_ts);
    out.set("entries", std::move(rows));
    printf("%s\n", mj::Value::dump(out).c_str());
    return 0;
}

int main() {
    // Keep mainCRTStartup, but do not use the CRT’s ANSI argv. Decode the
    // original Windows arguments once, then own the UTF-8 strings until exit.
    int argc = 0;
    std::vector<std::string> argv;
    {
        std::unique_ptr<LPWSTR, decltype(&LocalFree)> wide(
            CommandLineToArgvW(GetCommandLineW(), &argc), &LocalFree);
        if (!wide) {
            fprintf(stderr, "Failed to parse Windows command line\n");
            return 2;
        }
        argv.reserve(argc);
        for (int i = 0; i < argc; ++i) argv.push_back(util::wide_to_utf8(wide.get()[i]));
    }
    std::set_terminate([] {
        crash_log("std::terminate (uncaught exception)");
        abort();
    });
    if (argc >= 2 && argv[1] == "--mumu-display") {
        if (argc != 6) return 2;
        const std::string idx = argv[3], parent = argv[4];
        if (idx.empty() || idx.size() > 3 || parent.empty() || parent.size() > 10 ||
            (idx + parent).find_first_not_of("0123456789") != std::string::npos) return 2;
        return serve_mumu_display(argv[2], atoi(argv[3].c_str()), strtoul(argv[4].c_str(), nullptr, 10), argv[5]);
    }
    // GDI+ 是 GUI/离屏渲染才需要的依赖：以前在入口无条件 Startup 且从不 Shutdown，
    // --worker/--cli/--core-version 纯控制台进程也跟着加载 gdiplus（r24 修）。
    bool gdiplus_ready = false;

    setvbuf(stdout, nullptr, _IONBF, 0);

    std::string config_path;
    bool check_only = false;
    bool self_test = false;
    bool startup_bench = false;
    bool offscreen = false;
    bool show_add_task = false;
    bool show_preset = false;     // --show-preset：离屏渲染 MaaEnd 官方预设替换浮层
    std::string apply_preset;     // --apply-preset <name>：直接应用官方预设（隔离测试/回归用）
    bool show_advanced = false;
    bool show_ctx_menu = false;
    bool show_new_exec = false;
    bool show_core_download = false;
    bool show_emulator_config = false;
    bool emu_config_ready = false;
    bool emu_config_building = false;
bool show_new_emu = false;   // --show-new-emu：离屏渲染「新建自托管模拟器」浮层
bool show_edit_sched = false; // --show-edit-sched：离屏渲染定时编辑浮层
bool edit_sched_smart = false; // --smart-sched：配合 --show-edit-sched 选中智能代理
bool show_sched_detail = false; // --show-sched-detail：离屏渲染执行器全部定时详情
bool show_sched_batch = false;  // --show-sched-batch：离屏渲染定时批量编辑浮层
std::string open_preview_id; // --emu-preview <id>：启动后直接打开该实例的画面预览（联调 scrcpy 用）
    std::string ctx_menu_task;
    bool dump_render = false;
    bool settings_dump = false;
    std::string dump_render_path;
    std::string dump_page;
    std::string dump_task;
    std::string dump_exec;
    bool resize_bench = false;    // --resize-bench [steps] [page] [task]：离屏缩放绘制基准
    int resize_steps = 48;
    int resize_logs = 600;
    int dump_w = 0, dump_h = 0;   // --dump-size WxH：覆盖离屏画布客户区尺寸
    bool dump_update_demo = false; // --dump-update-demo：注入假更新结果核对面板排版
    bool cli_mode = false;
    int terminal_mode = 0;
    std::vector<std::string> cli_args;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--check") check_only = true;
        else if (a == "--settings-dump") settings_dump = true;
        else if (a == "--self-test") self_test = true;
        else if (a == "--startup-bench") startup_bench = true;
        else if (a == "--offscreen") offscreen = true;
        else if (a == "--show-add-task") show_add_task = true;
        else if (a == "--show-preset") show_preset = true;
        else if (a == "--apply-preset" && i + 1 < argc) apply_preset = argv[++i];
        else if (a == "--advanced") show_advanced = true;
        else if (a == "--show-new-exec") show_new_exec = true;
        else if (a == "--show-core-download") show_core_download = true;
        else if (a == "--show-emulator-config") show_emulator_config = true;
        else if (a == "--show-emulator-config-ready") { show_emulator_config = true; emu_config_ready = true; }
        else if (a == "--show-emulator-config-building") { show_emulator_config = true; emu_config_building = true; }
        else if (a == "--show-new-emu") show_new_emu = true;
        else if (a == "--show-edit-sched") show_edit_sched = true;
        else if (a == "--smart-sched") edit_sched_smart = true;
        else if (a == "--show-sched-detail") show_sched_detail = true;
        else if (a == "--show-sched-batch") show_sched_batch = true;
                        else if (a == "--emu-preview" && i + 1 < argc) open_preview_id = argv[++i];
        else if (a == "--show-ctx-menu" && i + 1 < argc) {
            show_ctx_menu = true;
            ctx_menu_task = argv[++i];
        }
        else if (a == "--dump-render" && i + 1 < argc) {
            dump_render = true;
            dump_render_path = argv[++i];
            if (i + 1 < argc && argv[i + 1][0] != '-') dump_page = argv[++i];
            if (i + 1 < argc && argv[i + 1][0] != '-') dump_task = argv[++i];
        }
        else if (a == "--dump-size" && i + 1 < argc) {
            sscanf(argv[++i].c_str(), "%dx%d", &dump_w, &dump_h);
        }
        else if (a == "--dump-exec" && i + 1 < argc) {
            dump_exec = argv[++i];
        }
        else if (a == "--dump-update-demo") {
            dump_update_demo = true;   // 注入一条假更新结果，核对「更新检查」面板排版
        }
        else if (a == "--resize-bench") {
            resize_bench = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                int n = atoi(argv[++i].c_str());
                if (n > 0) resize_steps = n;
            }
            if (i + 1 < argc && argv[i + 1][0] != '-') dump_page = argv[++i];
            if (i + 1 < argc && argv[i + 1][0] != '-') dump_task = argv[++i];
        }
        else if (a == "--resize-logs" && i + 1 < argc) {
            resize_logs = atoi(argv[++i].c_str());
        }
        else if (a == "--cli") {
            if (i + 1 < argc && argv[i + 1] == "sched-sanity-preview") {
                attach_parent_console_if_needed();
                if (i != 1) {
                    fprintf(stderr, "sched-sanity-preview: use --cli sched-sanity-preview [schedule_id] without preceding options\n");
                    return 2;
                }
                try {
                    return run_sanity_preview_cli({argv.begin() + i + 1, argv.end()});
                } catch (...) {
                    fprintf(stderr, "sched-sanity-preview: could not evaluate saved state\n");
                    return 2;
                }
            }
            for (int j = i + 1; j < argc; ++j) cli_args.emplace_back(argv[j]);
            cli_mode = true;
            i = argc;
        }
        else if (a == "--config" && i + 1 < argc) config_path = argv[++i];
        else if (a == "--port" && i + 1 < argc) ++i;   // 兼容旧参数：仅吞掉端口值（GUI 模式忽略）
        else if ((a == "--core-version" || a == "--import-core" || a == "--worker") && i + 2 < argc) {
            // Defer side effects until a trailing top-level preview command has been ruled out.
            if (!terminal_mode) terminal_mode = i;
            i += 2;
        }
    }
    if (terminal_mode) {
        int i = terminal_mode;
        const auto& a = argv[i];
        if (a == "--core-version") {
            attach_parent_console_if_needed();
            return core_version_mode(argv[i + 1], argv[i + 2]);
        } else if (a == "--import-core") {
            attach_parent_console_if_needed();
            // 一次性迁移：把系统已有安装复制进 AutoHub 内部 cores 目录
            std::string kind = argv[++i];
            std::string path = argv[++i];
            std::string state = util::data_sub("state");
            util::ensure_dir(state);
            CoreManager cm(state, CoreManager::default_cores_root());
            std::string id = cm.import_core(kind, path);
            if (id.empty()) {
                printf("IMPORT FAILED: %s 不是有效的 %s 核心目录\n",
                       path.c_str(), kind.c_str());
                return 1;
            }
            CoreInfo info;
            cm.get(id, info);
            printf("IMPORTED %s -> %s (version=%s)\n",
                   path.c_str(), info.path.c_str(), info.version.c_str());
            return 0;
        } else {
            std::string kind = argv[++i];
            std::string cfg_arg = argv[++i];
            std::string cfg;
            if (cfg_arg == "--stdin-cfg") {
                if (!std::getline(std::cin, cfg)) {
                    fprintf(stderr, "[worker] failed to read config json from stdin\n");
                    printf("{\"error\":\"missing worker config on stdin\"}\n");
                    return 2;
                }
                if (!cfg.empty() && cfg.back() == '\r') cfg.pop_back();
            } else {
                cfg = util::base64_decode(cfg_arg);
            }
            mj::Value cfgv;
            if (!mj::try_parse(cfg, cfgv)) {
                fprintf(stderr, "[worker] bad config json: %s\n", cfg.c_str());
                printf("{\"error\":\"bad worker config json\"}\n");
                return 2;
            }
            return worker_main(kind, cfgv);
        }
    }

    if (cli_mode || check_only || self_test || startup_bench || settings_dump || dump_render || resize_bench) {
        attach_parent_console_if_needed();
    }

    mj::Value config = load_config(config_path);

    if (cli_mode) {
        util::trace("cli begin cmd=" + (cli_args.empty() ? std::string() : cli_args[0]));
        int rc = run_cli(cli_args, config);
        util::trace("cli end rc=" + std::to_string(rc));
        return rc;
    }

    // ---------------- 启动性能基准（纯无头，不创建窗口） ----------------
    if (startup_bench) {
        double t0 = util::now_sec();
        Hub hub(config);
        hub.ensure_default_executors();
        mj::Value fast = hub.snapshot_fast();     // 首帧：只读持久化
        double t1 = util::now_sec();
        hub.start_all();                          // 并行拉起 worker + 加载核心
        double t2 = util::now_sec();
        hub.refresh_catalogs();
        mj::Value full = hub.snapshot();          // 完整快照
        double t3 = util::now_sec();
        int n_exec = 0;
        if (auto* e = fast.find("executors"); e && e->is_array()) {
            n_exec = (int)e->items().size();
        }
        printf("[startup] first_paint=%.0fms start_all=%.0fms full_ready=%.0fms executors=%d\n",
               (t1 - t0) * 1000, (t2 - t1) * 1000, (t3 - t0) * 1000, n_exec);
        (void)full;
        double fp = (t1 - t0) * 1000;
        printf(fp < 200 ? "BENCH PASS\n" : "BENCH FAIL\n");
        return fp < 200 ? 0 : 1;
    }

    // ---------------- 离屏渲染转储（无可见窗口，输出 PNG 供验证） ----------------
    if (dump_render) {
        // r24：GDI+ 只在需要画图的模式里初始化（纯控制台路径不加载 gdiplus）
        Gdiplus::GdiplusStartupInput gpsi;
        ULONG_PTR gdiplus_token = 0;
        Gdiplus::GdiplusStartup(&gdiplus_token, &gpsi, nullptr);
        gdiplus_ready = true;
        // 进程内直接构造窗口对象但不创建 HWND：调用其页面绘制到内存 DC。
        // 需要 app_window 暴露一个纯渲染入口，这里通过 offscreen 窗口 + 内存 DC 完成。
        HINSTANCE hInst = GetModuleHandleW(nullptr);
        const std::string page_arg = dump_page.empty() ? "executor" : dump_page;
        const bool schedule_only = page_arg == "schedules" && apply_preset.empty() && open_preview_id.empty();
        AutoHubWindow win(hInst, config, /*offscreen=*/true, /*no_backend=*/schedule_only);
        if (dump_w > 0 && dump_h > 0) win.debug_set_client_size(dump_w, dump_h);
        if (!win.create()) {
            Gdiplus::GdiplusShutdown(gdiplus_token);   // r24：早退路径也配对关闭
            printf("DUMP FAILED: create\n");
            return 1;
        }
        std::string page = page_arg;
        // 等待**所有**执行器的核心加载与目录刷新完成（否则任务列表为空）
        for (int i = 0; !schedule_only && i < 120; ++i) {
            Sleep(100);
            bool all_ready = true;
            for (auto& e : win.debug_executors()) {
                mj::Value cat = win.debug_catalog(e.id, /*ttl=*/0);
                if (!(cat.is_array() && !cat.items().empty())) { all_ready = false; break; }
            }
            if (all_ready) break;
        }
        win.debug_refresh_snapshot();   // 强制拉一次完整快照（含 catalog）
        if (dump_update_demo) {
            UpdateInfo ui;
            ui.ok = true;
            ui.kind = "maaend";
            ui.current = "v5.15.0-beta.1";
            ui.current_tag = "";
            ui.latest = "v3.0.0";
            ui.latest_tag = "v3.0.0";
            ui.source_name = "GitHub";
            ui.has_update = true;
            ui.tag_mismatch = true;
            ui.asset_name = "MaaEnd-win-x86_64-v3.0.0.zip";
            ui.asset_size = 315946882LL;
            ui.asset_sha256 = "sha256:36cd998fadd361ed82a3917a5b618674c192ae7ca02a2174136fc1f69313ce4d";
            ui.download_url = "https://example.invalid/core.zip";
            win.debug_set_update_info(ui);
        }
        if (!apply_preset.empty()) win.debug_apply_end_preset(apply_preset);
        if (page == "planner-attr") { page = "planner"; win.debug_set_prts_sub(1); }
        else if (page == "planner-stage") { page = "planner"; win.debug_set_prts_sub(2); }
        if (!dump_exec.empty() && !dump_task.empty()) win.debug_select_task(dump_task, dump_exec);
        else if (!dump_task.empty()) win.debug_select_task(dump_task);
        else if (!dump_exec.empty()) win.debug_select_exec(dump_exec);
        if (show_advanced) win.debug_show_advanced();
        if (show_add_task) win.debug_open_add_task();
        if (show_preset) win.debug_open_end_preset();
        if (show_ctx_menu) win.debug_open_ctx_menu(ctx_menu_task);
        if (show_new_exec) win.debug_open_new_exec();
        if (show_core_download) win.debug_open_core_download();
        if (show_emulator_config) {
            win.debug_open_emulator_config();
            if (emu_config_ready) win.debug_force_emulator_config_ready();
            if (emu_config_building) win.debug_emulator_config_building();
        }
        if (show_new_emu) win.debug_open_new_emu();
        if (show_edit_sched) win.debug_open_edit_schedule(edit_sched_smart);
        if (show_sched_batch) win.debug_open_sched_batch_edit();
        else if (show_sched_detail) win.debug_open_sched_detail();
        if (!open_preview_id.empty()) win.debug_open_emu_preview(open_preview_id);
        Sleep(200);   // 等面板切换过渡（PANEL_ANIM_MS=140）落定，否则截到滑入中途
        win.render_to_file(page, dump_render_path);
        Gdiplus::GdiplusShutdown(gdiplus_token);
        return 0;
    }

    // ---------------- 离屏缩放基准（不显示窗口、不抢焦点） ----------------
    if (resize_bench) {
        Gdiplus::GdiplusStartupInput gpsi;
        ULONG_PTR gdiplus_token = 0;
        Gdiplus::GdiplusStartup(&gdiplus_token, &gpsi, nullptr);
        HINSTANCE hInst = GetModuleHandleW(nullptr);
        AutoHubWindow win(hInst, config, /*offscreen=*/true, /*no_backend=*/true);
        if (dump_w > 0 && dump_h > 0) win.debug_set_client_size(dump_w, dump_h);
        if (!win.create()) {
            Gdiplus::GdiplusShutdown(gdiplus_token);
            printf("RESIZE BENCH FAILED: create\n");
            return 1;
        }
        win.debug_set_page(dump_page.empty() ? "executor" : dump_page);
        win.debug_refresh_snapshot_fast();
        std::string exec = dump_exec;
        if (exec.empty()) {
            auto ids = win.debug_executors();
            if (!ids.empty()) exec = ids[0].id;
        }
        if (!dump_task.empty()) win.debug_select_task(dump_task, exec);
        else if (!exec.empty()) win.debug_select_exec(exec);
        if (resize_logs > 0) win.debug_seed_logs(resize_logs);
        std::string result = win.debug_resize_bench(resize_steps);
        printf("%s\n", result.c_str());
        Gdiplus::GdiplusShutdown(gdiplus_token);
        return 0;
    }

    // ---------------- 干跑自检（控制台） ----------------
    if (settings_dump) {
        // 加载 settings.json -> 规范化输出（验证 from_json/to_json 往返）
        std::string sdir = util::data_sub("state");
        hub::SettingsStore store(sdir);
        hub::AppSettings st = store.get();
        printf("%s\n", mj::Value::dump_pretty(st.to_json()).c_str());
        return 0;
    }

    if (check_only) {
        Hub hub(config);
        printf("== AutoHub 自检 ==\n");
        hub.ensure_default_executors();
        hub.start_all();
        hub.refresh_catalogs();
        auto execs = hub.executors();
        printf("执行器数量: %zu\n", execs.size());
        bool all_ver_ok = true;
        for (auto& e : execs) {
            mj::Value st = hub.executor_status(e.id);
            std::string ver = st.get_str("version", "");
            std::string err = st.get_str("last_error", "");
            int64_t tasks = st.get_int("task_count", 0);
            printf("  [%s] %s: version=%s tasks=%lld conn=%s %s\n",
                   e.kind.c_str(), e.label.c_str(), ver.empty() ? "-" : ver.c_str(),
                   (long long)tasks, st.get_str("conn", "unknown").c_str(),
                   err.empty() ? "" : ("err=" + err).c_str());
            if (ver.empty()) all_ver_ok = false;
        }
        bool ok = !execs.empty() && all_ver_ok;
        printf(ok ? "ALL OK\n" : "CHECK FAILED\n");
        return ok ? 0 : 1;
    }

    // ---------------- 自检模式（无窗口，验证核心功能） ----------------
    if (self_test) {
        int fails = 0;
        auto check = [&](const char* name, bool cond, const std::string& extra = "") {
            printf("  [%s] %s%s\n", cond ? "OK" : "FAIL", name,
                   extra.empty() ? "" : (" — " + extra).c_str());
            if (!cond) ++fails;
        };

        printf("== AutoHub 自检（无窗口） ==\n");

        // 1. 设置读写
        SettingsStore ss(util::data_sub("state"));
        ss.update([](AppSettings& s) {
            s.proxy_mode = "socks5";
            s.proxy_host = "127.0.0.1";
            s.proxy_port = 7890;
            s.mirrorchyan_cdk = "TESTCDK";
        });
        AppSettings got = ss.get();
        check("设置保存/读取", got.proxy_mode == "socks5" && got.proxy_port == 7890
                                && got.mirrorchyan_cdk == "TESTCDK",
              got.proxy_mode + " " + std::to_string(got.proxy_port));
        check("SOCKS5 代理串", got.winhttp_proxy() == L"socks=127.0.0.1:7890",
              util::wide_to_utf8(got.winhttp_proxy()));
        ss.update([](AppSettings& s) {
            s.proxy_mode = "http";
            s.proxy_host = "127.0.0.1";
            s.proxy_port = 7890;
        });
        check("HTTP 代理串", ss.get().winhttp_proxy() == L"http=127.0.0.1:7890");
        ss.update([](AppSettings& s) {
            s.proxy_mode = "none";
            s.proxy_host.clear();
            s.proxy_port = 0;
            s.mirrorchyan_cdk.clear();
        });

        // 2. Hub + 执行器
        Hub hub(config);
        hub.ensure_default_executors();
        hub.start_all();
        auto execs = hub.executors();
        check("默认执行器创建", !execs.empty(), std::to_string(execs.size()) + " 个");
        bool all_loaded = std::all_of(execs.begin(), execs.end(), [&](const ExecutorEntry& e) {
            return !hub.executor_status(e.id).get_str("version", "").empty();
        });
        check("全部执行器加载核心", all_loaded);

        // 3. catalog 缓存命中（第二次调用应明显更快）
        if (!execs.empty()) {
            std::string id = execs[0].id;
            double t0 = util::now_sec();
            mj::Value c1 = hub.executor_catalog(id, 0);   // 强制刷新
            double t1 = util::now_sec();
            mj::Value c2 = hub.executor_catalog(id, 30);  // 命中缓存
            double t2 = util::now_sec();
            check("catalog 缓存命中", (t2 - t1) < (t1 - t0) + 0.05,
                  "fresh=" + std::to_string((int)((t1 - t0) * 1000)) + "ms cached="
                  + std::to_string((int)((t2 - t1) * 1000)) + "ms");
            check("catalog 非空", c1.is_array() && !c1.items().empty(),
                  std::to_string(c1.items().size()) + " tasks");
        }

        // 4. 账号（自检直接跑在真实 state 上，不能假设列表为空）
        Account acc;
        Account made = hub.accounts().add("自检账号", execs.empty() ? "maa" : execs[0].kind,
                           "1234", "LastFourDigits", "Official", "");
        check("账号创建", !made.id.empty() && hub.accounts().get(made.id, acc)
                           && acc.identifier == "1234");
        hub.accounts().mark_run(made.id);
        hub.accounts().mark_daily_done(made.id);
        check("账号状态更新",
              hub.accounts().get(made.id, acc)
              && acc.total_runs >= 1 && !acc.daily_done_date.empty());
        check("账号删除", hub.accounts().remove(made.id) && !hub.accounts().get(made.id, acc));

        // 4b. 执行器增/改/删（曾因持 mtx_ 时递归加锁写文件直接把进程带走）
        ExecutorEntry tmp;
        std::string tmp_id = hub.create_executor(execs.empty() ? "maa" : execs[0].kind, "自检执行器");
        mj::Value link_patch = mj::Value::object();
        link_patch.set("account_id", made.id);
        check("执行器创建", !tmp_id.empty());
        check("执行器关联账号", !tmp_id.empty() && hub.update_executor(tmp_id, link_patch)
                                && hub.get_executor(tmp_id, tmp) && tmp.account_id == made.id);
        check("执行器删除", !tmp_id.empty() && hub.remove_executor(tmp_id)
                                && !hub.get_executor(tmp_id, tmp));

        // 4c. 定时与执行器绑定：失效 exec_id 按 label / source 安装标签 / 同类唯一 重绑
        {
            ExecutorEntry a; a.id = "exec-aaa"; a.kind = "maa"; a.label = "MAA 默认实例"; a.enabled = true;
            ExecutorEntry b; b.id = "exec-bbb"; b.kind = "maa"; b.label = "MAA Default @MaaAssistantArknights_1"; b.enabled = true;
            ExecutorEntry c; c.id = "exec-ccc"; c.kind = "maaend"; c.label = "MaaEnd 默认实例"; c.enabled = true;
            std::vector<ExecutorEntry> ex{ a, b, c };
            auto mk = [](const std::string& id, const std::string& kind, const std::string& label, const std::string& src) {
                mj::Value v = mj::Value::object();
                v.set("id", id); v.set("exec_id", "exec-gone"); v.set("kind", kind);
                v.set("label", label); v.set("source", src);
                return v;
            };
            mj::Value e1 = mk("sched-1", "maa", "MAA 默认实例", "x:Timer.Timer1");
            bool ok1 = Hub::bind_schedule_entry_for_test(e1, ex) && e1.get_str("exec_id", "") == "exec-aaa";
            mj::Value e2 = mk("sched-2", "maa", "旧名字", "MaaAssistantArknights_1:Timer.Timer1");
            bool ok2 = Hub::bind_schedule_entry_for_test(e2, ex) && e2.get_str("exec_id", "") == "exec-bbb";
            mj::Value e3 = mk("sched-3", "maaend", "旧末地", "unknown:Timer.Timer1");
            bool ok3 = Hub::bind_schedule_entry_for_test(e3, ex) && e3.get_str("exec_id", "") == "exec-ccc";
            mj::Value e4 = mk("sched-4", "maa", "未知", "unknown:Timer.Timer2");
            bool ok4 = !Hub::bind_schedule_entry_for_test(e4, ex) && e4.get_str("exec_id", "") == "exec-gone";
            mj::Value e5 = mk("sched-5", "maa", "MAA 默认实例", "x:Timer.Timer3");
            e5.set("exec_id", "exec-bbb");
            bool ok5 = !Hub::bind_schedule_entry_for_test(e5, ex) && e5.get_str("exec_id", "") == "exec-bbb";
            check("定时绑定：同 kind+label", ok1, e1.get_str("exec_id", ""));
            check("定时绑定：source 安装标签", ok2, e2.get_str("exec_id", ""));
            check("定时绑定：同 kind 唯一执行器", ok3, e3.get_str("exec_id", ""));
            check("定时绑定：同类多候选保持未绑定", ok4, e4.get_str("exec_id", ""));
            check("定时绑定：已绑定不迁移", ok5, e5.get_str("exec_id", ""));
        }

        // 5. 快照性能（连续 20 次）
        double ts = util::now_sec();
        for (int i = 0; i < 20; ++i) { mj::Value s = hub.snapshot(); (void)s; }
        double per = (util::now_sec() - ts) / 20.0 * 1000.0;
        check("快照平均耗时 < 50ms", per < 50, std::to_string((int)per) + "ms");

        // 6. 规划器（启发式，未连接应只有 warnings）
        mj::Value plan = hub.propose_plan("自检目标", "heuristic");
        check("启发式规划", plan.get_str("planner", "") == "heuristic"
                            && plan.find("steps") != nullptr);
        check("计划历史记录", hub.plans(10).is_array()
                            && !hub.plans(10).items().empty());

        printf(fails == 0 ? "ALL OK\n" : "SELF-TEST FAILED (%d)\n", fails);
        return fails == 0 ? 0 : 1;
    }

    // ---------------- GUI 模式（原生窗口） ----------------
    // 启用 Per-Monitor V2 DPI 感知（高分屏清晰渲染，不再由系统位图拉伸）
    if (!offscreen) {
        using SetDpiCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        auto fn = u32 ? reinterpret_cast<SetDpiCtxFn>(
                            GetProcAddress(u32, "SetProcessDpiAwarenessContext"))
                      : nullptr;
        if (!fn || !fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
            SetProcessDPIAware();
        }
    }
    HANDLE single_mtx = nullptr;
    if (!offscreen) {
        std::wstring key = util::instance_key();
        std::wstring mtx_name = L"Local\\AutoHub_Instance_" + key;
        std::wstring msg_name = L"AutoHub_Activate_" + key;
        single_mtx = CreateMutexW(nullptr, FALSE, mtx_name.c_str());
        if (single_mtx && GetLastError() == ERROR_ALREADY_EXISTS) {
            UINT wm_act = RegisterWindowMessageW(msg_name.c_str());
            if (wm_act) {
                EnumWindows([](HWND hw, LPARAM lp) -> BOOL {
                    wchar_t cls[64] = {};
                    if (GetClassNameW(hw, cls, 64) > 0 && wcscmp(cls, L"AutoHubMainWindow") == 0) {
                        PostMessageW(hw, (UINT)lp, 0, 0);
                    }
                    return TRUE;
                }, (LPARAM)wm_act);
            }
            CloseHandle(single_mtx);
            return 0;
        }
    }

    // r24：GDI+ 只在实际要画图的分支初始化，退出前配对 Shutdown
    Gdiplus::GdiplusStartupInput gpsi;
    ULONG_PTR gdiplus_token = 0;
    Gdiplus::GdiplusStartup(&gdiplus_token, &gpsi, nullptr);
    gdiplus_ready = true;
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    AutoHubWindow win(hInst, config, offscreen);
    if (!win.create()) {
        if (single_mtx) CloseHandle(single_mtx);
        Gdiplus::GdiplusShutdown(gdiplus_token);
        MessageBoxW(nullptr, L"窗口创建失败", L"AutoHub", MB_ICONERROR);
        return 1;
    }
    if (!open_preview_id.empty()) win.debug_open_emu_preview(open_preview_id);   // 真窗口联调画面
    int rc = win.run();
    if (gdiplus_ready) Gdiplus::GdiplusShutdown(gdiplus_token);
    if (single_mtx) CloseHandle(single_mtx);
    return rc;
}