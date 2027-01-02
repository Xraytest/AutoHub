// AutoHub 原生窗口应用实现
#pragma comment(lib, "comdlg32.lib")   // GetOpenFileNameA（作业文件选择）
#pragma comment(lib, "ole32.lib")      // CoCreateInstance/CoTaskMemFree（导入路径选择）
#include "app_window.hpp"
#include "minigame_l10n.hpp"
#include "task_panels.hpp"
#include "stage_research.hpp"

#include <windowsx.h>
#include <commdlg.h>
#include <shobjidl.h>   // IFileDialog（导入安装路径选择）
#include <shellapi.h>   // r25：Shell_NotifyIcon（系统托盘注册）
#include <fstream>
#include <sstream>
#include <cmath>
#include <ctime>
#include <chrono>
#include <gdiplus.h>
#pragma comment(lib, "gdiplus.lib")   // 预览帧 PNG 解码

namespace hub {

using gui::Input;
using gui::CheckState;

#ifndef WM_COPYGLOBALDATA
#define WM_COPYGLOBALDATA 0x0049
#endif

static std::wstring mg_l10n_get(const std::string& key, const std::wstring& fallback = L"");
static std::wstring mg_fmt(std::wstring tmpl, const std::vector<std::wstring>& args);

static bool write_json_atomic(const std::string& path, const mj::Value& value) {
    const std::string tmp = path + ".tmp-" + util::random_hex(6);
    if (!util::write_file(tmp, mj::Value::dump_pretty(value))) return false;
    std::wstring from = util::utf8_to_wide(tmp);
    std::wstring to = util::utf8_to_wide(path);
    if (MoveFileExW(from.c_str(), to.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(from.c_str());
    return false;
}

static int copilot_type_from_json(const mj::Value& json) {
    std::string type = json.get_str("type", "");
    for (char& ch : type) ch = (char)tolower((unsigned char)ch);
    if (type == "sss" || type == "ssscopilot") return 1;
    if (type == "paradox" || type == "paradoxcopilot"
        || type == "paradoxsimulation" || type == "paradox simulation") return 2;
    return 0;
}

bool AutoHubWindow::read_copilot_metadata(const std::string& path, CopilotFileEntry& entry) {
    entry = {};
    entry.path = path;
    std::string raw;
    if (!util::file_exists(path) || !util::read_file(path, raw)) return false;
    mj::Value json;
    if (!mj::try_parse(raw, json) || !json.is_object()) return false;
    entry.cat = copilot_type_from_json(json) == 1 ? "sss"
               : copilot_type_from_json(json) == 2 ? "paradox" : "main";
    entry.metadata_valid = true;
    entry.minimum_required = json.get_str("minimum_required", "");
    entry.stage = json.get_str("stage_name", "");
    if (auto* doc = json.find("doc"); doc && doc->is_object()) {
        entry.title = doc->get_str("title", "");
        entry.details = doc->get_str("details", "");
    }
    if (entry.title.empty()) {
        size_t pos = path.find_last_of("\\/");
        entry.title = (pos == std::string::npos) ? path : path.substr(pos + 1);
    }
    if (auto* ops = json.find("opers"); ops && ops->is_array() && !ops->items().empty()) {
        std::string names;
        int count = (int)ops->items().size();
        for (int i = 0; i < count && i < 6; ++i) {
            std::string name = ops->items()[(size_t)i].get_str("name", "");
            if (name.empty()) continue;
            if (!names.empty()) names += ", ";
            names += name;
        }
        if (count > 6) names += " ...";
        entry.opers_summary = std::to_string(count) + " 名干员"
                            + (names.empty() ? "" : (": " + names));
    }
    return true;
}

static bool version_at_least(const std::string& current, const std::string& required) {
    auto parse = [](const std::string& input, std::vector<int>& parts, bool& prerelease) {
        std::string text = input;
        size_t first = text.find_first_of("0123456789");
        if (first == std::string::npos) return false;
        text = text.substr(first);
        parts.clear();
        prerelease = false;
        size_t pos = 0;
        while (pos < text.size()) {
            if (text[pos] == '-' || text[pos] == '+') {
                prerelease = text[pos] == '-';
                break;
            }
            if (text[pos] != '.') {
                size_t end = pos;
                while (end < text.size() && text[end] >= '0' && text[end] <= '9') ++end;
                if (end == pos) return false;
                try { parts.push_back(std::stoi(text.substr(pos, end - pos))); }
                catch (...) { return false; }
                pos = end;
            } else {
                ++pos;
            }
        }
        return !parts.empty() && parts.size() <= 8;
    };
    std::vector<int> cur, req;
    bool cur_pre = false, req_pre = false;
    if (!parse(current, cur, cur_pre) || !parse(required, req, req_pre)) return false;
    while (cur.size() < 4) cur.push_back(0);
    while (req.size() < 4) req.push_back(0);
    if (cur.size() != req.size()) {
        size_t count = (std::max)(cur.size(), req.size());
        cur.resize(count, 0);
        req.resize(count, 0);
    }
    for (size_t i = 0; i < cur.size(); ++i) {
        if (cur[i] != req[i]) return cur[i] > req[i];
    }
    return !cur_pre || req_pre;
}

static std::vector<mj::Value> add_builtin_maa_tasks(const std::string& kind,
                                                    std::vector<mj::Value> items) {
    if (kind != "maa") return items;
    struct Builtin { const char* name; const char* description; };
    static const Builtin extra[] = {
        { "OperProgress", "干员培养" },
        { "UserDataUpdate", "更新数据" },
        { "SwitchTheme", "更换主题" },
    };
    // 内置任务插在 CloseDown 之前，保持关游始终在目录末位。
    auto close_pos = std::find_if(items.begin(), items.end(), [](const mj::Value& t) {
        return t.get_str("name", "") == "CloseDown";
    });
    size_t insert_at = (size_t)(close_pos - items.begin());
    for (auto& b : extra) {
        bool found = false;
        for (auto& t : items) if (t.get_str("name", "") == b.name) { found = true; break; }
        if (found) continue;
        mj::Value t = mj::Value::object();
        t.set("name", mj::Value(b.name));
        t.set("description", mj::Value(b.description));
        t.set("params", mj::Value::array());
        items.insert(items.begin() + (ptrdiff_t)insert_at, std::move(t));
        ++insert_at;
    }
    return items;
}

// ＝＝终末地任务分类展示：按 core interface.json 的官方预置分组（顺序+中文标签）
// 仅用于「添加新任务」面板：把任务排成「分组标题行 + 任务行」；无官方分组数据时回退平铺。
struct TaskGroupRow {
    bool header = false;
    std::string group;     // 分组键（标题行用；"\x01other" = 未分组）
    std::wstring title;    // 分组显示名
    int count = 0;         // 组内任务数
    int idx = -1;          // 原列表下标（任务行）
};

template <class SpecFn>
static std::vector<TaskGroupRow> build_task_group_rows(
        const std::vector<int>& idxs, SpecFn spec, const std::vector<mj::Value>& groups,
        const std::set<std::string>& collapsed, bool hide_empty) {
    std::vector<TaskGroupRow> rows;
    if (groups.empty()) {
        for (int idx : idxs) rows.push_back(TaskGroupRow{ false, "", L"", 0, idx });
        return rows;
    }
    auto group_of = [&](int i) -> std::string {
        const mj::Value& s = spec(i);
        if (auto* g = s.find("group"); g && g->is_string()) return g->as_string();
        return "";
    };
    std::map<std::string, std::vector<int>> by_group;
    for (int idx : idxs) by_group[group_of(idx)].push_back(idx);
    std::set<std::string> known;
    auto emit = [&](const std::string& key, const std::wstring& title) {
        auto it = by_group.find(key);
        const int cnt = it == by_group.end() ? 0 : (int)it->second.size();
        if (cnt == 0 && hide_empty) return;
        rows.push_back(TaskGroupRow{ true, key, title, cnt, -1 });
        if (collapsed.count(key) || it == by_group.end()) return;
        for (int idx : it->second) rows.push_back(TaskGroupRow{ false, "", L"", 0, idx });
    };
    for (auto& g : groups) {
        const std::string key = g.get_str("name", "");
        if (key.empty() || !known.insert(key).second) continue;
        std::string lbl = g.get_str("label", "");
        emit(key, gui::widen(lbl.empty() ? key : lbl));
    }
    std::vector<int> rest;
    for (int idx : idxs)
        if (!known.count(group_of(idx))) rest.push_back(idx);
    if (!rest.empty()) {
        by_group["\x01other"] = rest;
        emit("\x01other", L"未分组");
    }
    return rows;
}

static void sync_auto_start_registry(bool enable) {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_SET_VALUE, &hk) != ERROR_SUCCESS) {
        return;
    }
    if (enable) {
        wchar_t exe[MAX_PATH] = {};
        DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            std::wstring val = std::wstring(L"\"") + exe + L"\"";
            RegSetValueExW(hk, L"AutoHub", 0, REG_SZ,
                           (const BYTE*)val.c_str(),
                           (DWORD)((val.size() + 1) * sizeof(wchar_t)));
        }
    } else {
        RegDeleteValueW(hk, L"AutoHub");
    }
    RegCloseKey(hk);
}

// 最小 CRC32（PNG 用）
static uint32_t crc32_calc(const uint8_t* d, size_t n) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        init = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) c = table[(c ^ d[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

AutoHubWindow::AutoHubWindow(HINSTANCE hInst, mj::Value config, bool offscreen, bool no_backend)
    : hInst_(hInst), config_(std::move(config)), offscreen_(offscreen), no_backend_(no_backend) {
    hub_ = std::make_unique<Hub>(config_, /*full_runtime=*/true, !no_backend_);
    load_task_list();
    load_task_checks();
    load_post_action();
    load_task_alias();
    load_task_order();
    // MAA 启动直接进入任务队列页（无欢迎页）。AutoHub 有执行器时同样
    // 自动选中第一个，让首屏即呈现与 MAA 一致的实例界面；
    // 若存在上次浏览记录，则恢复上次页面与选中执行器。
    {
        auto ids = hub_->executors();
        AppSettings st = hub_->settings().get();
        static const char* kValidPages[] = {
            "executor", "copilot", "toolbox", "schedules", "executors", "cores", "emulators", "planner", "events", "settings"
        };
        bool valid_page = false;
        for (const char* p : kValidPages) {
            if (st.last_page == p) { valid_page = true; break; }
        }
        page_ = valid_page ? st.last_page : "executor";
        if (!st.last_exec_id.empty()) {
            for (const auto& e : ids) {
                if (e.id == st.last_exec_id) { selected_exec_ = e.id; break; }
            }
        }
        if (selected_exec_.empty() && !ids.empty()) selected_exec_ = ids[0].id;
        last_saved_page_ = page_;
        last_saved_exec_ = selected_exec_;
    }
}

AutoHubWindow::~AutoHubWindow() {
    stop_emu_preview();
    save_nav_state();
    if (alive_) *alive_ = false;
    // 关键：不能无限期 join backend_。backend 线程可能正卡在 connect（最长 180s）
    // 或 pull_core（下载大文件）里，此时关窗口会整个 UI 无响应（表现为"死机"）。
    // 先置停止标志，最多等 1.5s；超时则 detach 让进程退出时自行收尾。
    running_ = false;
    if (backend_.joinable()) {
        // 用条件变量/等待方式不可靠，这里用有限等待后 detach
        HANDLE h = backend_.native_handle();
        if (WaitForSingleObject(h, 1500) != WAIT_OBJECT_0) {
            backend_.detach();
        } else {
            backend_.join();
        }
    }
}

bool AutoHubWindow::create() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &AutoHubWindow::wnd_proc;
    wc.hInstance = hInst_;
    wc.lpszClassName = L"AutoHubMainWindow";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    RegisterClassExW(&wc);

    // 官方 RootView Width=800 Height=600：执行器区保持 800 不变，左侧栏额外占 RAIL_W
    int w = 800 + RAIL_W, h = 600;
    int sx = GetSystemMetrics(SM_CXSCREEN), sy = GetSystemMetrics(SM_CYSCREEN);
    RECT rc{ 0, 0, w, h };
    // WS_CLIPCHILDREN：画面预览里嵌 scrcpy 子窗口时，父窗口绘制不能盖到它
    DWORD style = offscreen_ ? (WS_POPUP & ~WS_VISIBLE) : (WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN);
    if (offscreen_) {
        // WS_POPUP 没有非客户区，外框即客户区。若这里也 AdjustWindowRect，
        // 离屏画布会比真实窗口的 800x600 客户区多出标题栏那 16x39，
        // 底部对齐的元素在真窗口里挤成重叠、在渲染图上却看不出来。
        if (dump_w_ > 0 && dump_h_ > 0) { w = dump_w_; h = dump_h_; rc.right = w; rc.bottom = h; }
    } else {
        AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    }
    hwnd_ = CreateWindowExW(
        0, L"AutoHubMainWindow", L"AutoHub — MAA / MaaEnd 统一管理器",
        style,
        (sx - w) / 2, (sy - h) / 2, rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hInst_, nullptr);
    if (!hwnd_) return false;
    SetWindowLongPtrW(hwnd_, GWLP_USERDATA, (LONG_PTR)this);
    gui_.set_hwnd(hwnd_);
    if (!offscreen_) {
        DragAcceptFiles(hwnd_, TRUE);
        ChangeWindowMessageFilterEx(hwnd_, WM_DROPFILES, MSGFLT_ALLOW, nullptr);
        ChangeWindowMessageFilterEx(hwnd_, WM_COPYGLOBALDATA, MSGFLT_ALLOW, nullptr);
        ChangeWindowMessageFilterEx(hwnd_, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
    }
    if (!offscreen_) {
        using GetDpiForWinFn = UINT(WINAPI*)(HWND);
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        auto fn_dpi = u32 ? reinterpret_cast<GetDpiForWinFn>(
                                GetProcAddress(u32, "GetDpiForWindow"))
                          : nullptr;
        int d = fn_dpi ? (int)fn_dpi(hwnd_) : 96;
        if (d <= 0) {
            HDC sdc = GetDC(hwnd_);
            d = sdc ? GetDeviceCaps(sdc, LOGPIXELSY) : 96;
            if (sdc) ReleaseDC(hwnd_, sdc);
        }
        dpi_ = d > 0 ? d : 96;
        gui_.set_dpi(dpi_);
        if (dpi_ != 96) {
            RECT drc{ 0, 0, scale_dpi(w), scale_dpi(h) };
            AdjustWindowRect(&drc, WS_OVERLAPPEDWINDOW, FALSE);
            int sw = drc.right - drc.left;
            int sh = drc.bottom - drc.top;
            SetWindowPos(hwnd_, nullptr, (sx - sw) / 2, (sy - sh) / 2, sw, sh,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }

    // 应用界面主题（官方 界面设置-界面主题：light/dark/system）
    refresh_system_theme();
    gui_.init_fonts();
    if (offscreen_) {
        // 移到屏幕外并保持隐藏：窗口始终不可见，仅供离屏渲染
        SetWindowPos(hwnd_, nullptr, -32000, -32000, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    } else {
        // r25：窗口图标 + 托盘注册先于 ShowWindow，支持「启动后直接最小化」静默进托盘。
        // offscreen_（--dump-render / 离屏基线）不碰，免得无人值守渲染在托盘多挂图标。
        wm_taskbar_created_ = RegisterWindowMessageW(L"TaskbarCreated");
        wm_activate_ = RegisterWindowMessageW((L"AutoHub_Activate_" + util::instance_key()).c_str());
        const int cx_big = GetSystemMetrics(SM_CXICON), cy_big = GetSystemMetrics(SM_CYICON);
        const int cx_sm = GetSystemMetrics(SM_CXSMICON), cy_sm = GetSystemMetrics(SM_CYSMICON);
        tray_big_ = (HICON)LoadImageW(hInst_, MAKEINTRESOURCEW(1), IMAGE_ICON, cx_big, cy_big, LR_DEFAULTCOLOR);
        if (!tray_big_) tray_big_ = make_icon(cx_big, cy_big);
        tray_small_ = (HICON)LoadImageW(hInst_, MAKEINTRESOURCEW(1), IMAGE_ICON, cx_sm, cy_sm, LR_DEFAULTCOLOR);
        if (!tray_small_) tray_small_ = make_icon(cx_sm, cy_sm);
        if (tray_big_) SendMessageW(hwnd_, WM_SETICON, ICON_BIG, (LPARAM)tray_big_);
        if (tray_small_) SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, (LPARAM)tray_small_);
        tray_icon_ = tray_small_ ? tray_small_ : tray_big_;
        tray_add();

        AppSettings st = hub_->settings().get();
        if (st.auto_start) sync_auto_start_registry(true);
        if (st.start_minimized) {
            ShowWindow(hwnd_, tray_added_ ? SW_HIDE : SW_SHOWMINNOACTIVE);
        } else {
            ShowWindow(hwnd_, SW_SHOW);
        }
    }
    UpdateWindow(hwnd_);
    if (!no_backend_) {
        SetTimer(hwnd_, TIMER_REFRESH, 250, nullptr);
        running_ = true;
        backend_ = std::thread([this] { backend_loop(); });
    }
    return true;
}

// 离屏渲染：把指定页面画进内存 DC 并保存为 PNG（窗口保持隐藏）。
// 内置最小 PNG 编码器（zlib stored block + CRC32），零第三方依赖。
bool AutoHubWindow::render_to_file(const std::string& page, const std::string& png_path) {
    page_ = page;
    if (page == "executor" && selected_exec_.empty()) {
        auto ids = hub_->executors();
        if (!ids.empty()) selected_exec_ = ids[0].id;
    }
    // 用窗口实际客户区尺寸（官方 800x600），保证离屏渲染与真实一致
    RECT cl{ 0, 0, 0, 0 };
    if (hwnd_) GetClientRect(hwnd_, &cl);
    const int W = (cl.right - cl.left) > 0 ? (cl.right - cl.left) : 800;
    const int H = (cl.bottom - cl.top) > 0 ? (cl.bottom - cl.top) : 600;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    void* bits = nullptr;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;      // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!bmp || !bits) return false;
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    HDC save_dc = mem_dc_;
    HBITMAP save_bmp = mem_bmp_;
    void* save_bits = mem_bits_;
    SIZE save_size = mem_size_;
    mem_dc_ = mem; mem_bmp_ = bmp; mem_bits_ = bits; mem_size_ = { W, H };

    RECT rc{ 0, 0, W, H };
    on_paint(mem_dc_, rc);

    mem_dc_ = save_dc; mem_bmp_ = save_bmp; mem_bits_ = save_bits; mem_size_ = save_size;
    SelectObject(mem, old_bmp);

    const uint8_t* src = (const uint8_t*)bits;
    std::vector<uint8_t> raw;
    raw.reserve((size_t)H * (W * 3 + 1));
    for (int y = 0; y < H; ++y) {
        raw.push_back(0);
        const uint8_t* row = src + (size_t)y * W * 4;
        for (int x = 0; x < W; ++x) {
            raw.push_back(row[x * 4 + 2]);
            raw.push_back(row[x * 4 + 1]);
            raw.push_back(row[x * 4]);
        }
    }
    auto be32 = [](uint32_t v, std::vector<uint8_t>& out) {
        out.push_back((v >> 24) & 0xFF); out.push_back((v >> 16) & 0xFF);
        out.push_back((v >> 8) & 0xFF);  out.push_back(v & 0xFF);
    };
    auto adler = [](const std::vector<uint8_t>& d) {
        uint32_t a = 1, b = 0;
        for (uint8_t byte : d) { a = (a + byte) % 65521; b = (b + a) % 65521; }
        return (b << 16) | a;
    };
    std::vector<uint8_t> z;
    z.push_back(0x78); z.push_back(0x01);
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t n = raw.size() - pos;
        if (n > 65535) n = 65535;
        bool last = (pos + n >= raw.size());
        z.push_back(last ? 1 : 0);
        z.push_back(n & 0xFF); z.push_back((n >> 8) & 0xFF);
        z.push_back((~n) & 0xFF); z.push_back(((~n) >> 8) & 0xFF);
        z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + n);
        pos += n;
    }
    be32(adler(raw), z);

    std::vector<uint8_t> png;
    const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 13, 10, 0x1A, 10 };
    png.insert(png.end(), sig, sig + 8);
    auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
        std::vector<uint8_t> body(type, type + 4);
        body.insert(body.end(), data.begin(), data.end());
        be32((uint32_t)data.size(), png);
        png.insert(png.end(), body.begin(), body.end());
        be32(crc32_calc(body.data(), body.size()), png);
    };
    std::vector<uint8_t> ihdr;
    be32((uint32_t)W, ihdr); be32((uint32_t)H, ihdr);
    ihdr.push_back(8); ihdr.push_back(2); ihdr.push_back(0);
    ihdr.push_back(0); ihdr.push_back(0);
    chunk("IHDR", ihdr);
    chunk("IDAT", z);
    chunk("IEND", {});
    util::write_file(png_path, std::string(png.begin(), png.end()));
    DeleteObject(bmp);
    DeleteDC(mem);
    return true;
}

int AutoHubWindow::run() {
    MSG msg;
    while (GetMessage(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    return (int)msg.wParam;
}

// ---------------- r25：系统托盘 ----------------
// 图标是 GDI 现画的（深蓝底白“M”），不引入 .rc/.ico：本工程零二进制资源，
// build.bat 也只有 cl 一条命令，加资源就得拖 rc.exe 进构建链。
HICON AutoHubWindow::make_icon(int sx, int sy) {
    if (sx < 8 || sy < 8) { sx = sy = 32; }
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = sx;
    bmi.bmiHeader.biHeight = -sy;              // 负值 = 自上而下
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP color = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!color) { DeleteDC(dc); ReleaseDC(nullptr, screen); return nullptr; }
    uint32_t* px = (uint32_t*)bits;
    for (int i = 0; i < sx * sy; ++i) px[i] = 0xFF4E2C1Bu;   // BGRA：R=1B G=2C B=4E
    HBITMAP old_bmp = (HBITMAP)SelectObject(dc, color);
    HPEN pen = CreatePen(PS_SOLID, sx / 8 + 1, RGB(255, 255, 255));
    HPEN old_pen = (HPEN)SelectObject(dc, pen);
    const int x0 = sx * 3 / 12, x1 = sx - x0;
    const int yb = sy * 72 / 100, yt = sy * 28 / 100, ym = sy * 52 / 100;
    MoveToEx(dc, x0, yb, nullptr);
    LineTo(dc, x0, yt);
    LineTo(dc, sx / 2, ym);
    LineTo(dc, x1, yt);
    LineTo(dc, x1, yb);
    SelectObject(dc, old_pen);
    DeleteObject(pen);
    // GDI 画进 32bpp DIB 会把高字节写成 0；统一补满不透明（遮罩全 0 时才走 alpha）
    for (int i = 0; i < sx * sy; ++i) px[i] |= 0xFF000000u;
    SelectObject(dc, old_bmp);
    HBITMAP mask = CreateBitmap(sx, sy, 1, 1, nullptr);
    if (mask) {
        HDC mdc = CreateCompatibleDC(nullptr);
        HBITMAP old_m = (HBITMAP)SelectObject(mdc, mask);
        PatBlt(mdc, 0, 0, sx, sy, BLACKNESS);
        SelectObject(mdc, old_m);
        DeleteDC(mdc);
    }
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = color;
    ii.hbmMask = mask;
    HICON ic = CreateIconIndirect(&ii);
    if (mask) DeleteObject(mask);
    DeleteObject(color);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return ic;
}

void AutoHubWindow::tray_add() {
    if (tray_added_ || !tray_icon_) return;
    NOTIFYICONDATAW nd{};
    nd.cbSize = sizeof(nd);
    nd.hWnd = hwnd_;
    nd.uID = kTrayId;
    nd.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nd.uCallbackMessage = WM_APP_TRAY;
    nd.hIcon = tray_icon_;
    wcscpy_s(nd.szTip, L"AutoHub — MAA / MaaEnd 统一管理器");
    if (!Shell_NotifyIconW(NIM_ADD, &nd)) {
        util::trace("tray NIM_ADD failed gle=" + std::to_string(GetLastError()));
        return;
    }
    nd.uFlags = 0;
    nd.uVersion = NOTIFYICON_VERSION_4;   // 双击/右键气泡版：事件在 LOWORD(lParam)
    Shell_NotifyIconW(NIM_SETVERSION, &nd);
    tray_added_ = true;
    util::trace("tray added");
}

void AutoHubWindow::tray_remove() {
    if (!tray_added_) return;
    tray_added_ = false;
    NOTIFYICONDATAW nd{};
    nd.cbSize = sizeof(nd);
    nd.hWnd = hwnd_;
    nd.uID = kTrayId;
    Shell_NotifyIconW(NIM_DELETE, &nd);
}

void AutoHubWindow::tray_show() {
    ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(hwnd_);
}

void AutoHubWindow::tray_balloon(const wchar_t* title, const wchar_t* text) {
    if (!tray_added_) return;
    NOTIFYICONDATAW nd{};
    nd.cbSize = sizeof(nd);
    nd.hWnd = hwnd_;
    nd.uID = kTrayId;
    nd.uFlags = NIF_INFO;
    nd.dwInfoFlags = NIIF_INFO;
    wcscpy_s(nd.szInfoTitle, title);
    wcscpy_s(nd.szInfo, text);
    Shell_NotifyIconW(NIM_MODIFY, &nd);
}

void AutoHubWindow::tray_menu(POINT pos) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, IDM_TRAY_SHOW, L"显示主界面");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, L"退出 AutoHub");
    TrackPopupMenuEx(menu, TPM_BOTTOMALIGN | TPM_RIGHTBUTTON, pos.x, pos.y, hwnd_, nullptr);
    DestroyMenu(menu);
}

LRESULT CALLBACK AutoHubWindow::wnd_proc(HWND hwnd, UINT m, WPARAM wp, LPARAM lp) {
    auto* self = (AutoHubWindow*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    return self ? self->handle_msg(hwnd, m, wp, lp) : DefWindowProcW(hwnd, m, wp, lp);
}

LRESULT AutoHubWindow::handle_msg(HWND hwnd, UINT m, WPARAM wp, LPARAM lp) {
    if (wm_taskbar_created_ && m == wm_taskbar_created_ && !offscreen_) {
        tray_added_ = false;
        tray_add();
        return 0;
    }
    if (wm_activate_ && m == wm_activate_) {
        tray_show();
        return 0;
    }
    switch (m) {
    case WM_DROPFILES: {
        HDROP hd = (HDROP)wp;
        UINT count = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
        std::vector<std::string> files;
        for (UINT i = 0; i < count; ++i) {
            wchar_t buf[1024];
            UINT n = DragQueryFileW(hd, i, buf, 1024);
            if (n > 0) files.push_back(util::wide_to_utf8(std::wstring(buf, n)));
        }
        DragFinish(hd);
        if (!files.empty()) {
            const std::string first = files[0];
            std::string lower = first;
            for (char& ch : lower) if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
            auto ends_with = [&](const char* ext) {
                size_t l = std::strlen(ext);
                return lower.size() >= l && lower.compare(lower.size() - l, l, ext) == 0;
            };
            if (page_ == "copilot") {
                if (ends_with(".json")) {
                    copilot_path_ = first;
                    copilot_stage_.clear();
                    copilot_web_id_ = 0;
                    copilot_rated_ = false;
                    copilot_video_url_.clear();
                    copilot_map_url_.clear();
                    copilot_type_bound_path_.clear();
                    inspect_copilot_file(first);
                } else {
                    set_notice("非作业文件");
                }
            } else if (page_ == "toolbox") {
                if (toolbox_tab_ == 3 &&
                    (tb_mg_selected_ == "MiniGame@PixelPaint@Begin" || tb_mg_selected_ == "MiniGame@PixelPaint")) {
                    pp_pending_path_ = first;
                } else if (toolbox_tab_ == 4) {
                    tb_video_path_ = first;
                }
            }
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        input_.mouse.x = unscale_dpi(GET_X_LPARAM(lp));
        input_.mouse.y = unscale_dpi(GET_Y_LPARAM(lp));
        if (emu_touch_active_) {
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        uint64_t now = GetTickCount64();
        if (input_.down || now - last_move_paint_ms_ >= 16) {
            last_move_paint_ms_ = now;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_DPICHANGED: {
        if (!offscreen_) {
            int new_dpi = (int)HIWORD(wp);
            if (new_dpi > 0 && new_dpi != dpi_) {
                dpi_ = new_dpi;
                gui_.set_dpi(dpi_);
            }
            if (const RECT* suggested = reinterpret_cast<const RECT*>(lp)) {
                SetWindowPos(hwnd, nullptr,
                             suggested->left, suggested->top,
                             suggested->right - suggested->left,
                             suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (!offscreen_) {
            refresh_system_theme();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_CAPTURECHANGED:
        // r32 P0：只有「按住期间被别的窗口夺走 capture」才算失捕。
        // 自家 WM_LBUTTONUP 里的 ReleaseCapture() 会同步投递本消息（lParam=NULL），
        // 而那一刻 input_.down 已置 false、released 还没被本帧消化；若在这里
        // cancel_active()，所有「按下记 active_、松开比对 active_」的控件
        // （button / checkbox3 / option_strip / button_group / combo）就永远收不到点击。
        if ((HWND)lp != hwnd && input_.down) {
            input_.down = false;
            drag_pending_task_.clear();
            drag_task_.clear();
            gif_dragging_ = false;
            gui_.cancel_active();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_GETMINMAXINFO:
        if (!offscreen_) {
            auto* mmi = (MINMAXINFO*)lp;
            mmi->ptMinTrackSize.x = scale_dpi(800 + RAIL_W);
            mmi->ptMinTrackSize.y = scale_dpi(520);
        }
        return 0;
    case WM_LBUTTONDOWN:
        input_.mouse.x = unscale_dpi(GET_X_LPARAM(lp));
        input_.mouse.y = unscale_dpi(GET_Y_LPARAM(lp));
        // 画面预览：落在画面区里的按下改成触控操作，交给模拟器
        if (!emu_preview_id_.empty() && emu_touch_begin(input_.mouse.x, input_.mouse.y)) {
            SetCapture(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        input_.down = true;
        input_.pressed = true;
        SetCapture(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP:
        input_.mouse.x = unscale_dpi(GET_X_LPARAM(lp));
        input_.mouse.y = unscale_dpi(GET_Y_LPARAM(lp));
        if (emu_touch_active_) {
            emu_touch_end(input_.mouse.x, input_.mouse.y);
            input_.down = false;
            ReleaseCapture();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        input_.down = false;
        input_.released = true;
        ReleaseCapture();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_RBUTTONDOWN:
        input_.mouse.x = unscale_dpi(GET_X_LPARAM(lp));
        input_.mouse.y = unscale_dpi(GET_Y_LPARAM(lp));
        input_.rdown = true;
        input_.rpressed = true;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_RBUTTONUP:
        input_.mouse.x = unscale_dpi(GET_X_LPARAM(lp));
        input_.mouse.y = unscale_dpi(GET_Y_LPARAM(lp));
        input_.rdown = false;
        input_.rreleased = true;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_MOUSEWHEEL:
        input_.wheel = GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_CHAR:
        input_.char_inputs.push_back((wchar_t)wp);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_KEYDOWN:
        input_.vk = (int)wp;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_TIMER:
        if (wp == TIMER_REFRESH) {
            if (!offscreen_ && !tray_added_ && (++tray_retry_ticks_ % 4 == 0)) {
                tray_add();
            }
            uint64_t seen = 0;
            {
                std::lock_guard<std::mutex> lk(snap_mtx_);
                seen = snap_version_;
            }
            bool power_active = false;
            {
                std::lock_guard<std::mutex> lk(pa_mtx_);
                power_active = !pending_power_action_.empty();
            }
            if (seen != snap_seen_ || power_active || dl_progress_.load() >= 0 ||
                emu_base_busy_.load() || emu_base_progress_.load() >= 0) {
                snap_seen_ = seen;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;
    case WM_APP_SNAP:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_APP_DEFERRED: {
        auto fn = std::move(deferred_ui_);
        deferred_ui_ = nullptr;
        if (fn) fn();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_APP_IMPORT: {
        // 配置导入是“替换”而不是合并：每个目标执行器的完整有序队列与勾选状态
        // 一起替换；空数组表示恢复为空队列，不再回退成“显示全部”。
        mj::Value lists;
        {
            std::lock_guard<std::mutex> lk(import_mtx_);
            lists = std::move(import_task_lists_);
            import_task_lists_ = mj::Value::object();
        }
        struct Replacement {
            std::vector<std::string> order;
            std::set<std::string> keys;
        };
        std::map<std::string, Replacement> replacements;
        if (lists.is_object()) {
            for (auto& kv : lists.members()) {
                if (!kv.second.is_array()) continue;
                Replacement replacement;
                bool startup_seen = false;
                for (auto& item : kv.second.items()) {
                    if (!item.is_string() || item.as_string().empty()) continue;
                    std::string key = item.as_string();
                    if (task_type_name(key) == "StartUp") {
                        if (startup_seen) continue;
                        startup_seen = true;
                        key = "StartUp";
                    }
                    if (replacement.keys.insert(key).second) replacement.order.push_back(key);
                }
                replacements[kv.first] = std::move(replacement);
            }
        }
        for (auto& kv : replacements) {
            const std::string& id = kv.first;
            auto old_ui = task_ui_.find(id);
            std::map<std::string, TaskUiState> fresh_ui;
            for (const auto& key : kv.second.order) {
                TaskUiState state;
                if (old_ui != task_ui_.end()) {
                    auto existing = old_ui->second.find(key);
                    if (existing != old_ui->second.end()) state = existing->second;
                }
                state.checked = true;
                state.once = false;
                state.selected = false;
                fresh_ui[key] = std::move(state);
                task_ui_init_[id].insert(key);
            }
            task_ui_[id] = std::move(fresh_ui);
            task_list_[id] = kv.second.keys;
            task_order_[id] = kv.second.order;
            task_checks_[id] = kv.second.keys;
        }
        if (!replacements.empty()) {
            save_task_list();
            save_task_checks();
            refresh_snapshot();
        }
        panel_params_stale_ = true;   // 导入直接改了 Hub 里的 task_params，UI 缓存作废
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }
    case WM_ENTERSIZEMOVE:
        in_size_move_ = true;
        move_sized_ = false;
        return 0;
    case WM_EXITSIZEMOVE:
        in_size_move_ = false;
        move_sized_ = false;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_CANCELMODE:
        // 模态缩放循环被取消时兜底退出预览态，避免永久停在旧帧
        if (in_size_move_ || move_sized_) {
            in_size_move_ = false;
            move_sized_ = false;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return DefWindowProcW(hwnd, m, wp, lp);
    case WM_SIZE:
        if (wp == SIZE_MINIMIZED) return 0;
        if (in_size_move_) move_sized_ = true;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        paint_client(dc, rc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_PRINTCLIENT: {
        RECT rc;
        GetClientRect(hwnd, &rc);
        RECT logical_rc{ 0, 0, unscale_dpi(rc.right), unscale_dpi(rc.bottom) };
        on_paint((HDC)wp, logical_rc);
        SetMapMode((HDC)wp, MM_TEXT);
        return 0;
    }
    case WM_PRINT: {
        HDC target = (HDC)wp;
        if (((UINT)lp & PRF_CHECKVISIBLE) && !IsWindowVisible(hwnd)) return 0;
        RECT rc;
        GetClientRect(hwnd, &rc);
        HDC tmp = CreateCompatibleDC(target);
        HBITMAP bmp = CreateCompatibleBitmap(target, rc.right, rc.bottom);
        HGDIOBJ old = SelectObject(tmp, bmp);
        RECT logical_rc{ 0, 0, unscale_dpi(rc.right), unscale_dpi(rc.bottom) };
        on_paint(tmp, logical_rc);
        SetMapMode(tmp, MM_TEXT);
        BitBlt(target, 0, 0, rc.right, rc.bottom, tmp, 0, 0, SRCCOPY);
        SelectObject(tmp, old);
        DeleteObject(bmp);
        DeleteDC(tmp);
        return 0;
    }
    case WM_APP_TRAY: {
        // NIM v4：事件在 LOWORD、图标 id 在 HIWORD；v0 回退时事件整体在 lParam，
        // LOWORD 取值同样正确，两种格式共用一条解析路径。
        UINT ev = (UINT)LOWORD(lp);
        if (ev == WM_LBUTTONUP || ev == WM_LBUTTONDBLCLK) { tray_show(); return 0; }
        if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
            POINT pt{};
            GetCursorPos(&pt);
            SetForegroundWindow(hwnd_);   // 不置前会导致菜单点击外部不消失（MSDN 明确要求）
            tray_menu(pt);
            PostMessageW(hwnd_, WM_NULL, 0, 0);
            return 0;
        }
        return 0;
    }
    case WM_CLOSE:
        // r25：对齐官方「关闭主界面时 → 最小化到系统托盘」。托盘没注册成功
        // （offscreen、NIM_ADD 失败）或走的是托盘「退出」，都照常销毁窗口。
        if (!offscreen_ && !tray_exiting_) {
            if (!tray_added_) tray_add();
            if (tray_added_) {
                ShowWindow(hwnd_, SW_HIDE);
                if (!tray_hint_shown_) {
                    tray_hint_shown_ = true;
                    tray_balloon(L"AutoHub 仍在后台运行",
                                 L"双击托盘图标恢复窗口；右键托盘图标可退出程序。");
                }
                return 0;
            }
        }
        return DefWindowProcW(hwnd, m, wp, lp);
    case WM_QUERYENDSESSION:
        return TRUE;
    case WM_ENDSESSION:
        if (wp) {
            tray_exiting_ = true;
            tray_remove();
            DestroyWindow(hwnd);
        }
        return 0;
    case WM_COMMAND: {
        WORD id = LOWORD(wp);
        if (id == IDM_TRAY_SHOW) { tray_show(); return 0; }
        if (id == IDM_TRAY_EXIT) {
            tray_exiting_ = true;
            tray_remove();
            DestroyWindow(hwnd);
            return 0;
        }
        return DefWindowProcW(hwnd, m, wp, lp);
    }
    case WM_DESTROY:
        KillTimer(hwnd, TIMER_REFRESH);
        if (mem_dc_) {
            if (mem_old_bmp_) { SelectObject(mem_dc_, mem_old_bmp_); mem_old_bmp_ = nullptr; }
            if (mem_bmp_) { DeleteObject(mem_bmp_); mem_bmp_ = nullptr; }
            DeleteDC(mem_dc_);
            mem_dc_ = nullptr;
        }
        // r25：先摘托盘再退——进程没了图标还挂着，就是资源管理器里的幽灵图标
        tray_remove();
        if (tray_big_) { DestroyIcon(tray_big_); tray_big_ = nullptr; }
        if (tray_small_) { DestroyIcon(tray_small_); tray_small_ = nullptr; }
        tray_icon_ = nullptr;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, m, wp, lp);
}

void AutoHubWindow::defer_ui(std::function<void()> fn) {
    deferred_ui_ = std::move(fn);
    if (hwnd_) PostMessageW(hwnd_, WM_APP_DEFERRED, 0, 0);
}

void AutoHubWindow::paint_client(HDC target, RECT rc) {
    if (rc.right <= 0 || rc.bottom <= 0) return;
    // 交互式拖动缩放：复用上一帧完整渲染结果拉伸预览，不重建 DIB、不重排页面/日志；
    // 松开鼠标（WM_EXITSIZEMOVE）后一次完整重绘。WM_SIZE 每次都重排日志历史会极卡。
    if (in_size_move_ && move_sized_ && mem_dc_ && mem_bmp_ && mem_size_.cx > 0 && mem_size_.cy > 0) {
        int save = SaveDC(target);
        SetStretchBltMode(target, COLORONCOLOR);
        BOOL drawn = StretchBlt(target, 0, 0, rc.right, rc.bottom,
                                mem_dc_, 0, 0, mem_size_.cx, mem_size_.cy, SRCCOPY);
        if (save) RestoreDC(target, save);
        if (drawn) ++preview_paints_;
        return;
    }
    if (!mem_dc_ || mem_size_.cx != rc.right || mem_size_.cy != rc.bottom) {
        if (mem_dc_) {
            if (mem_old_bmp_) { SelectObject(mem_dc_, mem_old_bmp_); mem_old_bmp_ = nullptr; }
            if (mem_bmp_) { DeleteObject(mem_bmp_); mem_bmp_ = nullptr; }
            DeleteDC(mem_dc_);
            mem_dc_ = nullptr;
        }
        HDC screen = GetDC(hwnd_);
        mem_dc_ = CreateCompatibleDC(screen);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = rc.right;
        bi.bmiHeader.biHeight = -rc.bottom;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        mem_bmp_ = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &mem_bits_, nullptr, 0);
        ReleaseDC(hwnd_, screen);
        mem_old_bmp_ = SelectObject(mem_dc_, mem_bmp_);
        mem_size_ = { rc.right, rc.bottom };
    }
    RECT logical_rc{ 0, 0, unscale_dpi(rc.right), unscale_dpi(rc.bottom) };
    on_paint(mem_dc_, logical_rc);
    SetMapMode(mem_dc_, MM_TEXT);
    BitBlt(target, 0, 0, rc.right, rc.bottom, mem_dc_, 0, 0, SRCCOPY);
    ++full_paints_;
}

void AutoHubWindow::on_paint(HDC dc, RECT client) {
    // 帧耗时监控：单帧 > 500ms 记录告警（用于定位 UI 卡死）
    double frame_t0 = util::now_sec();
    gui_.set_dc(dc, client);
    bool power_active = false;
    {
        std::lock_guard<std::mutex> lk(pa_mtx_);
        power_active = !pending_power_action_.empty();
    }
    // 独立 scrcpy 不挡操作；内嵌 ADB 预览有遮罩，不能点穿到下方按钮。
    const bool emu_fallback_modal = !emu_preview_id_.empty() && !emu_scrcpy_proc_;
    bool global_modal = show_new_exec_ || show_core_download_ || show_emulator_config_
                     || show_edit_exec_ || exec_ctx_open_ || show_edit_sched_
                     || show_batch_sched_ || show_new_emu_ || !emu_confirm_del_.empty()
                     || power_active || emu_fallback_modal;
    // r32：帧初快照，供浮层「点外部关闭」区分本帧刚打开它的那次按键
    modal_open_prev_ = show_add_task_ || show_post_action_ || show_preset_modal_
                    || ctx_menu_open_ || !renaming_task_.empty() || task_split_open_;
    gui_.begin(global_modal ? gui::Input{} : input_);
    gui_.fill(client, gui_.theme.bg);
    sync_window_title();
    {
        std::set<std::string> completed;
        {
            std::lock_guard<std::mutex> lk(once_mtx_);
            completed.swap(once_completed_);
        }
        for (const auto& id : completed) clear_once_states(id);
    }
    poll_wait_and_stop();

    // 外壳：原生标题栏（窗口标题 = 动态实例信息）+ 左侧栏 + 右侧执行器区
    // 执行器 = 一个独立的 MAA/MaaEnd 实例；非执行器内容全部收进左侧栏，
    // 右侧整块留给官方 TaskQueueView 的三列布局
    RECT rail{ client.left, client.top, client.left + RAIL_W, client.bottom };
    RECT body{ rail.right, client.top, client.right, client.bottom };
    RECT tabbar{ body.left, body.top, body.right, body.top + topbar_h_ };
    const bool welcome_page = (page_ == "executor" && selected_exec_.empty());
    // 官方窗口 800x600，内容区边距收窄到 10（TaskQueueView 内部仍是 Margin 20 的比例）
    // 无执行器欢迎页没有执行器页签，内容从 body 顶部直接开始。
    RECT content{ body.left + 10, body.top + (welcome_page ? 12 : topbar_h_ + 12),
                  body.right - 10, body.bottom - 8 };

    draw_left_rail(rail);
    if (!welcome_page) draw_top_tabs(tabbar);

    try {
        if (account_binding_changed_.exchange(false) || page_ == "planner")
            refresh_account_profiles();
        // 离开定时页时收起详情/批量选择，避免下次进入仍停留在旧二级页
        if (page_ != "schedules" && (sched_detail_open_ || show_batch_sched_)) {
            sched_detail_open_ = false;
            sched_selected_.clear();
            sched_batch_del_armed_ = false;
            show_batch_sched_ = false;
        }
        if (page_ == "executor" && !selected_exec_.empty()) page_executor(content);
        else if (page_ == "copilot") page_copilot(content);
        else if (page_ == "toolbox") page_toolbox(content);
        else if (page_ == "schedules") page_schedules(content);
        else if (page_ == "executors") page_executors(content);
        else if (page_ == "cores") page_cores(content);
        else if (page_ == "emulators") page_emulators(content);
        else if (page_ == "planner") page_prts(content);
        else if (page_ == "events") page_events(content);
        else if (page_ == "settings") page_settings(content);
        else page_executor(content);
    } catch (const std::exception& e) {
        fprintf(stderr, "[paint] EXCEPTION in page %s: %s\n", page_.c_str(), e.what());
    } catch (...) {
        fprintf(stderr, "[paint] UNKNOWN EXCEPTION in page %s\n", page_.c_str());
    }

    draw_gif_widget(client);
    if (global_modal) gui_.begin(input_);
    draw_new_exec_overlay();   // 左栏「+ 新建」的弹窗，盖在所有页面之上
    draw_core_download_overlay();   // 引导页「去下载核心」弹出式下载窗口
    draw_emulator_config_overlay(); // 引导页「去配置模拟器」弹出式配置窗口
    draw_emu_preview_overlay();   // 模拟器画面：关闭只收起画面，实例继续后台运行
    draw_edit_exec_overlay();
    draw_exec_ctx_menu();
    draw_edit_schedule_overlay();
    draw_batch_edit_schedule_overlay();
    // Do not feed the event that opened a modal to its controls on the same frame.
    if (global_modal && !power_active && !emu_fallback_modal) draw_emu_management_overlay(client);
    draw_power_countdown_overlay();
    save_nav_state();

    gui_.end();
    input_.pressed = false;
    input_.released = false;
    input_.rpressed = false;
    input_.rreleased = false;
    input_.wheel = 0;
    input_.char_inputs.clear();
    input_.vk = 0;

    double frame_ms = (util::now_sec() - frame_t0) * 1000;
    if (frame_ms > 500) {
        fprintf(stderr, "[ui] slow frame %.0fms (page=%s)\n", frame_ms, page_.c_str());
    }
}

// 右下角 GIF 挂件（官方 RootView 的 hc:GifImage）
// 规格：100x100、Margin 10、右下角、可拖拽、右键切换、默认可见。
// AutoHub 未内置 GIF 资源，这里绘制一个等大的可拖拽占位区域：
// 有 GIF 文件时用 GDI+ 播放，无则画一个 Primary 色圆角块 + 提示文字。
void AutoHubWindow::draw_gif_widget(RECT client) {
    const int SZ = 100;                 // 官方 Width=100
    const int BOTTOM_RESERVE = 60;      // 避开底栏控制区（AutoHub 底栏比官方多连接管理）
    int x = (gif_x_ >= 0) ? gif_x_ : (client.right - SZ - 10);
    int y = (gif_y_ >= 0) ? gif_y_ : (client.bottom - SZ - 10 - BOTTOM_RESERVE);
    RECT wr{ x, y, x + SZ, y + SZ };

    const POINT& m = gui_.input().mouse;
    bool inside = m.x >= wr.left && m.x < wr.right && m.y >= wr.top && m.y < wr.bottom;

    // 拖拽（官方 DraggableElementMouseLeftButton*）
    if (inside && gui_.input().pressed) {
        gif_dragging_ = true;
        gif_drag_dx_ = m.x - wr.left;
        gif_drag_dy_ = m.y - wr.top;
    }
    if (gif_dragging_) {
        if (gui_.input().down) {
            gif_x_ = m.x - gif_drag_dx_;
            gif_y_ = m.y - gif_drag_dy_;
            // 限制在窗口内
            if (gif_x_ < 0) gif_x_ = 0;
            if (gif_y_ < 0) gif_y_ = 0;
            if (gif_x_ + SZ > client.right) gif_x_ = client.right - SZ;
            if (gif_y_ + SZ > client.bottom - BOTTOM_RESERVE) {
                gif_y_ = client.bottom - SZ - BOTTOM_RESERVE;
            }
        } else {
            gif_dragging_ = false;
        }
    }
    // 右键切换（官方 ChangeGif）：在无内置资源时用于在"显示/隐藏"间切换
    if (inside && gui_.input().rpressed) {
        gif_hidden_ = !gif_hidden_;
    }
    if (gif_hidden_) return;

    // 外观：浅色圆角块 + AutoHub 字样（官方此处是角色 GIF）
    // 用浅色而非 Primary 实底，避免遮挡右栏内容（官方 GIF 也是半透明挂件）
    gui_.round_rect(wr, gui_.theme.card_bg, gui_.theme.primary, 8);
    gui_.text(wr.left + 20, wr.top + 30, L"AutoHub", gui_.theme.primary, gui_.font_bold);
    gui_.text(wr.left + 16, wr.top + 54, L"\u62d6\u62fd\u79fb\u52a8",
              gui_.theme.dim, gui_.font_small);
    if (gif_dragging_) {
        gui_.round_rect(wr, CLR_INVALID, gui_.theme.primary, 8);
    }
}

// ================================================================ 顶部 Tab 导航
// 官方 RootView 用 TabControlInLine：标签在顶部，四个页签
// （一键长草 / 自动战斗 / 小工具 / 设置）。AutoHub 用同样形态的顶部标签，
// 右侧再挂全局管理入口（账号 / 核心 / 规划 / 日志）。
// 窗口标题对齐官方 UpdateWindowTitle（模拟器 + IP:端口），由原生标题栏显示。
void AutoHubWindow::sync_window_title() {
    std::wstring title = L"AutoHub";
    if (page_ == "executor" || page_ == "copilot" || page_ == "toolbox") {
        mj::Value cur;
        if (find_executor(selected_exec_, cur)) {
            std::string lbl = cur.get_str("label", "");
            if (!lbl.empty()) title = gui::widen(lbl);
        }
    }
    if (title == win_title_) return;   // SetWindowTextW 会重绘非客户区，仅变化时调用
    win_title_ = title;
    if (hwnd_) SetWindowTextW(hwnd_, title.c_str());
}

void AutoHubWindow::draw_top_tabs(RECT r) {
    // 官方 TabControlInLine：headerPanel 背景透明（继承 RegionBrushOpacity25）
    gui_.fill(r, gui_.theme.card_bg);
    gui_.fill({ r.left, r.bottom - 1, r.right, r.bottom }, gui_.theme.border);

    std::string cur_kind = kind_of(selected_exec_);
    const bool is_end = (cur_kind == "maaend");
    const bool is_src = (cur_kind == "src");
    if ((is_end || is_src) && (page_ == "copilot" || page_ == "toolbox")) {
        page_ = "executor";
    }

    struct Tab { const char* page; const wchar_t* label; };
    std::vector<Tab> tabs;
    tabs.push_back({ "executor",  L"\u4e00\u952e\u957f\u8349" });
    if (!is_end && !is_src) {
        tabs.push_back({ "copilot",   L"\u81ea\u52a8\u6218\u6597" });
        tabs.push_back({ "toolbox",   L"\u5c0f\u5de5\u5177" });
    }

    int y = r.top + 6;
    const int h = r.bottom - r.top - 12;
    const bool is_exec_page = (page_ == "executor" || page_ == "copilot" || page_ == "toolbox");
    if (is_exec_page) {
        // 官方 TabControlInLine 的 headerPanel 是 UniformGrid Rows=1：等分整行，标签居中
        const int ntab = (int)tabs.size();
        const int PIN_W = 56;   // 右侧只留给「置顶」
        int slot = ((r.right - PIN_W) - r.left) / (ntab > 0 ? ntab : 1);
        int x = r.left;
        for (auto& t : tabs) {
            int w = slot;
            RECT tr{ x, y, x + w, y + h };
            bool sel = (page_ == t.page);
            bool hov = gui_.input().mouse.x >= tr.left && gui_.input().mouse.x < tr.right
                    && gui_.input().mouse.y >= tr.top && gui_.input().mouse.y < tr.bottom;
            // 官方 TabItemStyle：Padding=DefaultControlPadding(10,5)、MinHeight=28；
            // 选中态 = 文字 PrimaryBrush + 底部 2px 下划线（TitleBrush），
            // 未选中 = PrimaryTextBrush；hover 仅背景微亮（不是整块蓝底白字）
            COLORREF txt = sel ? gui_.theme.accent_text : gui_.theme.text;
            if (hov && !sel) {
                gui_.round_rect(tr, gui_.theme.hover, gui_.theme.hover, 3);
            }
            int lw = gui_.text_size(t.label, gui_.font).cx;
            gui_.text(tr.left + (w - lw) / 2, tr.top + (h - 18) / 2, t.label, txt, gui_.font);
            if (sel) {
                // 底部 2px 下划线（官方选中态标识），宽度随标签
                int ux0 = tr.left + (w - lw) / 2;
                gui_.fill({ ux0, tr.bottom - 2, ux0 + lw, tr.bottom },
                          gui_.theme.primary);
            }
            if (hov && gui_.input().pressed) {
                page_ = t.page;
            }
            x += w;
        }
    } else {
        const wchar_t* title = L"";
        if (page_ == "schedules")      title = L"定时计划";
        else if (page_ == "executors") title = L"执行器管理";
        else if (page_ == "cores")     title = L"核心管理";
        else if (page_ == "emulators") title = L"模拟器管理";
        else if (page_ == "planner")   title = L"PRTS";
        else if (page_ == "events")    title = L"事件日志";
        else if (page_ == "settings")  title = L"设置";
        if (*title) {
            gui_.text(r.left + 16, y + (h - 18) / 2, title, gui_.theme.text, gui_.font_bold);
        }
    }

    // 置顶切换：原来挂在自绘标题栏的 📌 上，标题栏去掉后挪到标签栏最右侧
    {
        const wchar_t* pin = L"置顶";
        int pw = gui_.text_size(pin, gui_.font_small).cx + 16;
        RECT pr{ r.right - 8 - pw, y, r.right - 8, y + h };
        bool ph = gui_.hovered(pr);
        if (ph) gui_.round_rect(pr, gui_.theme.hover, gui_.theme.hover, 3);
        gui_.text(pr.left + 8, pr.top + (h - 15) / 2, pin,
                  topmost_ ? gui_.theme.accent_text : gui_.theme.dim, gui_.font_small);
        if (ph && gui_.input().pressed) {
            topmost_ = !topmost_;
            SetWindowPos(hwnd_, topmost_ ? HWND_TOPMOST : HWND_NOTOPMOST,
                         0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
    }
}

// ================================================================ 左侧栏
// 执行器 = 一个独立的 MAA/MaaEnd 实例。账号/核心/规划/日志/设置这些不属于执行器
// 的内容全部收在这里，右侧整块留给官方 TaskQueueView 的三列布局。
void AutoHubWindow::draw_left_rail(RECT r) {
    gui_.fill(r, gui_.theme.row_alt);
    gui_.fill({ r.right - 1, r.top, r.right, r.bottom }, gui_.theme.border);

    int x0 = r.left + 8, x1 = r.right - 8;
    int y = r.top + 10;
    gui_.text(x0 + 4, y, L"执行器", gui_.theme.dim, gui_.font_small);
    y += 20;

    std::vector<ExecutorEntry> execs = hub_->executors();
    if (!execs.empty()) {
        // 仅执行器列表滚动；新建入口和全局导航保持原有固定位置。
        const int bottom_reserve = EXEC_ROW_H + 8 + 13 + 7 * (EXEC_ROW_H + 2) + 10;
        int view_h = r.bottom - bottom_reserve - y;
        if (view_h < EXEC_ROW_H * 2) view_h = EXEC_ROW_H * 2;
        RECT list_r{ x0, y, x1, y + view_h };
        float& sy = scroll_["executors"];
        gui_.begin_scroll(list_r, (int)execs.size() * EXEC_ROW_H + 8, sy);
        draw_executor_list(list_r);
        gui_.end_scroll();
        y += view_h + 2;
    }
    RECT nb{ x0, y, x1, y + EXEC_ROW_H };
    bool nh = gui_.hovered(nb);
    if (nh) gui_.round_rect(nb, gui_.theme.hover, gui_.theme.hover, 4);
    gui_.text(nb.left + 10, nb.top + 5, L"＋ 新建执行器",
              nh ? gui_.theme.primary : gui_.theme.dim, gui_.font_small);
    if (nh && gui_.input().pressed) {
        show_new_exec_ = true;
        new_label_.clear();
    }
    y += EXEC_ROW_H + 8;

    gui_.fill({ x0 + 4, y, x1 - 4, y + 1 }, gui_.theme.border);
    y += 12;

    struct G { const char* page; const wchar_t* label; };
    const G gs[] = {
        { "schedules", L"定时计划" },
        { "executors", L"执行器管理" },
        { "cores",     L"核心管理" },
        { "emulators", L"模拟器"   },
        { "planner",   L"PRTS" },
        { "events",    L"事件日志" },
        { "settings",  L"设置"     },
    };
    for (auto& g : gs) {
        RECT gr{ x0, y, x1, y + EXEC_ROW_H };
        bool sel = page_ == g.page;
        bool hov = gui_.hovered(gr);
        if (sel) gui_.round_rect(gr, gui_.theme.primary_light, gui_.theme.primary, 4);
        else if (hov) gui_.round_rect(gr, gui_.theme.hover, gui_.theme.hover, 4);
        gui_.text(gr.left + 10, gr.top + 5, g.label,
                  sel ? gui_.theme.accent_text : gui_.theme.text, gui_.font_small);
        if (hov && gui_.input().pressed) page_ = g.page;
        y += EXEC_ROW_H + 2;
    }
}

// 执行器列表：常驻左侧栏，点选即切换当前实例。
void AutoHubWindow::draw_executor_list(RECT r) {
    std::vector<ExecutorEntry> execs = hub_->executors();
    const int RH = EXEC_ROW_H;               // 行高（与官方任务项 24.5 同量级）
    const int y_base = r.top - (int)scroll_["executors"];
    for (size_t k = 0; k < execs.size(); ++k) {
        const ExecutorEntry& e = execs[k];
        int top = y_base + (int)k * RH;
        if (top + RH - 3 > r.bottom) break;  // 放不下即止（单列实例数远小于可视高度）
        RECT ir{ r.left, top, r.right, top + RH - 3 };
        bool sel = (page_ == "executor" || page_ == "copilot" || page_ == "toolbox")
                && (selected_exec_ == e.id);
        bool hov = gui_.hovered(ir);
        // 侧栏里靠底色区分选中，未选中不描边，否则一列方框很碎
        gui_.round_rect(ir, sel ? gui_.theme.primary_light : (hov ? gui_.theme.hover : CLR_INVALID),
                        sel ? gui_.theme.primary : CLR_INVALID, 4);
        mj::Value st;
        find_executor(e.id, st);
        std::string conn = st.get_str("conn", "unknown");
        std::string run = st.get_str("run", "");
        COLORREF dot = conn == "connected" ? gui_.theme.ok :
                       conn == "failed" ? gui_.theme.err :
                       run == "running" ? gui_.theme.primary : gui_.theme.dim;
    int dh = 8;
        gui_.round_rect({ ir.left + 9, ir.top + (ir.bottom - ir.top - dh) / 2,
                          ir.left + 9 + dh, ir.top + (ir.bottom - ir.top + dh) / 2 },
                        dot, dot, 5);
        gui_.text_clipped({ ir.left + 24, ir.top + 2, ir.right - 8, ir.bottom },
                          gui::widen(e.label),
                          sel ? gui_.theme.accent_text : gui_.theme.text, gui_.font_small);
        if (hov && gui_.input().pressed) {
            selected_exec_ = e.id;
            if (e.kind == "maaend" || e.kind == "src" || (page_ != "copilot" && page_ != "toolbox")) {
                page_ = "executor";
            }
        }
        if (hov && gui_.input().rpressed) {
            exec_ctx_open_ = true;
            exec_ctx_id_ = e.id;
            exec_ctx_x_ = gui_.input().mouse.x;
            exec_ctx_y_ = gui_.input().mouse.y;
        }
    }
}

// 新建执行器：一个执行器 = 一份独立的核心 + 账号 + 任务配置
void AutoHubWindow::draw_new_exec_overlay() {
    if (!show_new_exec_) return;
    RECT cl = logical_client_rect();
    gui_.scrim(cl);

    const int W = 320, H = 164;
    RECT card{ (cl.right - W) / 2, (cl.bottom - H) / 2, (cl.right + W) / 2, (cl.bottom + H) / 2 };
    gui_.round_rect(card, gui_.theme.panel, gui_.theme.border, 6);
    gui_.text(card.left + 16, card.top + 14, L"新建执行器", gui_.theme.text, gui_.font_title);

    int y = card.top + 44;
    gui_.text(card.left + 16, y + 4, L"类型", gui_.theme.dim, gui_.font_small);
    RECT kind_r{ card.left + 64, y, card.right - 16, y + 24 };
    int k = gui_.option_strip("newexec-kind", kind_r,
                              { L"MAA 官服", L"MaaEnd 终末地", L"星穹铁道 SRC" }, new_kind_);
    if (k >= 0) new_kind_ = k;
    y += 32;

    gui_.text(card.left + 16, y + 4, L"名称", gui_.theme.dim, gui_.font_small);
    RECT name{ card.left + 64, y, card.right - 16, y + 24 };
    gui_.text_input("newexec-label", name, new_label_, L"留空自动命名");

    RECT ok_b{ card.right - 96, card.bottom - 40, card.right - 16, card.bottom - 14 };
    RECT cancel_b{ card.right - 184, card.bottom - 40, card.right - 104, card.bottom - 14 };
    if (gui_.button("newexec-cancel", cancel_b, L"取消", 0)) show_new_exec_ = false;
    if (gui_.button("newexec-ok", ok_b, L"创建", 1)) action_create_executor();
}

void AutoHubWindow::save_nav_state() {
    if (page_ == last_saved_page_ && selected_exec_ == last_saved_exec_) return;
    last_saved_page_ = page_;
    last_saved_exec_ = selected_exec_;
    std::string p = page_;
    std::string ex = selected_exec_;
    hub_->settings().update([&](AppSettings& s) {
        s.last_page = p;
        s.last_exec_id = ex;
    });
}

void AutoHubWindow::open_edit_executor(const std::string& id) {
    ExecutorEntry e;
    if (!hub_->get_executor(id, e)) return;
    edit_exec_id_ = e.id;
    edit_exec_kind_ = e.kind;
    edit_label_ = e.label;
    edit_confirm_del_ = false;

    edit_emu_idx_ = 0;
    edit_emu_ids_.clear();
    edit_emu_labels_.clear();
    edit_emu_changed_ = false;
    edit_saving_ = false;
    {
        std::lock_guard<std::mutex> lk(msg_mtx_);
        edit_save_state_ = 0;
        edit_save_err_.clear();
    }
    {
        const std::string want_game = Hub::expected_game_for_kind(e.kind);
        std::lock_guard<std::mutex> lk(snap_mtx_);
        int eidx = 1;
        if (auto* ems = snap_.find("emulators"); ems && ems->is_array()) {
            for (auto& x : ems->items()) {
                if (x.get_bool("is_base", false) || x.get_bool("frozen", false)) continue;
                std::string eid = x.get_str("id", "");
                if (eid.empty()) continue;
                const std::string game = x.get_str("game", "");
                const bool same_game = want_game.empty() || game.empty() || game == want_game;
                const bool is_cur = (eid == e.emulator_id);
                if (!same_game && !is_cur) continue;
                edit_emu_ids_.push_back(eid);
                std::string lb = x.get_str("name", eid) + " (" + x.get_str("adb_serial", "") + ")";
                if (!same_game) lb += " [类型不匹配]";
                edit_emu_labels_.push_back(gui::widen(lb));
                if (is_cur) edit_emu_idx_ = eidx;
                ++eidx;
            }
        }
    }
    if (e.kind == "maa" || e.kind == "src") {
        edit_conn_adb_ = e.connect.get_str("adb_path", "");
        edit_conn_addr_ = e.connect.get_str("address", "");
        edit_conn_cfg_ = e.connect.get_str("config", "General");
        std::string tm = e.connect.get_str("touch_mode", "maatouch");
        edit_conn_touch_ = (tm == "minitouch") ? 1 : (tm == "adb" ? 2 : 0);
    } else {
        auto idx_of = [](const std::string& val, const std::vector<const char*>& opts, int def) {
            std::string low;
            for (char ch : val) low += (char)tolower((unsigned char)ch);
            for (size_t i = 0; i < opts.size(); ++i) {
                if (low == opts[i]) return (int)i;
            }
            return def;
        };
        std::string sc = e.connect.get_str("screencap_method", "screendc");
        std::string mm = e.connect.get_str("mouse_method", "seize");
        std::string km = e.connect.get_str("keyboard_method", "seize");
        edit_end_sc_ = idx_of(sc, {"screendc", "framepool", "dxgidesktopdup", "gdi", "printwindow"}, 0);
        edit_end_mm_ = idx_of(mm, {"seize", "sendmessage", "postmessage", "legacyevent"}, 0);
        edit_end_km_ = idx_of(km, {"seize", "sendmessage", "postmessage", "legacyevent"}, 0);
    }
    show_edit_exec_ = true;
}

void AutoHubWindow::draw_exec_ctx_menu() {
    if (!exec_ctx_open_) return;
    RECT cl = logical_client_rect();
    const int mw = 112, mh = 58;
    int x = exec_ctx_x_, y = exec_ctx_y_;
    if (x + mw > cl.right - 8) x = cl.right - mw - 8;
    if (y + mh > cl.bottom - 8) y = cl.bottom - mh - 8;
    RECT pop{ x, y, x + mw, y + mh };
    gui_.round_rect(pop, gui_.theme.panel, gui_.theme.border, 4);
    RECT r1{ pop.left + 2, pop.top + 2, pop.right - 2, pop.top + 28 };
    RECT r2{ pop.left + 2, pop.top + 30, pop.right - 2, pop.bottom - 2 };
    if (gui_.button("exec-ctx-edit", r1, L"\u7f16\u8f91\u6267\u884c\u5668", 0)) {
        std::string id = exec_ctx_id_;
        exec_ctx_open_ = false;
        open_edit_executor(id);
    } else if (gui_.button("exec-ctx-del", r2, L"\u5220\u9664\u6267\u884c\u5668", 2)) {
        std::string id = exec_ctx_id_;
        exec_ctx_open_ = false;
        action_delete_executor(id);
    } else if (gui_.input().pressed && !gui_.hovered(pop)) {
        exec_ctx_open_ = false;
    }
}

void AutoHubWindow::draw_edit_exec_overlay() {
    if (!show_edit_exec_) return;
    // 保存结果由后台线程写回：成功才关弹窗，失败留在原地显示原因
    {
        int st = 0;
        {
            std::lock_guard<std::mutex> lk(msg_mtx_);
            st = edit_save_state_;
        }
        if (st == 1) {
            std::lock_guard<std::mutex> lk(msg_mtx_);
            edit_save_state_ = 0;
            edit_save_err_.clear();
            edit_saving_ = false;
            show_edit_exec_ = false;
            return;
        }
        if (st != 0) edit_saving_ = false;
    }
    RECT cl = logical_client_rect();
    gui_.scrim(cl);

    const bool edit_src = (edit_exec_kind_ == "src");
    const int W = 400, H = (edit_exec_kind_ == "maa") ? 328 : (edit_src ? 264 : 260);
    RECT card{ (cl.right - W) / 2, (cl.bottom - H) / 2, (cl.right + W) / 2, (cl.bottom + H) / 2 };
    gui_.round_rect(card, gui_.theme.panel, gui_.theme.border, 6);
    std::wstring hdr = edit_exec_kind_ == "maa"
        ? L"\u7f16\u8f91\u6267\u884c\u5668 (MAA)"
        : (edit_src ? L"\u7f16\u8f91\u6267\u884c\u5668 (StarRailCopilot)"
                    : L"\u7f16\u8f91\u6267\u884c\u5668 (MaaEnd)");
    gui_.text(card.left + 16, card.top + 14, hdr, gui_.theme.text, gui_.font_title);

    int y = card.top + 46;
    const int lx = card.left + 16, rx = card.left + 92, rw = card.right - 16;

    gui_.text(lx, y + 4, L"\u540d\u79f0", gui_.theme.dim, gui_.font_small);
    gui_.text_input("editexec-label", { rx, y, rw, y + 24 }, edit_label_, L"\u6267\u884c\u5668\u540d\u79f0");
    y += 34;

    gui_.fill({ lx, y, rw, y + 1 }, gui_.theme.border);
    y += 10;

    if (edit_exec_kind_ == "maa" || edit_src) {
        // 选项来自打开弹窗时冻结的 id+标签对，和保存时提交的 id 同源，不会错位
        std::vector<std::wstring> emu_opts{ L"\u4e0d\u7ed1\u5b9a\uff08\u624b\u52a8\u914d\u7f6e\uff09" };
        for (const auto& lb : edit_emu_labels_) emu_opts.push_back(lb);
        if (edit_emu_idx_ >= (int)emu_opts.size()) edit_emu_idx_ = 0;
        gui_.text(lx, y + 4, L"\u6258\u7ba1\u6a21\u62df\u5668", gui_.theme.dim, gui_.font_small);
        int ep = gui_.combo("editexec-emu", { rx, y, rw, y + 24 }, emu_opts, edit_emu_idx_);
        if (ep >= 0 && ep != edit_emu_idx_) {
            edit_emu_idx_ = ep;
            edit_emu_changed_ = true;
        }
        y += 32;

        gui_.text(lx, y + 4, L"ADB \u8def\u5f84", gui_.theme.dim, gui_.font_small);
        gui_.text_input("editexec-adb", { rx, y, rw, y + 24 }, edit_conn_adb_, L"adb.exe \u8def\u5f84");
        y += 32;
        gui_.text(lx, y + 4, L"\u8fde\u63a5\u5730\u5740", gui_.theme.dim, gui_.font_small);
        gui_.text_input("editexec-addr", { rx, y, rw, y + 24 }, edit_conn_addr_, L"127.0.0.1:16384");
        y += 32;
        if (!edit_src) {
            gui_.text(lx, y + 4, L"\u914d\u7f6e\u6a21\u677f", gui_.theme.dim, gui_.font_small);
            gui_.text_input("editexec-cfg", { rx, y, rw, y + 24 }, edit_conn_cfg_, L"General / MuMuEmulator12");
            y += 32;
            gui_.text(lx, y + 4, L"\u89e6\u63a7\u6a21\u5f0f", gui_.theme.dim, gui_.font_small);
            int tp = gui_.combo("editexec-touch", { rx, y, rw, y + 24 },
                                { L"maatouch", L"minitouch", L"adb" }, edit_conn_touch_);
            if (tp >= 0) edit_conn_touch_ = tp;
        }
    } else {
        gui_.text(lx, y + 4, L"\u622a\u56fe\u65b9\u5f0f", gui_.theme.dim, gui_.font_small);
        int sp = gui_.combo("editexec-sc", { rx, y, rw, y + 24 },
                            { L"screendc", L"framepool", L"dxgidesktopdup", L"gdi", L"printwindow" },
                            edit_end_sc_);
        if (sp >= 0) edit_end_sc_ = sp;
        y += 32;
        gui_.text(lx, y + 4, L"\u9f20\u6807\u65b9\u5f0f", gui_.theme.dim, gui_.font_small);
        int mp = gui_.combo("editexec-mm", { rx, y, rw, y + 24 },
                            { L"seize", L"sendmessage", L"postmessage", L"legacyevent" },
                            edit_end_mm_);
        if (mp >= 0) edit_end_mm_ = mp;
        y += 32;
        gui_.text(lx, y + 4, L"\u952e\u76d8\u65b9\u5f0f", gui_.theme.dim, gui_.font_small);
        int kp = gui_.combo("editexec-km", { rx, y, rw, y + 24 },
                            { L"seize", L"sendmessage", L"postmessage", L"legacyevent" },
                            edit_end_km_);
        if (kp >= 0) edit_end_km_ = kp;
        y += 32;
    }

    {
        std::string save_err;
        {
            std::lock_guard<std::mutex> lk(msg_mtx_);
            save_err = edit_save_err_;
        }
        if (edit_saving_) {
            gui_.text(lx, card.bottom - 72, L"\u4fdd\u5b58\u4e2d\u2026", gui_.theme.primary, gui_.font_small);
        } else if (!save_err.empty()) {
            gui_.text_clipped({ lx, card.bottom - 72, rw, card.bottom - 52 },
                              gui::widen("\u4fdd\u5b58\u5931\u8d25\uff1a" + save_err),
                              gui_.theme.err, gui_.font_small);
        }
    }
    RECT del_b{ card.left + 16, card.bottom - 40, card.left + 106, card.bottom - 14 };
    RECT ok_b{ card.right - 96, card.bottom - 40, card.right - 16, card.bottom - 14 };
    RECT cancel_b{ card.right - 184, card.bottom - 40, card.right - 104, card.bottom - 14 };
    if (gui_.button("editexec-del", del_b,
                    edit_confirm_del_ ? L"\u786e\u8ba4\u5220\u9664?" : L"\u5220\u9664\u6267\u884c\u5668", 2,
                    !edit_saving_)) {
        if (!edit_confirm_del_) {
            edit_confirm_del_ = true;
        } else {
            std::string id = edit_exec_id_;
            show_edit_exec_ = false;
            action_delete_executor(id);
        }
    }
    if (gui_.button("editexec-cancel", cancel_b, L"\u53d6\u6d88", 0)) show_edit_exec_ = false;
    if (gui_.button("editexec-ok", ok_b,
                    edit_saving_ ? L"\u4fdd\u5b58\u4e2d\u2026" : L"\u4fdd\u5b58", 1, !edit_saving_))
        action_save_edit_executor();
    // 下拉必须在页脚之后绘制，否则选项会被按钮盖住
    gui_.flush_combo_popup();
}


// MaaEnd 任务名 -> 官方界面文案：直接取 interface 里 $task.X.label 解析出的 label。
// 硬编码表覆盖不全（SellProduct 的文案挂在 task.OutpostTrading.label 上），
// 所以以核心自带的 locales 为准，表只作兜底。
const std::map<std::string, std::wstring>& AutoHubWindow::end_labels() {
    std::map<std::string, std::wstring> fresh;
    std::string sig;
    {
        std::lock_guard<std::mutex> lk(snap_mtx_);
        if (auto* e = snap_.find("executors"); e && e->is_array()) {
            for (auto& x : e->items()) {
                if (x.get_str("kind", "") != "maaend") continue;
                auto* c = x.find("catalog");
                if (!c || !c->is_array()) break;
                for (auto& t : c->items()) {
                    std::string nm = t.get_str("name", "");
                    if (nm.empty()) continue;
                    sig += nm; sig += '|';
                    std::string lbl = t.get_str("label", "");
                    if (!lbl.empty()) fresh[nm] = gui::widen(lbl);
                }
                break;
            }
        }
    }
    if (!sig.empty() && sig != end_label_sig_) {
        end_label_sig_ = sig;
        end_label_ = std::move(fresh);
    }
    return end_label_;
}

std::string AutoHubWindow::task_type_name(const std::string& key) {
    size_t pos = key.find('#');
    return pos == std::string::npos ? key : key.substr(0, pos);
}

// MAA 官方任务显示名（取自 MaaWpfGui/Res/Localizations/zh-cn.xaml 的 TaskQueue.Task.*）
std::wstring AutoHubWindow::display_name(const std::string& kind, std::string task) {
    task = task_type_name(task);
    if (kind == "src") {
        static const std::map<std::string, std::wstring> kSrcNames = {
            { "Dungeon", L"每日副本" },
            { "Ornament", L"饰品提取" },
            { "DailyQuest", L"每日任务" },
            { "BattlePass", L"无名勋礼" },
            { "Assignment", L"委托" },
            { "DataUpdate", L"仪表盘更新" },
            { "Freebies", L"白嫖奖励" },
            { "Weekly", L"历战余响" },
            { "Rogue", L"模拟宇宙" },
            { "Daemon", L"剧情连点器" },
            { "PlannerScan", L"角色养成规划" },
            { "Start", L"启动游戏" },
            { "Stop", L"关闭游戏" },
            { "Restart", L"重启游戏" },
        };
        auto it = kSrcNames.find(task);
        if (it != kSrcNames.end()) return it->second;
        return gui::widen(task);
    }
    if (kind == "maa") {
        if (task == "StartUp") return L"\u5f00\u59cb\u5524\u9192";
        if (task == "CloseDown") return L"\u5173\u95ed\u6e38\u620f";
        if (task == "Fight") return L"\u7406\u667a\u4f5c\u6218";
        if (task == "Infrast") return L"\u57fa\u5efa\u6362\u73ed";
        if (task == "Recruit") return L"\u81ea\u52a8\u516c\u62db";
        if (task == "Mall") return L"\u4fe1\u7528\u6536\u652f";
        if (task == "Award") return L"\u9886\u53d6\u5956\u52b1";
        if (task == "Roguelike") return L"\u81ea\u52a8\u8089\u9e3d";
        if (task == "Copilot") return L"\u81ea\u52a8\u6284\u4f5c\u4e1a";
        if (task == "Depot") return L"\u4ed3\u5e93\u8bc6\u522b";
        if (task == "OperBox") return L"\u5e72\u5458\u8bc6\u522b";
        if (task == "Reclamation") return L"\u751f\u606f\u6f14\u7b97";
        if (task == "Custom") return L"\u81ea\u5b9a\u4efb\u52a1";
        if (task == "OperProgress") return L"\u5e72\u5458\u517b\u6210";
        if (task == "UserDataUpdate") return L"\u66f4\u65b0\u6570\u636e";
        if (task == "DepotMaintain") return L"\u5e93\u5b58\u4fdd\u6301";
        if (task == "SwitchTheme") return L"\u66f4\u6362\u4e3b\u9898";
    } else {
        auto& lm = end_labels();
        auto li = lm.find(task);
        if (li != lm.end()) return li->second;
        if (task == "AccountSwitch") return L"🔑自动切换账号";
        if (task == "AdbAutoFightTest") return L"🧪战斗测试";
        if (task == "AeroSalvage") return L"🎈浮空回收";
        if (task == "AndroidOpenGame") return L"🎮打开游戏（安卓端）";
        if (task == "AutoCollect") return L"🧺自动采集";
        if (task == "AutoDeliveryPreferZipline") return L"送货时优先使用滑索";
        if (task == "AutoDeliveryRiskAcknowledgement") return L"我已知悉可能的后果";
        if (task == "AutoEcoFarm") return L"🌾生态农场";
        if (task == "AutoEssence") return L"🎱基质刷取";
        if (task == "AutoSell") return L"💰售卖弹性物资";
        if (task == "AutoStockStaple") return L"🏪购买稳定物资";
        if (task == "AutoStockpile") return L"📦自动囤货";
        if (task == "BakerEntry") return L"💬会话消息嘴替";
        if (task == "BatchAddFriends") return L"👥批量添加好友";
        if (task == "BatchDeleteFriends") return L"🗑️批量删除好友";
        if (task == "BatchUseDetector") return L"🧭批量探测器";
        if (task == "ClaimSimulationRewards") return L"📦领取模拟空间奖励";
        if (task == "CloseGame") return L"❌关闭游戏（安卓端）";
        if (task == "CloseGamePC") return L"❌关闭游戏（PC）";
        if (task == "Crafting") return L"🧪简易制作";
        if (task == "CreditShopping") return L"🛍️信用点购物";
        if (task == "DailyRewards") return L"📅日常奖励领取";
        if (task == "DecomposeWeaponEssence") return L"分解武器基质";
        if (task == "DeliveryJobs") return L"🚚转交委托";
        if (task == "DevTest") return L"🧪开发测试";
        if (task == "DijiangRewards") return L"🎁基建任务";
        if (task == "EnvironmentMonitoring") return L"🌿环境监测";
        if (task == "EssenceFilter") return L"🔒基质筛选锁定";
        if (task == "GearAssembly") return L"🔧装备制造";
        if (task == "GiftOperator") return L"🎁赠送干员礼物";
        if (task == "ImportBluePrints") return L"📐一键导入蓝图";
        if (task == "IntelArchive") return L"📁情报档案库";
        if (task == "ItemTransfer") return L"🐌库存转移";
        if (task == "LaunchGameLinux") return L"启动游戏（Linux）";
        if (task == "LevelUpOperator") return L"📈干员升级";
        if (task == "OutpostTrading") return L"🛒据点交易";
        if (task == "ProtocolSpace") return L"⚔️协议空间";
        if (task == "PullCountCalculator") return L"🧮抽数计算";
        if (task == "PuzzleSolver") return L"🧩解拼图";
        if (task == "ReadAllWiki") return L"📖百科已读";
        if (task == "RealTimeTask") return L"🤖实时开荒辅助";
        if (task == "ReceiveProdManual") return L"🌾简制手册领取";
        if (task == "ResourceRecycleStation") return L"🦉资源回收站";
        if (task == "SanityExtractor") return L"💾萃取理智";
        if (task == "SeizeDeliveryJobs") return L"🏍️抢委托送货";
        if (task == "SeizeDeliveryJobsCommissionSource") return L"委托接收点";
        if (task == "SeizeDeliveryJobsDeliveryPointOriginLodespring") return L"矿脉源区送货点";
        if (task == "SeizeDeliveryJobsDeliveryPointOriginiumSciencePark") return L"源石研究园送货点";
        if (task == "SeizeDeliveryJobsDeliveryPointPowerPlateau") return L"供能高地送货点";
        if (task == "SeizeDeliveryJobsDeliveryPointTestArea") return L"试验园区送货点";
        if (task == "SeizeDeliveryJobsDeliveryPointWulingCity") return L"武陵城送货点";
        if (task == "SeizeDeliveryJobsPostProcessing") return L"抢单结束后的操作";
        if (task == "SeizeDeliveryJobsRefreshLimit") return L"抢单刷新次数上限";
        if (task == "SeizeDeliveryJobsRepeatCount") return L"送货次数";
        if (task == "SeizeDeliveryJobsReward") return L"接取价格不低于：";
        if (task == "SeizeDeliveryJobsSpecifyDeliveryPoint") return L"指定送货点";
        if (task == "SharedZiplineDelete") return L"✂️删除共享滑索";
        if (task == "SimpleProductionBatch") return L"🔨批量简易制作";
        if (task == "StashBackpack") return L"🎒存放背包";
        if (task == "SwitchTeam") return L"🔄切换编队";
        if (task == "TrialOfSwordmancy") return L"🗡️选剑演武";
        if (task == "UmbralMonument") return L"🗿影拓丰碑";
        if (task == "VisitFriends") return L"🤝拜访好友";
        if (task == "WeaponUpgrade") return L"🔫升级武器";
        if (task == "WebEvent202605") return L"🎁自动共贺庆典网页活动";
        if (task == "ZiplineImport") return L"🚡导入/更新滑索坐标";
    }
    return gui::widen(task);
}

// 「添加新任务」浮层：勾选要显示在左列的任务（官方左列仅显示用户添加的任务）
void AutoHubWindow::draw_add_task_overlay(RECT area, const std::string& id,
                                         const std::string& kind, bool busy) {
    // 模态遮罩：把底下的内容压暗（AlphaBlend 常亮混合），不是实心纯黑。
    // frame 是 content 内缩 10/8/10/12 的矩形，外扩 20 后正好盖住顶栏以下的整块 body，
    // 不留 20px 亮边；左侧栏与顶部页签仍保持可操作（页面内模态）。
    RECT mask{ area.left - 20, area.top - 20, area.right + 20, area.bottom + 20 };
    gui_.scrim(mask);
    RECT card{ area.left + 24, area.top + 16, area.right - 24, area.bottom - 16 };
    gui_.round_rect(card, gui_.theme.panel, gui_.theme.border, 4);

    gui_.text(card.left + 16, card.top + 14, L"添加新任务",
              gui_.theme.text, gui_.font_title);
    gui_.text(card.left + 16, card.top + 40,
              L"＋ 添加一个任务实例；勾选框控制该类型显示或隐藏",
              gui_.theme.dim, gui_.font_small);

    RECT close_btn{ card.right - 76, card.top + 12, card.right - 16, card.top + 36 };
    if (gui_.button("addtask-close", close_btn, L"\u5173\u95ed", 0)) {
        show_add_task_ = false;
        return;
    }
    // r32：点卡片外区域即关闭——关闭按钮失灵时这是唯一出口（否则整页输入被锁死）
    if (modal_open_prev_ && gui_.input().pressed && !gui_.hovered(card)) {
        show_add_task_ = false;
        return;
    }

    // 搜索框
    RECT search{ card.left + 16, card.top + 62, card.right - 16, card.top + 88 };
    gui_.text_input("addtask-search", search, add_task_filter_, L"\u641c\u7d22\u4efb\u52a1\u540d\u2026");

    // 任务清单（可滚动）：右侧 ＋ 只新增一个实例，左侧勾选框只控制类型显隐。
    std::vector<mj::Value> all = add_builtin_maa_tasks(kind, catalog_of(kind));
    // 首次打开先把 legacy 的“显示全部”固化成当前队列，之后任何勾选都不会
    // 误把整个 catalog 插进 task_list_。
    if (!all.empty() && task_list_.find(id) == task_list_.end()) {
        for (auto& entry : ordered_task_entries(id, all))
            task_list_[id].insert(entry.first);
    }
    RECT list_r{ card.left + 16, card.top + 96, card.right - 16, card.bottom - 16 };
    const int list_content_r = list_r.right - 10;   // 右侧留给滚动条，＋ 按钮与分组计数不压滑块
    const int row_h = 28;
    const int group_h = 26;
    const bool grouped = kind == "maaend" || kind == "src";
    const std::vector<mj::Value> groups = grouped ? task_groups_of(id) : std::vector<mj::Value>{};
    std::vector<int> idxs;
    for (int i = 0; i < (int)all.size(); ++i) {
        std::string nm = all[(size_t)i].get_str("name", "");
        if (!add_task_filter_.empty()) {
            std::wstring dn = display_name(kind, nm);
            std::string dn8 = util::wide_to_utf8(dn);
            if (dn8.find(add_task_filter_) == std::string::npos
                && nm.find(add_task_filter_) == std::string::npos) continue;
        }
        idxs.push_back(i);
    }
    auto& collapsed_groups = task_group_collapsed_[id];
    std::vector<TaskGroupRow> rows;
    if (grouped) {
        auto spec_of = [&](int i) -> const mj::Value& { return all[(size_t)i]; };
        rows = build_task_group_rows(idxs, spec_of, groups, collapsed_groups,
                                     /*hide_empty=*/!add_task_filter_.empty());
    } else {
        for (int idx : idxs) rows.push_back(TaskGroupRow{ false, "", L"", 0, idx });
    }
    auto orow_h = [&](const TaskGroupRow& r) { return r.header ? group_h : row_h; };
    int total_h = 4;
    for (auto& r : rows) total_h += orow_h(r);
    gui_.begin_scroll(list_r, total_h + 8, scroll_["addtask-list"]);
    int y = list_r.top + 4 - (int)scroll_["addtask-list"];
    for (size_t ri = 0; ri < rows.size(); ++ri) {
        const TaskGroupRow& row = rows[ri];
        const int rh = orow_h(row);
        if (y + rh < list_r.top) { y += rh; continue; }
        // 只画完整落在裁剪区内的行，避免首屏/滚动末端把复选框、文字或 ＋ 按钮切成半截
        const int row_bottom = y + (row.header ? rh - 1 : row_h - 4);
        if (row_bottom > list_r.bottom) break;
        if (row.header) {
            // 官方预置分组标题行（可折叠）
            RECT hr{ list_r.left, y, list_content_r, y + rh - 1 };
            const bool hov = gui_.input().mouse.x >= hr.left && gui_.input().mouse.x < hr.right
                          && gui_.input().mouse.y >= hr.top && gui_.input().mouse.y < hr.bottom;
            const bool collapsed = collapsed_groups.count(row.group) > 0;
            if (hov) gui_.round_rect(hr, gui_.theme.hover, gui_.theme.hover, 4);
            gui_.icon_chevron({ hr.left + 4, y + (rh - 16) / 2, hr.left + 20, y + (rh + 16) / 2 },
                              gui_.theme.dim, !collapsed);
            gui_.text_clipped({ hr.left + 24, y + 5, hr.right - 44, y + rh - 3 }, row.title,
                              gui_.theme.accent_text, gui_.font_small);
            gui_.text_clipped({ hr.right - 40, y + 5, hr.right - 8, y + rh - 3 },
                              std::to_wstring(row.count), gui_.theme.dim, gui_.font_small);
            if (hov && gui_.input().pressed) {
                if (collapsed) collapsed_groups.erase(row.group);
                else collapsed_groups.insert(row.group);
            }
            y += rh;
            continue;
        }
        const std::string nm = all[(size_t)row.idx].get_str("name", "");
        bool shown = false;
        for (const auto& key : task_list_[id]) {
            if (task_type_name(key) == nm) { shown = true; break; }
        }
        CheckState st = shown ? CheckState::On : CheckState::Off;
        RECT row_rect{ list_r.left, y, list_content_r - 32, y + row_h - 4 };
        bool visibility_changed = gui_.checkbox3(("atc-" + id + "-" + nm).c_str(), row_rect,
                           display_name(kind, nm), st, nullptr, true, !busy);
        if (visibility_changed && st != CheckState::Once) {
            if (st == CheckState::On) {
                if (!shown) task_list_[id].insert(nm);
            } else {
                for (auto it = task_list_[id].begin(); it != task_list_[id].end(); ) {
                    if (task_type_name(*it) == nm) it = task_list_[id].erase(it);
                    else ++it;
                }
            }
            save_task_list();
        }
        RECT add_b{ list_content_r - 28, y, list_content_r, y + row_h - 4 };
        if (gui_.button(("atc-add-" + id + "-" + nm).c_str(), add_b, L"＋", 0, !busy)) {
            add_task_instance(id, nm);
        }
        y += rh;
    }
    gui_.end_scroll();
}

// 持久化任务列表（state/task-lists.json）
// 完成后动作设置（官方 TaskQueue.PostAction.*）
// 全部任务执行完后的收尾动作：返回主屏/退出游戏/退出模拟器/退出 MAA/锁屏/睡眠/休眠/关机
void AutoHubWindow::draw_post_action(RECT area, const std::string& id) {
    // 与「添加新任务」一致：盖住顶栏以下的整块 body，避免内容区四周出现 20px 亮边
    RECT mask{ area.left - 20, area.top - 20, area.right + 20, area.bottom + 20 };
    gui_.scrim(mask);
    RECT card{ area.left + 60, area.top + 40, area.right - 60, area.bottom - 40 };
    gui_.round_rect(card, gui_.theme.panel, gui_.theme.border, 4);

    gui_.text(card.left + 16, card.top + 14, L"\u5b8c\u6210\u540e\u52a8\u4f5c\u8bbe\u7f6e",
              gui_.theme.text, gui_.font_title);
    gui_.text(card.left + 16, card.top + 40,
              L"\u5168\u90e8\u4efb\u52a1\u6267\u884c\u5b8c\u6210\u540e\u7684\u6536\u5c3e\u52a8\u4f5c",
              gui_.theme.dim, gui_.font_small);
    RECT close_btn{ card.right - 76, card.top + 12, card.right - 16, card.top + 36 };
    if (gui_.button("postaction-close", close_btn, L"\u5173\u95ed", 0)) {
        show_post_action_ = false;
        return;
    }
    // r32：点卡片外区域即关闭（与右键菜单一致）。按钮失灵时这是唯一可用出口。
    // modal_open_prev_ 挡住「本帧刚用齿轮打开」的那次按下，避免开了立刻又关。
    if (modal_open_prev_ && gui_.input().pressed && !gui_.hovered(card)) {
        show_post_action_ = false;
        return;
    }

    mj::Value p;
    {
        std::lock_guard<std::mutex> lk(pa_mtx_);
        p = post_action_[id];
    }
    auto getb = [&](const char* k) -> bool {
        auto* v = p.find(k);
        return v ? v->as_bool() : false;
    };

    const std::string pa_kind = kind_of(id);
    const bool is_end = (pa_kind == "maaend");
    const bool is_src = (pa_kind == "src");
    const bool hide_maa_only = is_end || is_src;
    int y = card.top + 70;
    const int row_h = 30;
    struct Item { const char* key; const wchar_t* label; const wchar_t* tip; bool maa_only; };
    const Item items[] = {
        { "back_to_android_home", L"\u8fd4\u56de \u6a21\u62df\u5668 \u4e3b\u5c4f\u5e55", nullptr, true },
        { "exit_arknights",
          is_src ? L"\u9000\u51fa \u661f\u7a79\u94c1\u9053"
                 : (is_end ? L"\u9000\u51fa \u7ec8\u672b\u5730" : L"\u9000\u51fa \u660e\u65e5\u65b9\u821f"),
          nullptr, false },
        { "exit_emulator",        L"\u9000\u51fa \u6a21\u62df\u5668", nullptr, true },
        { "exit_self",
          (is_end || is_src) ? L"\u9000\u51fa AutoHub" : L"\u9000\u51fa MAA",
          nullptr, false },
        { "lock_screen",          L"\u9501\u5c4f",
          hide_maa_only
              ? L"\u52fe\u9009\u540e\uff0c\u4ec5\u5f53\u6ca1\u6709\u5176\u4ed6\u5b9e\u4f8b\u8fd0\u884c\u65f6\u624d\u4f1a\u6267\u884c"
              : L"\u52fe\u9009\u540e\uff0c\u4ec5\u5f53\u6ca1\u6709\u5176\u4ed6 MAA \u5b9e\u4f8b\u8fd0\u884c\u65f6\u624d\u4f1a\u6267\u884c",
          false },
        { "sleep",                L"\u7761\u7720", nullptr, false },
        { "hibernate",            L"\u4f11\u7720",
          L"\u9700\u5728 Windows \u7535\u6e90\u9009\u9879\u4e2d\u542f\u7528\u4f11\u7720\u529f\u80fd\uff0c\u5426\u5219\u8be5\u529f\u80fd\u65e0\u6548\u3002",
          false },
        { "shutdown",             L"\u5173\u673a", nullptr, false },
        { "once",                 L"\u4ec5\u6267\u884c\u4e00\u6b21", L"\u6267\u884c\u540e\u81ea\u52a8\u6e05\u7a7a\u5f53\u524d\u5b8c\u6210\u540e\u52a8\u4f5c", false },
        { "if_no_other_maa",       L"\u4ec5\u5f53\u6ca1\u6709\u5176\u4ed6 MAA \u8fd0\u884c\u65f6",
          L"\u950e\u5c4f\u3001\u7761\u7720\u3001\u4f11\u7721\u548c\u5173\u673a\u7b49\u5173\u6739\u52a8\u4f5c\u5c06\u7b49\u5f85\u5176\u4ed6\u5b9e\u4f8b\u7ed3\u675f", false },
        { "skip_on_error",         L"\u4efb\u52a1\u5931\u8d25\u65f6\u8df3\u8fc7",
          L"\u5931\u8d25\u6216\u90e8\u5206\u5b8c\u6210\u65f6\u4e0d\u6267\u884c\u8fd9\u4e9b\u6536\u5c3e\u52a8\u4f5c", false },
    };
    bool pa_dirty = false;
    RECT pa_list{ card.left + 16, y, card.right - 16, card.bottom - 52 };
    if (pa_list.bottom < pa_list.top + 40) pa_list.bottom = pa_list.top + 40;
    const int pa_content_r = pa_list.right - 10;   // 右侧滚动条槽，行与说明不压滑块
    int pa_content_h = 20;                         // 上下留白；按实际显示的条目计算，End 变体不再多滚 60px
    for (auto& it : items)
        if (!(hide_maa_only && it.maa_only)) pa_content_h += row_h + (it.tip ? 16 : 0);
    gui_.begin_scroll(pa_list, pa_content_h, scroll_["post-action"]);
    y = pa_list.top - (int)scroll_["post-action"];
    for (auto& it : items) {
        if (hide_maa_only && it.maa_only) continue;
        const int ih = row_h + (it.tip ? 16 : 0);
        // 整项放不下就停，避免把下一项复选框顶部切成 2px 弧线
        if (y + ih > pa_list.bottom) break;
        CheckState st = getb(it.key) ? CheckState::On : CheckState::Off;
        RECT r{ card.left + 20, y, pa_content_r, y + 22 };
        bool touched = gui_.checkbox3(("pa-" + id + "-" + it.key).c_str(), r, it.label, st);
        bool on = st == CheckState::On;
        if (touched || on != getb(it.key)) {   // r24 P0：只在真正改动时更新并落盘
            p.set(it.key, on);
            pa_dirty = true;
        }
        y += row_h;
        if (it.tip) {
            gui_.tip_line(card.left + 44, y - 6, pa_content_r, it.tip);
            y += 16;
        }
    }
    gui_.end_scroll();
    RECT clear_b{ card.right - 96, card.bottom - 40, card.right - 20, card.bottom - 14 };
    if (gui_.button("postaction-clear", clear_b, L"\u6e05\u7a7a\u5168\u90e8", 2)) {
        p = mj::Value::object();
        pa_dirty = true;
    }
    if (pa_dirty) {
        {
            std::lock_guard<std::mutex> lk(pa_mtx_);
            post_action_[id] = p;
        }
        save_post_action(id);
    }
}

// MaaEnd「官方预设队列」浮层：读取 MaaEndCore tasks/preset 的 4 套预设，
// 展示名称/说明/任务数并用「一键替换」覆盖当前队列（含顺序、勾选与 option 覆盖值）。
void AutoHubWindow::draw_preset_overlay(RECT area, const std::string& id, bool busy) {
    RECT mask{ area.left - 20, area.top - 20, area.right + 20, area.bottom + 20 };
    gui_.scrim(mask);
    RECT card{ area.left + 24, area.top + 16, area.right - 24, area.bottom - 16 };
    gui_.round_rect(card, gui_.theme.panel, gui_.theme.border, 4);

    gui_.text(card.left + 16, card.top + 14, L"\u5b98\u65b9\u9884\u8bbe\u961f\u5217",
              gui_.theme.text, gui_.font_title);
    gui_.text(card.left + 16, card.top + 40,
              L"\u4f7f\u7528 MaaEndCore \u5185\u7f6e\u4efb\u52a1\u9884\u8bbe\uff0c\u4e00\u952e\u66ff\u6362\u5f53\u524d\u961f\u5217\uff08\u542b\u987a\u5e8f\u3001\u52fe\u9009\u4e0e\u9009\u9879\uff09",
              gui_.theme.dim, gui_.font_small);
    RECT close_btn{ card.right - 76, card.top + 12, card.right - 16, card.top + 36 };
    if (gui_.button("preset-close", close_btn, L"\u5173\u95ed", 0)) {
        show_preset_modal_ = false;
        return;
    }
    if (modal_open_prev_ && gui_.input().pressed && !gui_.hovered(card)) {
        show_preset_modal_ = false;
        return;
    }

    std::vector<mj::Value> presets = task_presets_of(id);
    RECT grid{ card.left + 16, card.top + 68, card.right - 16, card.bottom - 16 };
    if (presets.empty()) {
        gui_.text(grid.left, grid.top + 8,
                  L"\u5b98\u65b9\u9884\u8bbe\u5c1a\u672a\u52a0\u8f7d\uff08\u7b49\u5f85 MaaEnd \u6838\u5fc3\u76ee\u5f55\u5c31\u7eea\uff09",
                  gui_.theme.dim, gui_.font);
        return;
    }
    const int gap = 12;
    const int cols = 2;
    const int rows = ((int)presets.size() + cols - 1) / cols;
    int tw = (grid.right - grid.left - gap) / cols;
    int th = (grid.bottom - grid.top - gap * (rows - 1)) / rows;
    if (th > 210) th = 210;
    if (tw < 160) tw = 160;
    if (th < 120) th = 120;
    for (size_t pi = 0; pi < presets.size(); ++pi) {
        const mj::Value& p = presets[pi];
        int col = (int)pi % cols, row = (int)pi / cols;
        RECT tr{ grid.left + col * (tw + gap), grid.top + row * (th + gap),
                 grid.left + col * (tw + gap) + tw, grid.top + row * (th + gap) + th };
        bool hov = gui_.hovered(tr);
        gui_.round_rect(tr, hov ? gui_.theme.hover : gui_.theme.card_bg_soft,
                        gui_.theme.border, 4);
        const std::string pname = p.get_str("name", "");
        const std::string label8 = p.get_str("label", pname);
        const std::wstring label = gui::widen(label8.empty() ? pname : label8);
        const mj::Value* ts = p.find("tasks");
        int total = 0, enabled_n = 0;
        if (ts && ts->is_array()) {
            for (auto& t : ts->items()) {
                if (!t.is_object()) continue;
                ++total;
                if (t.get_bool("enabled", true)) ++enabled_n;
            }
        }
        std::wstring meta = std::to_wstring(total) + L" \u9879\u4efb\u52a1 \u00b7 "
                          + std::to_wstring(enabled_n) + L" \u9879\u52fe\u9009";
        int mw = gui_.text_size(meta, gui_.font_small).cx;
        gui_.text_clipped({ tr.left + 14, tr.top + 12, tr.right - 14, tr.top + 34 },
                          label, gui_.theme.accent_text, gui_.font_bold);
        if (tr.right - 14 - mw > tr.left + 90)
            gui_.text(tr.right - 14 - mw, tr.top + 14, meta, gui_.theme.dim, gui_.font_small);
        std::wstring desc = gui::widen(p.get_str("description", ""));
        gui_.text_clipped({ tr.left + 14, tr.top + 42, tr.right - 14, tr.top + 60 },
                          desc.empty() ? L"\u5b98\u65b9\u9884\u8bbe\u961f\u5217" : desc,
                          gui_.theme.dim, gui_.font_small);
        // 预览：按官方顺序列出已启用任务（最多 4 个，超出以省略号截断）
        std::wstring preview = L"\u542f\u7528\uff1a";
        int shown = 0;
        if (ts && ts->is_array()) {
            for (auto& t : ts->items()) {
                if (!t.is_object() || !t.get_bool("enabled", true)) continue;
                std::string tn = t.get_str("name", "");
                if (tn.empty()) continue;
                if (shown) preview += L" \u00b7 ";
                preview += display_name("maaend", tn);
                if (++shown >= 4) break;
            }
        }
        if (shown == 0) preview += L"\u65e0";
        else if (enabled_n > shown) preview += L" \u2026";
        gui_.text_clipped({ tr.left + 14, tr.top + 70, tr.right - 14, tr.top + 90 },
                          preview, gui_.theme.text, gui_.font_small);
        if (busy) {
            gui_.text(tr.left + 14, tr.bottom - 32,
                      L"\u6267\u884c\u4e2d\uff0c\u7ed3\u675f\u540e\u53ef\u66ff\u6362",
                      gui_.theme.warn, gui_.font_small);
        }
        RECT br{ tr.right - 118, tr.bottom - 38, tr.right - 14, tr.bottom - 10 };
        if (gui_.button(("preset-apply-" + pname).c_str(), br, L"\u4e00\u952e\u66ff\u6362", 1, !busy)) {
            if (apply_maaend_preset(id, p, true)) show_preset_modal_ = false;
            return;
        }
    }
}

// 完成后动作的人类可读描述（对应官方 PostActionSetting.ActionDescription）
std::wstring AutoHubWindow::post_action_desc(const std::string& id) {
    const std::string pa_kind = kind_of(id);
    const bool is_end = (pa_kind == "maaend");
    const bool is_src = (pa_kind == "src");
    const bool hide_maa_only = is_end || is_src;
    mj::Value p;
    {
        std::lock_guard<std::mutex> lk(pa_mtx_);
        auto it = post_action_.find(id);
        if (it == post_action_.end()) return L"\u5b8c\u6210\u540e\u65e0\u52a8\u4f5c";
        p = it->second;
    }
    auto on = [&](const char* k) {
        auto* v = p.find(k);
        return v ? v->as_bool() : false;
    };
    std::wstring out;
    auto add = [&](const wchar_t* s) {
        if (!out.empty()) out += L"\u3001";
        out += s;
    };
    if (!hide_maa_only && on("back_to_android_home")) add(L"\u8fd4\u56de\u4e3b\u5c4f\u5e55");
    if (on("exit_arknights")) add(is_src ? L"\u9000\u51fa\u661f\u7a79\u94c1\u9053"
                                        : (is_end ? L"\u9000\u51fa\u7ec8\u672b\u5730" : L"\u9000\u51fa\u6e38\u620f"));
    if (!hide_maa_only && on("exit_emulator")) add(L"\u9000\u51fa\u6a21\u62df\u5668");
    if (on("exit_self")) add((is_end || is_src) ? L"\u9000\u51fa AutoHub" : L"\u9000\u51fa MAA");
    if (on("lock_screen")) add(L"\u9501\u5c4f");
    if (on("sleep")) add(L"\u7761\u7720");
    if (on("hibernate")) add(L"\u4f11\u7720");
    if (on("shutdown")) add(L"\u5173\u673a");
    if (out.empty()) return L"\u5b8c\u6210\u540e\u65e0\u52a8\u4f5c";
    if (on("once")) add(L"\u4ec5\u4e00\u6b21");
    if (on("skip_on_error")) add(L"\u5931\u8d25\u8df3\u8fc7");
    if (on("if_no_other_maa")) add(L"\u4ed6\u4eba\u8fd0\u884c\u65f6\u4e0d\u6267\u884c\u5173\u952e\u52a8\u4f5c");
    return L"\u5b8c\u6210\u540e\uff1a" + out;
}

// 持久化完成后动作（state/post-actions.json）
void AutoHubWindow::save_post_action(const std::string& id) {
    (void)id;  // post-actions.json 为全局存储；带 id 的签名是 API 一致性预留
    mj::Value v = mj::Value::object();
    {
        std::lock_guard<std::mutex> lk(pa_mtx_);
        for (auto& kv : post_action_) v.set(kv.first, kv.second);
    }
    util::write_file(util::data_sub("state") + "\\post-actions.json",
                     mj::Value::dump_pretty(v));
}

void AutoHubWindow::load_post_action() {
    std::string content;
    if (!util::read_file(util::data_sub("state") + "\\post-actions.json", content)) return;
    mj::Value v;
    if (!mj::try_parse(content, v)) return;
    std::lock_guard<std::mutex> lk(pa_mtx_);
    for (auto& kv : v.members()) {
        if (kv.second.is_object()) post_action_[kv.first] = kv.second;
    }
}

mj::Value AutoHubWindow::post_action_copy(const std::string& id) {
    std::lock_guard<std::mutex> lk(pa_mtx_);
    auto it = post_action_.find(id);
    return it == post_action_.end() ? mj::Value::object() : it->second;
}

void AutoHubWindow::save_task_list() {
    mj::Value v = mj::Value::object();
    for (auto& kv : task_list_) {
        mj::Value arr = mj::Value::array();
        std::set<std::string> emitted;
        auto order_it = task_order_.find(kv.first);
        if (order_it != task_order_.end() && !order_it->second.empty()) {
            // task_order_ 是完整队列的权威顺序（配置导入、拖拽共用）。
            for (const auto& key : order_it->second) {
                if (kv.second.count(key) && emitted.insert(key).second) arr.push(key);
            }
        } else {
            auto entries = ordered_task_entries(kv.first,
                add_builtin_maa_tasks(kind_of(kv.first), catalog_of(kind_of(kv.first))));
            for (auto& entry : entries)
                if (kv.second.count(entry.first) && emitted.insert(entry.first).second)
                    arr.push(entry.first);
        }
        // 目录尚未加载或新核心下线任务也不能把队列项静默丢掉。
        for (const auto& key : kv.second)
            if (emitted.insert(key).second) arr.push(key);
        v.set(kv.first, std::move(arr));
    }
    write_json_atomic(util::data_sub("state") + "\\task-lists.json", v);
}

void AutoHubWindow::load_task_list() {
    std::string content;
    if (!util::read_file(util::data_sub("state") + "\\task-lists.json", content)) return;
    mj::Value v;
    if (!mj::try_parse(content, v)) return;
    for (auto& kv : v.members()) {
        if (!kv.second.is_array()) continue;
        bool startup_seen = false;
        auto& destination = task_list_[kv.first];
        for (auto& nm : kv.second.items()) {
            if (!nm.is_string() || nm.as_string().empty()) continue;
            std::string key = nm.as_string();
            if (task_type_name(key) == "StartUp") {
                if (startup_seen) continue;
                startup_seen = true;
                key = "StartUp";
            }
            destination.insert(key);
        }
    }
}

// 左列勾选状态：官方 MAA 会记住队列勾选，重启后恢复上次的运行组合
void AutoHubWindow::save_task_checks() {
    mj::Value v = mj::Value::object();
    for (auto& kv : task_checks_) {
        mj::Value arr = mj::Value::array();
        for (auto& nm : kv.second) arr.push(nm);
        v.set(kv.first, std::move(arr));
    }
    write_json_atomic(util::data_sub("state") + "\\task-checks.json", v);
}

// 依据当前可见任务重建勾选记录并落盘
void AutoHubWindow::sync_task_checks(const std::string& id,
                                    const std::vector<std::pair<std::string, mj::Value>>& tasks) {
    auto& cs = task_checks_[id];
    cs.clear();
    auto it = task_ui_.find(id);
    if (it == task_ui_.end()) { save_task_checks(); return; }
    for (auto& entry : tasks) {
        const std::string& key = entry.first;
        auto jt = it->second.find(key);
        if (jt != it->second.end() && jt->second.checked) cs.insert(key);
    }
    save_task_checks();
}

void AutoHubWindow::load_task_checks() {
    std::string content;
    if (!util::read_file(util::data_sub("state") + "\\task-checks.json", content)) return;
    mj::Value v;
    if (!mj::try_parse(content, v)) return;
    for (auto& kv : v.members()) {
        if (!kv.second.is_array()) continue;
        auto& destination = task_checks_[kv.first];
        for (auto& nm : kv.second.items()) {
            if (nm.is_string()) destination.insert(nm.as_string());
        }
    }
}

// 任务项右键菜单（官方 ContextMenu：单次运行 / 从此处运行 / 重命名 / 复制 / 移出列表）
void AutoHubWindow::draw_task_ctx_menu() {
    if (!ctx_menu_open_) return;
    mj::Value ex;
    find_executor(ctx_menu_exec_, ex);
    bool busy = is_exec_busy(ctx_menu_exec_, ex);
    const int w = 168, row_h = 30;
    struct Item { const wchar_t* label; const char* cmd; };
    const Item items[] = {
        { L"\u5355\u6b21\u8fd0\u884c",     "run_once" },
        { L"\u4ece\u6b64\u5904\u8fd0\u884c", "run_from" },
        { L"\u590d\u5236",                 "copy" },
        { L"\u91cd\u547d\u540d",           "rename" },
        { L"\u79fb\u51fa\u5217\u8868",     "remove" },
    };
    int h = (int)(sizeof(items) / sizeof(items[0])) * row_h + 8;
    RECT menu{ ctx_menu_x_, ctx_menu_y_, ctx_menu_x_ + w, ctx_menu_y_ + h };
    // 防止超出窗口
    RECT cl = logical_client_rect();
    if (menu.right > cl.right) { int d = menu.right - cl.right; menu.left -= d; menu.right -= d; }
    if (menu.bottom > cl.bottom) { int d = menu.bottom - cl.bottom; menu.top -= d; menu.bottom -= d; }

    // 遮罩：点击菜单外任意处关闭
    if (gui_.input().pressed
        && !(gui_.input().mouse.x >= menu.left && gui_.input().mouse.x < menu.right
             && gui_.input().mouse.y >= menu.top && gui_.input().mouse.y < menu.bottom)) {
        ctx_menu_open_ = false;
        renaming_task_.clear();
        return;
    }

    gui_.round_rect(menu, gui_.theme.panel, gui_.theme.border, 4);
    int y = menu.top + 4;
    for (auto& it : items) {
        RECT row{ menu.left + 4, y, menu.right - 4, y + row_h - 4 };
        bool hov = !busy && gui_.input().mouse.x >= row.left && gui_.input().mouse.x < row.right
                && gui_.input().mouse.y >= row.top && gui_.input().mouse.y < row.bottom;
        if (hov) gui_.round_rect(row, gui_.theme.hover, gui_.theme.hover, 3);
        gui_.text(row.left + 10, row.top + 6, it.label,
                  busy ? gui_.theme.disabled_text : gui_.theme.text, gui_.font);
        if (hov && gui_.input().pressed) {
            std::string cmd = it.cmd;
            std::string id = ctx_menu_exec_;
            std::string task = ctx_menu_task_;
            ctx_menu_open_ = false;
            if (cmd == "run_once") {
                mj::Value params = hub_->task_params(id, task);
                auto it2 = task_ui_.find(id);
                if (it2 != task_ui_.end()) {
                    auto t2 = it2->second.find(task);
                    if (t2 != it2->second.end()) {
                        for (auto& kv : t2->second.params) params.set(kv.first, kv.second);
                    }
                }
                params = Hub::resolve_once_params(params);
                if (task_type_name(task) == "Copilot") {
                    std::string error;
                    if (!resolve_copilot_params(id, params, error)) {
                        set_notice(error);
                        return;
                    }
                }
                std::vector<std::pair<std::string, mj::Value>> steps;
                steps.emplace_back(task_type_name(task), std::move(params));
                post_action([this, id, steps = std::move(steps)]() mutable {
                    // 与 Link Start 共用异步序列：自动连接、整轮预检、完成后动作完全一致。
                    launch_ui_sequence(id, std::move(steps), "单次运行");
                }, "单次运行");
            } else if (cmd == "run_from") {
                auto steps = collect_checked_steps(id, task);
                post_action([this, id, steps = std::move(steps)]() mutable {
                    launch_ui_sequence(id, std::move(steps), "\u4ece\u6b64\u5904\u8fd0\u884c");
                }, "\u4ece\u6b64\u5904\u8fd0\u884c");
            } else if (cmd == "rename") {
                renaming_task_ = task;
                rename_exec_ = id;
                auto it2 = task_alias_.find(id + "|" + task);
                rename_buf_ = it2 == task_alias_.end() ? "" : it2->second;
            } else if (cmd == "copy") {
                duplicate_task(id, task);
            } else if (cmd == "remove") {
                request_remove_task(id, task);
                set_notice("请确认是否删除任务");
            }
            return;
        }
        y += row_h;
    }
}

// 重命名内联编辑框（在左列对应项上覆盖一个输入框）
void AutoHubWindow::draw_rename_box(RECT area, const std::string& id) {
    if (renaming_task_.empty()) return;
    (void)area;
    RECT cl = logical_client_rect();
    // 简单实现：在屏幕中下方放一个输入条（确定与取消同列于输入框内）
    int w = 400, h = 42;
    RECT box{ (cl.right - w) / 2, cl.bottom - h - 40,
              (cl.right + w) / 2, cl.bottom - 40 };
    gui_.round_rect(box, gui_.theme.panel, gui_.theme.primary, 4);
    gui_.text(box.left + 12, box.top + 13, L"\u65b0\u540d\u79f0", gui_.theme.dim, gui_.font_small);
    RECT ir{ box.left + 64, box.top + 7, box.right - 144, box.bottom - 7 };
    gui_.text_input("rename-input", ir, rename_buf_, nullptr);
    // r32：回车即提交（纯键盘也能收尾），避免只能靠「确定」按钮
    auto commit = [this] {
        task_alias_[rename_exec_ + "|" + renaming_task_] = rename_buf_;
        save_task_alias();
        renaming_task_.clear();
    };
    RECT ok_b{ box.right - 138, box.top + 7, box.right - 76, box.bottom - 7 };
    if (gui_.button("rename-ok", ok_b, L"\u786e\u5b9a", 1)) {
        commit();
    } else if (gui_.input().vk == VK_RETURN) {
        commit();
    }
    RECT cancel_b{ box.right - 70, box.top + 7, box.right - 8, box.bottom - 7 };
    if (gui_.button("rename-cancel", cancel_b, L"\u53d6\u6d88", 0)) {
        renaming_task_.clear();
    }
}

void AutoHubWindow::save_task_alias() {
    mj::Value v = mj::Value::object();
    for (auto& kv : task_alias_) v.set(kv.first, mj::Value(kv.second));
    util::write_file(util::data_sub("state") + "\\task-alias.json",
                     mj::Value::dump_pretty(v));
}

void AutoHubWindow::load_task_alias() {
    std::string content;
    if (!util::read_file(util::data_sub("state") + "\\task-alias.json", content)) return;
    mj::Value v;
    if (!mj::try_parse(content, v)) return;
    for (auto& kv : v.members()) {
        if (kv.second.is_string()) task_alias_[kv.first] = kv.second.as_string();
    }
}

void AutoHubWindow::save_task_order() {
    mj::Value v = mj::Value::object();
    for (auto& kv : task_order_) {
        mj::Value arr = mj::Value::array();
        for (auto& nm : kv.second) arr.push(nm);
        v.set(kv.first, std::move(arr));
    }
    util::write_file(util::data_sub("state") + "\\task-order.json",
                     mj::Value::dump_pretty(v));
}

void AutoHubWindow::load_task_order() {
    std::string content;
    if (!util::read_file(util::data_sub("state") + "\\task-order.json", content)) return;
    mj::Value v;
    if (!mj::try_parse(content, v)) return;
    for (auto& kv : v.members()) {
        if (!kv.second.is_array()) continue;
        std::vector<std::string> ord;
        for (auto& nm : kv.second.items()) {
            if (nm.is_string() && !nm.as_string().empty()) ord.push_back(nm.as_string());
        }
        if (!ord.empty()) task_order_[kv.first] = std::move(ord);
    }
}

std::string AutoHubWindow::kind_of(const std::string& id) const {
    ExecutorEntry e;
    if (hub_->get_executor(id, e)) return e.kind;
    return "maa";
}

std::string AutoHubWindow::next_task_key(const std::string& id, const std::string& type) const {
    int used = 1;
    auto lit = task_list_.find(id);
    if (lit != task_list_.end()) {
        for (const auto& key : lit->second) {
            if (key == type) continue;
            if (key.rfind(type + "#", 0) != 0) continue;
            try { used = (std::max)(used, std::stoi(key.substr(type.size() + 1)) + 1); }
            catch (...) {}
        }
    }
    for (int n = used;; ++n) {
        std::string key = type + "#" + std::to_string(n);
        if (lit == task_list_.end() || !lit->second.count(key)) return key;
    }
}

void AutoHubWindow::add_task_instance(const std::string& id, const std::string& type) {
    if (id.empty() || type.empty()) return;
    auto& list = task_list_[id];
    bool has_type = false;
    for (const auto& key : list) {
        if (task_type_name(key) == type) { has_type = true; break; }
    }
    if (type == "StartUp" && has_type) {
        set_notice("StartUp 最多只能有一个任务实例");
        return;
    }
    std::string key = has_type ? next_task_key(id, type) : type;
    list.insert(key);
    auto& order = task_order_[id];
    auto is_close_task = [](const std::string& item) {
        std::string bt = task_type_name(item);
        return bt == "CloseDown" || bt == "CloseGame" || bt == "CloseGamePC" || bt == "Stop";
    };
    if (key != type) {
        auto pos = std::find_if(order.begin(), order.end(), [&](const std::string& item) {
            return task_type_name(item) == type;
        });
        order.insert(pos == order.end() ? order.end() : pos + 1, key);
    } else if (std::find(order.begin(), order.end(), key) == order.end()) {
        if (is_close_task(key)) {
            order.push_back(key);
        } else {
            auto close_pos = std::find_if(order.begin(), order.end(), is_close_task);
            order.insert(close_pos, key);
        }
    }
    TaskUiState& st = task_ui_[id][key];
    st.checked = true;
    task_ui_init_[id].insert(key);
    task_checks_[id].insert(key);
    save_task_list();
    save_task_order();
    save_task_checks();
    set_notice("已添加任务实例：" + type);
}

void AutoHubWindow::request_remove_task(const std::string& id, const std::string& key) {
    if (id.empty() || key.empty()) return;
    confirm_remove_exec_ = id;
    confirm_remove_task_ = key;
    defer_ui([this, id, key] {
        std::wstring message = L"确定要从任务队列中删除“"
                             + display_name(kind_of(id), key) + L"”吗？";
        if (MessageBoxW(hwnd_, message.c_str(), L"删除任务",
                        MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) == IDOK) {
            remove_task(id, key);
            set_notice("已将任务移出列表");
        }
        confirm_remove_exec_.clear();
        confirm_remove_task_.clear();
    });
}

void AutoHubWindow::duplicate_task(const std::string& id, const std::string& key) {
    auto uit = task_ui_.find(id);
    if (uit == task_ui_.end()) return;
    auto src = uit->second.find(key);
    if (src == uit->second.end()) return;
    std::string type = task_type_name(key);
    if (type == "StartUp") {
        set_notice("StartUp 最多只能有一个任务实例");
        return;
    }
    if (task_list_.find(id) == task_list_.end()) {
        for (auto& t : add_builtin_maa_tasks(kind_of(id), catalog_of(kind_of(id))))
            task_list_[id].insert(t.get_str("name", ""));
    }
    if (task_order_[id].empty()) {
        auto entries = ordered_task_entries(id,
            add_builtin_maa_tasks(kind_of(id), catalog_of(kind_of(id))));
        for (auto& entry : entries) task_order_[id].push_back(entry.first);
    }
    std::string copy_key = next_task_key(id, type);
    TaskUiState copied = src->second;
    copied.selected = true;
    src->second.selected = false;
    uit->second[copy_key] = std::move(copied);
    mj::Value copied_params = hub_->task_params(id, key);
    if (auto state = uit->second.find(copy_key); state != uit->second.end()) {
        for (auto& kv : state->second.params) copied_params.set(kv.first, kv.second);
    }
    for (auto& kv : copied_params.members())
        hub_->set_task_param(id, copy_key, kv.first, kv.second);
    task_list_[id].insert(copy_key);
    auto& order = task_order_[id];
    auto pos = std::find(order.begin(), order.end(), key);
    order.insert(pos == order.end() ? order.end() : pos + 1, copy_key);
    if (task_ui_[id][copy_key].checked) task_checks_[id].insert(copy_key);
    auto alias = task_alias_.find(id + "|" + key);
    std::string base = alias == task_alias_.end() ? type : alias->second;
    task_alias_[id + "|" + copy_key] = base + " (\u526f\u672c)";
    save_task_list();
    save_task_order();
    save_task_checks();
    save_task_alias();
    set_notice("\u5df2\u521b\u5efa\u4efb\u52a1\u526f\u672c");
}

void AutoHubWindow::remove_task(const std::string& id, const std::string& key) {
    if (task_list_.find(id) == task_list_.end()) {
        for (auto& t : add_builtin_maa_tasks(kind_of(id), catalog_of(kind_of(id))))
            task_list_[id].insert(t.get_str("name", ""));
    }
    task_list_[id].erase(key);
    auto oit = task_order_.find(id);
    if (oit != task_order_.end()) {
        oit->second.erase(std::remove(oit->second.begin(), oit->second.end(), key), oit->second.end());
    }
    task_checks_[id].erase(key);
    auto uit = task_ui_.find(id);
    if (uit != task_ui_.end()) uit->second.erase(key);
    task_alias_.erase(id + "|" + key);
    save_task_list();
    save_task_order();
    save_task_checks();
    save_task_alias();
}

// 应用 MaaEndCore 官方任务预设：替换当前执行器队列（任务集合/顺序/勾选/选项参数/别名）。
// 预设 tasks 中 enabled=false 的条目保留在列表中但不勾选，符合官方预设文件语义。
bool AutoHubWindow::apply_maaend_preset(const std::string& id, const mj::Value& preset,
                                       bool notify) {
    if (id.empty() || !preset.is_object()) return false;
    const std::string pname = preset.get_str("name", "");
    if (pname.empty()) return false;
    std::vector<mj::Value> all = add_builtin_maa_tasks("maaend", catalog_of("maaend"));
    std::set<std::string> known;
    for (auto& t : all) {
        std::string nm = t.get_str("name", "");
        if (!nm.empty()) known.insert(nm);
    }
    const mj::Value* pt = preset.find("tasks");
    if (!known.empty() && (!pt || !pt->is_array())) return false;
    // MaaEnd 在 ADB 托管模拟器上关闭游戏必须用安卓端 CloseGame（CloseGamePC 是主机端
    // 动作，会去结束主机 Endfield.exe）；官方预设里的 CloseGamePC 在 ADB 下映射为 CloseGame。
    bool adb_exec = false;
    {
        ExecutorEntry ex;
        if (hub_->get_executor(id, ex)) {
            adb_exec = !ex.emulator_id.empty()
                    || ex.connect.get_str("mode", "") == "adb"
                    || ex.config.get_path_str("connect.mode", "") == "adb";
        }
    }

    std::set<std::string> queue_set, checks;
    std::vector<std::string> order;
    mj::Value task_params = mj::Value::object();
    std::set<std::string> seen_task;
    int total = 0, enabled_n = 0, skipped = 0;
    if (pt && pt->is_array()) {
        for (auto& item : pt->items()) {
            if (!item.is_object()) continue;
            std::string name = item.get_str("name", "");
            if (name.empty()) continue;
            if (adb_exec && name == "CloseGamePC"
                && (known.empty() || known.count("CloseGame"))) name = "CloseGame";
            if (!known.empty() && !known.count(name)) { ++skipped; continue; }
            if (!seen_task.insert(name).second) continue;
            ++total;
            const bool enabled = item.get_bool("enabled", true);
            queue_set.insert(name);
            order.push_back(name);
            if (enabled) { checks.insert(name); ++enabled_n; }
            if (auto* op = item.find("option"); op && op->is_object() && !op->members().empty()) {
                mj::Value obj = mj::Value::object();
                for (auto& kv : op->members()) obj.set(kv.first, kv.second);
                task_params.set(name, std::move(obj));
            }
        }
    }
    if (order.empty()) {
        if (notify) {
            const std::string label = preset.get_str("label", pname);
            set_notice("官方预设「" + label + "」没有可在当前核心中执行的任务");
        }
        return false;
    }

    task_list_[id] = std::move(queue_set);
    task_order_[id] = order;
    task_checks_[id] = std::move(checks);
    task_ui_[id].clear();
    task_ui_init_[id].clear();
    for (const auto& key : order) {
        TaskUiState st;
        st.checked = task_checks_[id].count(key) > 0;
        task_ui_[id][key] = std::move(st);
        task_ui_init_[id].insert(key);
    }
    task_ui_seeded_[id] = true;
    // 队列替换后旧的别名/展开态/滚动位置都不再对应
    for (auto it = task_alias_.begin(); it != task_alias_.end();) {
        if (it->first.rfind(id + "|", 0) == 0) it = task_alias_.erase(it);
        else ++it;
    }
    task_group_collapsed_.erase(id);
    task_split_open_ = false;
    ctx_menu_open_ = false;
    renaming_task_.clear();
    drag_task_.clear();
    drag_pending_task_.clear();
    drop_before_ = -1;
    advanced_view_ = false;
    scroll_["tasks-" + id] = 0;
    panel_loaded_.clear();
    panel_synced_key_.clear();
    panel_params_stale_ = true;

    hub_->replace_executor_task_params(id, task_params);
    save_task_list();
    save_task_order();
    save_task_checks();
    save_task_alias();
    if (notify) {
        const std::string label = preset.get_str("label", pname);
        std::string msg = "已应用官方预设「" + label + "」：" + std::to_string(enabled_n)
                        + " / " + std::to_string(total) + " 项任务已勾选";
        if (skipped > 0) msg += "（跳过 " + std::to_string(skipped) + " 项当前核心不存在的任务）";
        set_notice(msg);
    }
    return true;
}

std::vector<std::pair<std::string, mj::Value>> AutoHubWindow::ordered_task_entries(
    const std::string& id, const std::vector<mj::Value>& catalog) {
    std::vector<std::pair<std::string, mj::Value>> grouped;
    auto lit = task_list_.find(id);
    bool filtering = lit != task_list_.end();
    for (auto& spec : catalog) {
        std::string type = spec.get_str("name", "");
        if (type.empty()) continue;
        std::vector<std::string> keys;
        if (!filtering) {
            keys.push_back(type);
        } else {
            for (const auto& key : lit->second)
                if (task_type_name(key) == type) keys.push_back(key);
        }
        std::sort(keys.begin(), keys.end(), [&](const std::string& a, const std::string& b) {
            if (a == type) return b != type;
            if (b == type) return false;
            auto suffix = [&](const std::string& s) {
                try { return std::stoi(s.substr(type.size() + 1)); } catch (...) { return 0; }
            };
            return suffix(a) < suffix(b);
        });
        for (auto& key : keys) grouped.emplace_back(key, spec);
    }
    auto oit = task_order_.find(id);
    if (oit == task_order_.end() || oit->second.empty()) return grouped;
    std::vector<std::pair<std::string, mj::Value>> sorted;
    std::set<std::string> used;
    for (const auto& key : oit->second) {
        for (auto& entry : grouped) {
            if (entry.first == key && used.insert(key).second) {
                sorted.push_back(entry);
                break;
            }
        }
    }
    for (auto& entry : grouped)
        if (used.insert(entry.first).second) sorted.push_back(entry);
    return sorted;
}

std::vector<std::string> AutoHubWindow::debug_task_keys(const std::string& id) {
    std::vector<std::string> keys;
    for (auto& entry : ordered_task_entries(id,
             add_builtin_maa_tasks(kind_of(id), catalog_of(kind_of(id)))))
        keys.push_back(entry.first);
    return keys;
}

void AutoHubWindow::debug_duplicate_task(const std::string& id, const std::string& key) {
    duplicate_task(id, key);
}

// 连接状态中文文案
static std::wstring connected_text(const std::string& conn) {
    if (conn == "connected") return L"\u5df2\u8fde\u63a5";
    if (conn == "failed") return L"\u8fde\u63a5\u5931\u8d25";
    if (conn == "connecting") return L"\u8fde\u63a5\u4e2d";
    return L"\u672a\u8fde\u63a5";
}

static std::string log_trim_ws(const std::string& in) {
    size_t a = 0, b = in.size();
    while (a < b && (in[a] == ' ' || in[a] == '\t' || in[a] == '\r' || in[a] == '\n')) ++a;
    while (b > a && (in[b - 1] == ' ' || in[b - 1] == '\t' || in[b - 1] == '\r' || in[b - 1] == '\n')) --b;
    return in.substr(a, b - a);
}

static bool log_starts_with(const std::string& s, const char* prefix) {
    return s.rfind(prefix, 0) == 0;
}

static bool src_log_split(const std::string& line, std::string& level, std::string& msg) {
    const std::string bar = " \xE2\x94\x82 ";
    size_t bar_pos = line.find(bar);
    if (bar_pos != std::string::npos) {
        std::string left = log_trim_ws(line.substr(0, bar_pos));
        size_t eol = left.find_first_of(" \t\r\n");
        level = log_trim_ws(eol == std::string::npos ? left : left.substr(0, eol));
        for (char& c : level) {
            if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        }
        msg = log_trim_ws(line.substr(bar_pos + bar.size()));
        return !level.empty() && !msg.empty();
    }
    const std::string sep = " | ";
    size_t p1 = line.find(sep);
    if (p1 == std::string::npos) return false;
    size_t p2 = line.find(sep, p1 + sep.size());
    if (p2 == std::string::npos) return false;
    level = log_trim_ws(line.substr(p1 + sep.size(), p2 - p1 - sep.size()));
    for (char& c : level) {
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    }
    msg = log_trim_ws(line.substr(p2 + sep.size()));
    return !level.empty() && !msg.empty();
}

static bool src_log_separator(const std::string& line) {
    bool any = false;
    for (unsigned char c : line) {
        if (c == ' ' || c == '\t') continue;
        any = true;
        if (c < 128) {
            if (c != '=' && c != '-' && c != '_' && c != '#' && c != '*') return false;
        }
    }
    return any;
}

static bool src_log_noise(const std::string& level, const std::string& msg) {
    if (level == "ERROR" || level == "CRITICAL" || level == "FATAL") {
        return log_starts_with(msg, "Unable to use NemuIpc");
    }
    if (level == "WARNING") {
        return log_starts_with(msg, "No emulator instance with") ||
               log_starts_with(msg, "Failed to check check_mumu_app_keep_alive") ||
               log_starts_with(msg, "Starting from current page is not supported") ||
               log_starts_with(msg, "Supported page:") ||
               log_starts_with(msg, "Saving error:");
    }
    if (level == "INFO") {
        // SRC 启动/调度阶段会输出大量 [配置名] 状态行；展示层只保留玩家可读进展。
        if (!msg.empty() && msg[0] == '[') {
            const size_t close = msg.find(']');
            if (close != std::string::npos && close > 1) return true;
        }
    }
    static const char* prefixes[] = {
        "[AdbClient]", "[AdbBinary]", "[AdbDevice]", "[u2.Device]", "[Device Orientation]",
        "[Screen_size]", "[Scrcpy Device]", "[Scrcpy Resolution]", "[nemud.player_version]",
        "[nemu_ipc_available]", "[ldopengl_available]", "[Package_name]", "[Server]", "[Lang]",
        "[DailyActivity]", "[DailyQuest]", "[DungeonWeekly]",
        "Create video socket", "Create control socket", "Fetch device info",
        "Start video stream loop thread", "Scrcpy server is up", "newCommandTimeout updated",
        "Save config ", "Bind task ", "Unknown ui page", "FIND EMULATOR INSTANCE", "DETECT DEVICE",
        "DEVICE", "SUPPORT REWARD", "START", "App activity is already started", "<<<",
        "Task call: ", "No provider specified, skip sending", "already connected to ",
        "Here are the available devices", "127.0.0.1:", "b'[server]", "'page_",
        "Dungeon.", "Rogue.", "Alas.", "Assignment.", "BattlePass.", "DailyQuest.",
        "DailyActivity.", "DungeonDouble.",
    };
    for (const char* p : prefixes) {
        if (log_starts_with(msg, p)) return true;
    }
    return false;
}

static std::string src_task_label_cn(const std::string& name) {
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

static std::string src_translate_message(const std::string& msg) {
    if (msg == "Game not running") return "游戏未运行";
    if (msg == "Game not started after 30s") return "游戏 30 秒内未进入前台";
    if (msg == "Game died during launch") return "游戏启动过程中退出";
    if (msg == "Game resources downloading or loading") return "正在下载或加载游戏资源";
    if (msg == "Login to main confirm") return "已进入游戏主界面";
    if (msg == "Map loading") return "地图加载中";
    if (msg == "Unable to initialize Unity Engine") return "Unity 引擎初始化失败";
    if (log_starts_with(msg, "Task call: ")) {
        std::string task = log_trim_ws(msg.substr(std::string("Task call: ").size()));
        return "切换任务：" + src_task_label_cn(task);
    }
    if (log_starts_with(msg, "App start: ")) return "启动游戏";
    if (log_starts_with(msg, "App stop: ")) return "关闭游戏";
    return msg;
}

static bool format_src_log_line(const std::string& raw, std::wstring& out, int& severity) {
    std::string line = log_trim_ws(raw);
    if (line.empty()) return false;
    // 精简：SRC 的逐行 INFO 细节只写日志文件（trace.log），事件日志只保留错误/警告与关键成功标记。
    // 需要看细节时到 state/trace.log 查 [src-log] 行。
    {
        std::string lv, ms;
        const bool structured = src_log_split(line, lv, ms);
        const bool err = structured ? (lv == "ERROR" || lv == "CRITICAL" || lv == "FATAL")
                                    : false;
        const bool warn = structured && lv == "WARNING";
        if (!err && !warn) {
            // 关键成功标记（任务完成/成功）才放行到事件日志
            std::string low = ms;
            for (char& c : low) c = (char)std::tolower((unsigned char)c);
            const bool key_success = low.find("success") != std::string::npos
                || low.find("completed") != std::string::npos
                || low.find("task done") != std::string::npos
                || low.find("finished") != std::string::npos;
            if (!key_success) return false;
        }
    }
    std::string level, msg;
    if (!src_log_split(line, level, msg)) {
        if (line == "START" || line == "DEVICE" || line == "SUPPORT REWARD" ||
            src_log_separator(line) || log_starts_with(line, "<<<"))
            return false;
        bool header = true;
        for (unsigned char c : line) {
            if ((c >= 'A' && c <= 'Z') || c == ' ' || c == '_') continue;
            header = false;
            break;
        }
        if (header) return false;
        level = "INFO";
        msg = line;
    }
    if (src_log_noise(level, msg)) return false;
    msg = src_translate_message(msg);
    const bool is_error = (level == "ERROR" || level == "CRITICAL" || level == "FATAL");
    const bool is_warn = (level == "WARNING");
    severity = is_error ? 3 : (is_warn ? 2 : 0);
    if (is_error) out = L"错误：" + gui::widen(msg);
    else if (is_warn) out = L"警告：" + gui::widen(msg);
    else out = gui::widen(msg);
    return true;
}

static bool format_src_event(const mj::Value& e, std::wstring& out, int& severity) {
    const std::string what = e.get_str("what", "");
    const std::string raw = e.get_str("raw", "");
    const std::string cat = e.get_str("category", "");
    if (what == "SrcLog") return format_src_log_line(raw, out, severity);
    if (what == "SrcTaskStart") {
        std::string msg = raw;
        const std::string p = "开始执行 StarRailCopilot 任务: ";
        if (log_starts_with(msg, p.c_str())) msg = "开始：" + msg.substr(p.size());
        else if (msg.empty()) msg = "开始任务";
        out = gui::widen(msg);
        severity = 5;
        return true;
    }
    if (what == "SrcTaskDone") {
        std::string msg = raw;
        const std::string p = "任务完成: ";
        if (log_starts_with(msg, p.c_str())) msg = "完成：" + msg.substr(p.size());
        else if (msg.empty()) msg = "任务完成";
        out = gui::widen(msg);
        severity = 4;
        return true;
    }
    if (what == "SrcTaskError") {
        std::string msg = raw;
        const std::string p = "任务失败: ";
        if (log_starts_with(msg, p.c_str())) msg = "失败：" + msg.substr(p.size());
        else if (msg.empty()) msg = "任务失败";
        out = gui::widen(msg);
        severity = 3;
        return true;
    }
    if (!raw.empty()) {
        out = gui::widen(raw);
        severity = cat == "error" ? 3 : ((cat == "warning" || cat == "connection") ? 2 : 0);
        return true;
    }
    if (what.empty()) return false;
    out = gui::widen(what);
    severity = cat == "error" ? 3 : ((cat == "warning" || cat == "connection") ? 2 : 0);
    return true;
}

static bool format_event_summary(const mj::Value& e, std::wstring& out, int& severity) {
    const std::string app = e.get_str("app", "");
    const std::string what = e.get_str("what", "");
    const std::string cat = e.get_str("category", "");
    if (app == "src" || what == "SrcLog" || log_starts_with(what, "SrcTask")) {
        if (format_src_event(e, out, severity)) return true;
    }
    if (what == "SrcLog") return format_src_log_line(e.get_str("raw", ""), out, severity);
    std::string text = what;
    if (app == "maa" || app == "maaend") {
        if (what == "SubTaskStart" || what == "SubTaskCompleted" || what == "SubTaskStopped")
            return false;
        if (log_starts_with(what, "Context.Task.") && what != "Context.Task.Failed")
            return false;
        if (what == "TaskChainStart") text = "开始任务";
        else if (what == "TaskChainCompleted") text = "任务完成";
        else if (what == "TaskChainStopped") text = "任务已停止";
        else if (what == "AllTasksCompleted") text = "全部任务已完成";
        else if (what == "TaskChainError") text = "任务失败";
        else if (what == "SubTaskStart") text = "开始子任务";
        else if (what == "SubTaskCompleted") text = "子任务完成";
        else if (what == "SubTaskStopped") text = "子任务已停止";
        else if (what == "SubTaskError") text = "子任务失败";
        else if (what == "Connect") text = "模拟器连接";
    }
    if (text.empty()) {
        const std::string raw = e.get_str("raw", "");
        if (raw.empty() || raw[0] == '{' || raw[0] == '[') return false;
        text = raw;
    }
    severity = cat == "error" ? 3 : ((cat == "warning" || cat == "connection") ? 2
             : (log_starts_with(text, "开始") ? 5 : ((cat == "task" || cat == "success") ? 4 : 0)));
    out = gui::widen(text);
    return true;
}

// 右列日志区（官方 TaskQueueView Column=2）
// 官方结构：顶部下载卡片（有下载任务时显示）+ 信息流日志列表。
// MAA 与 MaaEnd 均按事件格式化中文日志并保留逐条事件数量；SRC 保持原始文本。
void AutoHubWindow::draw_log_column(RECT area, const std::string& id, const std::string& kind) {
    const bool is_maa = (kind == "maa");
    int x = area.left;
    // 右侧给滚动条留 10px 槽（原 -1 会让滑块压在日志卡右框上）
    int right = area.right - 10;
    int feed_top = area.top;

    int content_x = x + 65;                 // 5（左边距）+ 60（时间列）
    int maxw = right - content_x - 3;
    if (maxw < 40) maxw = 40;

    // 按可用宽度折行（官方面对窄列时 Wrap 而不是裁切），超过 max_rows 行加省略号。
    // 先整串量宽，放得下（绝大多数行）一次 GDI 调用即可；放不下再二分找切点，
    // 避免原逐字 SelectObject/GetTextExtentPoint32W 在 2000 行历史上耗掉数百毫秒。
    auto wrap = [&](const std::wstring& s, int max_rows) {
        std::vector<std::wstring> rows = gui_.wrap_text(s, maxw, gui_.font_small);
        if (max_rows > 0 && (int)rows.size() > max_rows) {
            rows.resize((size_t)max_rows);
            rows.back() = gui_.ellipsize(rows.back() + L"\u2026", maxw, gui_.font_small);
        }
        return rows;
    };

    auto format_maa_event = [&](const mj::Value& e, std::string& out_text, COLORREF& out_col) -> bool {
        std::string what = e.get_str("what", "");
        std::string task = e.get_str("task", "");
        std::string cat = e.get_str("category", "");
        std::string raw = e.get_str("raw", "");
        mj::Value det;
        if (!raw.empty()) mj::try_parse(raw, det);
        const mj::Value* d = det.find("details");
        std::wstring tname_w = task.empty() ? L"" : display_name("maa", task);
        std::string tname = tname_w.empty() ? task : util::wide_to_utf8(tname_w);

        out_col = cat == "error" ? gui_.theme.err
                : (cat == "warning" || cat == "connection") ? gui_.theme.warn
                : gui_.theme.text;

        if (e.get_str("source", "") == "hub" && Hub::maa_panel_task(task)) {
            out_text = tname + "：" + what;
            return true;
        }
        // 与原生 Core 回调日志显示量保持一致：不再过滤底层连接/截图探测事件，
        // 每条 MaaCore callback 都对应一条日志行，交给下方分支翻译或原文显示。
        if (what == "FastestWayToScreencap") {
            out_text = "\u5df2\u5b8c\u6210\u6700\u5feb\u622a\u56fe\u65b9\u5f0f\u6d4b\u901f";
            out_col = gui_.theme.dim;
            return true;
        }
        if (what == "ResolutionInfo" && d && d->is_object()) {
            int64_t rw = d->get_int("width", 0), rh = d->get_int("height", 0);
            if (rw > 0 && rh > 0) {
                out_text = "\u6e38\u620f\u5206\u8fa8\u7387\uff1a" + std::to_string(rw) + "\xc3\x97" + std::to_string(rh);
                out_col = gui_.theme.dim;
                return true;
            }
        }
        if (what == "Connect" && d && d->is_object()) {
            bool ret = d->get_bool("ret", false);
            out_text = ret ? "\u6a21\u62df\u5668\u8fde\u63a5\u6210\u529f" : "\u6a21\u62df\u5668\u8fde\u63a5\u5931\u8d25";
            out_col = ret ? gui_.theme.ok : gui_.theme.err;
            return true;
        }
        if (what == "TaskChainStart") {
            out_text = "\u5f00\u59cb\u4efb\u52a1\uff1a" + (tname.empty() ? "\u4efb\u52a1\u94fe" : tname);
            out_col = gui_.theme.primary;
            return true;
        }
        if (what == "TaskChainCompleted") {
            out_text = "\u4efb\u52a1\u5b8c\u6210\uff1a" + (tname.empty() ? "\u4efb\u52a1\u94fe" : tname);
            out_col = gui_.theme.ok;
            return true;
        }
        if (what == "TaskChainStopped") {
            out_text = "\u4efb\u52a1\u5df2\u505c\u6b62" + (tname.empty() ? "" : ("\uff1a" + tname));
            out_col = gui_.theme.warn;
            return true;
        }
        if (what == "TaskChainError") {
            std::string why = det.get_str("why", "");
            out_text = "\u4efb\u52a1\u51fa\u9519" + (tname.empty() ? "" : ("\uff1a" + tname))
                     + (why.empty() ? "" : (" (" + why + ")"));
            out_col = gui_.theme.err;
            return true;
        }
        if (what == "AllTasksCompleted") {
            out_text = "\u5168\u90e8\u4efb\u52a1\u5df2\u5b8c\u6210";
            out_col = gui_.theme.ok;
            return true;
        }
        if (what == "SubTaskStart" || what == "SubTaskCompleted" || what == "SubTaskStopped")
            return false;
        if (what == "SubTaskError") {
            std::string sub = det.get_str("subtask", "");
            out_text = "子任务失败：" + (sub.empty() ? tname : sub);
            out_col = gui_.theme.err;
            return true;
        }
        if (what == "RecruitTagsDetected" && d && d->is_object()) {
            std::string tags;
            if (auto* arr = d->find("tags"); arr && arr->is_array()) {
                for (auto& item : arr->items()) {
                    if (!tags.empty()) tags += "\u3001";
                    tags += item.as_string();
                }
            }
            out_text = "\u516c\u62db\u8bc6\u522b\u8bcd\u6761\uff1a" + (tags.empty() ? "-" : tags);
            return true;
        }
        if (what == "RecruitResult" && d && d->is_object()) {
            int64_t lv = d->get_int("level", 0);
            out_text = "\u516c\u62db\u7ed3\u679c\uff1a" + std::to_string(lv) + " \u661f\u7ec4\u5408";
            out_col = lv >= 5 ? gui_.theme.ok : gui_.theme.text;
            return true;
        }
        if (what == "StageDrops" && d && d->is_object()) {
            std::string stage = d->get_str("stage", "");
            int64_t times = d->get_int("times", 0);
            out_text = "\u4f5c\u6218\u6389\u843d (" + (stage.empty() ? "\u5173\u5361" : stage) + ")";
            if (times > 0) out_text += " \xc3\x97" + std::to_string(times);
            out_col = gui_.theme.ok;
            return true;
        }
        if (what == "PixelPaintProgress" && d && d->is_object()) {
            int64_t done = d->get_int("done", 0), total = d->get_int("total", 0);
            if (done >= total && total > 0) {
                out_text = util::wide_to_utf8(mg_l10n_get("Toolbox.MiniGame.PixelPaint.DoneLog"));
                out_col = gui_.theme.ok;
            } else {
                int64_t color = d->get_int("color", 0);
                out_text = util::wide_to_utf8(mg_fmt(mg_l10n_get("Toolbox.MiniGame.PixelPaint.ProgressLog"),
                    { std::to_wstring(done), std::to_wstring(total) }));
                std::string hex = pixel_paint::palette_hex((int)color);
                if (hex.size() == 7) {
                    int r = (int)strtol(hex.substr(1, 2).c_str(), nullptr, 16);
                    int g = (int)strtol(hex.substr(3, 2).c_str(), nullptr, 16);
                    int b = (int)strtol(hex.substr(5, 2).c_str(), nullptr, 16);
                    out_col = RGB(r, g, b);
                }
            }
            return true;
        }
        if (what == "AutoRaisePotentialTotal" && d && d->is_object()) {
            out_text = util::wide_to_utf8(mg_fmt(mg_l10n_get("Toolbox.MiniGame.AutoRaisePotential.TotalLog"),
                { std::to_wstring(d->get_int("total", 0)) }));
            return true;
        }
        if (what == "AutoRaisePotentialProgress" && d && d->is_object()) {
            int64_t cur = d->get_int("current", 0), total = d->get_int("total", 0);
            bool has = d->get_bool("has_potential", false);
            out_text = util::wide_to_utf8(mg_fmt(mg_l10n_get(has ? "Toolbox.MiniGame.AutoRaisePotential.PotentialFoundLog"
                                                              : "Toolbox.MiniGame.AutoRaisePotential.NoPotentialLog"),
                { std::to_wstring(cur), std::to_wstring(total) }));
            out_col = has ? gui_.theme.ok : gui_.theme.trace_text;
            return true;
        }
        if (what == "StrongholdStrategy" && d && d->is_object()) {
            out_text = util::wide_to_utf8(mg_fmt(mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.StrategyLog"),
                { gui::widen(d->get_str("name", "")), std::to_wstring(d->get_int("passed", 0)),
                  std::to_wstring(d->get_int("target", 0)) }));
            return true;
        }
        if (what == "StrongholdSettlement" && d && d->is_object()) {
            bool cleared = d->get_bool("cleared", false);
            out_text = util::wide_to_utf8(mg_fmt(mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.SettlementLog"),
                { mg_l10n_get(cleared ? "Toolbox.MiniGame.StrongholdProtocol.Cleared" : "Toolbox.MiniGame.StrongholdProtocol.Failed"),
                  std::to_wstring(d->get_int("progress", 0)), std::to_wstring(d->get_int("total", 0)) }));
            out_col = cleared ? gui_.theme.ok : gui_.theme.warn;
            return true;
        }
        if (what.rfind("MaterialSynthesis", 0) == 0 && d && d->is_object()) {
            if (what == "MaterialSynthesisStart") {
                out_text = util::wide_to_utf8(mg_l10n_get("Toolbox.MiniGame.MaterialSynthesis.StartLog"));
                return true;
            }
            if (what == "MaterialSynthesisMaterial") {
                out_text = util::wide_to_utf8(mg_fmt(mg_l10n_get("Toolbox.MiniGame.MaterialSynthesis.MaterialLog"),
                    { gui::widen(d->get_str("material", "")), std::to_wstring(d->get_int("count", 0)),
                      std::to_wstring(d->get_int("depth", 0) + 1) }));
                return true;
            }
            if (what == "MaterialSynthesisIngredient") {
                out_text = util::wide_to_utf8(mg_fmt(mg_l10n_get("Toolbox.MiniGame.MaterialSynthesis.IngredientLog"),
                    { gui::widen(d->get_str("material", "")), gui::widen(d->get_str("ingredient", "")) }));
                return true;
            }
            if (what == "MaterialSynthesisIngredientUnavailable") {
                out_text = util::wide_to_utf8(mg_fmt(mg_l10n_get("Toolbox.MiniGame.MaterialSynthesis.IngredientUnavailableLog"),
                    { gui::widen(d->get_str("material", "")), gui::widen(d->get_str("ingredient", "")) }));
                out_col = gui_.theme.warn;
                return true;
            }
            if (what == "MaterialSynthesisOperator") {
                out_text = util::wide_to_utf8(mg_fmt(mg_l10n_get("Toolbox.MiniGame.MaterialSynthesis.OperatorLog"),
                    { gui::widen(d->get_str("material", "")) }));
                return true;
            }
            if (what == "MaterialSynthesisCraft") {
                out_text = util::wide_to_utf8(mg_fmt(mg_l10n_get("Toolbox.MiniGame.MaterialSynthesis.CraftLog"),
                    { gui::widen(d->get_str("material", "")), std::to_wstring(d->get_int("count", 0)) }));
                return true;
            }
            if (what == "MaterialSynthesisReturn") {
                out_text = util::wide_to_utf8(mg_fmt(mg_l10n_get("Toolbox.MiniGame.MaterialSynthesis.ReturnLog"),
                    { gui::widen(d->get_str("material", "")) }));
                return true;
            }
            if (what == "MaterialSynthesisCompleted") {
                out_text = util::wide_to_utf8(mg_l10n_get("Toolbox.MiniGame.MaterialSynthesis.DoneLog"));
                out_col = gui_.theme.ok;
                return true;
            }
            if (what == "MaterialSynthesisFailed") {
                std::string res = d->get_str("result", "");
                const char* key = "Toolbox.MiniGame.MaterialSynthesis.UnknownFailure";
                if (res == "insufficient_resources") key = "Toolbox.MiniGame.MaterialSynthesis.InsufficientResources";
                else if (res == "operator_unavailable") key = "Toolbox.MiniGame.MaterialSynthesis.OperatorUnavailable";
                else if (res == "unsupported") key = "Toolbox.MiniGame.MaterialSynthesis.Unsupported";
                else if (res == "navigation_failed") key = "Toolbox.MiniGame.MaterialSynthesis.NavigationFailed";
                out_text = util::wide_to_utf8(mg_fmt(mg_l10n_get("Toolbox.MiniGame.MaterialSynthesis.FailedLog"),
                    { mg_l10n_get(key) }));
                out_col = gui_.theme.err;
                return true;
            }
        }
        if (what == "SubTaskExtraInfo" || what == "TaskChainExtraInfo") {
            std::string w2 = det.get_str("what", "");
            if (!w2.empty() && w2 != what)
                out_text = w2 + (tname.empty() ? "" : (" \xc2\xb7 " + tname));
            else
                out_text = what + (tname.empty() ? "" : (" \xc2\xb7 " + tname));
            return true;
        }
        out_text = (what.empty() ? std::string("Msg") : what)
                 + (tname.empty() ? "" : (" \xc2\xb7 " + tname));
        return true;
    };

    // MaaEnd（MaaFramework）事件格式化：框架事件 many 但字段统一，
    // 把错误/节点/动作/任务事件翻成可读中文，逐条显示不丢事件量。
    auto format_maaend_event = [&](const mj::Value& e, std::string& out_text, COLORREF& out_col) -> bool {
        const std::string what = e.get_str("what", "");
        const std::string raw = e.get_str("raw", "");
        const std::string cat = e.get_str("category", "");
        mj::Value det;
        const bool parsed = !raw.empty() && mj::try_parse(raw, det) && det.is_object();
        auto fstr = [&](const char* key) -> std::string {
            if (parsed) return det.get_str(key, "");
            const std::string pat = std::string("\"") + key + "\":\"";
            size_t p = raw.find(pat);
            if (p == std::string::npos) return "";
            p += pat.size();
            std::string val;
            for (size_t i = p; i < raw.size(); ++i) {
                const char ch = raw[i];
                if (ch == '\\' && i + 1 < raw.size()) {
                    const char nx = raw[++i];
                    val += (nx == 'n' || nx == 'r' || nx == 't') ? ' ' : nx;
                } else if (ch == '"') {
                    break;
                } else {
                    val += ch;
                }
            }
            return val;
        };
        auto reason_cn = [](const std::string& r) -> std::string {
            if (r == "recognition_timeout") return "识别超时";
            if (r == "action_failed") return "动作失败";
            if (r == "timeout") return "超时";
            if (r == "completed") return "完成";
            if (r == "cancelled") return "已取消";
            if (r == "unknown") return "未知";
            if (r == "interrupted") return "被中断";
            if (r == "not_connected") return "未连接";
            if (r == "internal_error") return "内部错误";
            return r;
        };
        std::string prefix = what, action;
        const size_t dot = what.rfind('.');
        if (dot != std::string::npos) {
            prefix = what.substr(0, dot);
            action = what.substr(dot + 1);
        }
        std::string name = fstr("name");
        if (name.empty()) name = fstr("entry");
        if (name.empty()) name = e.get_str("task", "");
        const std::string reason = fstr("reason");
        out_col = cat == "error" ? gui_.theme.err
                : (cat == "warning" || cat == "connection") ? gui_.theme.warn
                                                            : gui_.theme.text;
        if (prefix == "Resource.Loading") {
            std::string path = fstr("path");
            const size_t slash = path.find_last_of("\\/");
            if (slash != std::string::npos && slash + 1 < path.size()) path = path.substr(slash + 1);
            if (path.empty()) path = fstr("type");
            if (action == "Starting") {
                out_text = "资源加载开始：" + path;
                out_col = gui_.theme.dim;
            } else if (action == "Succeeded") {
                out_text = "资源加载完成：" + path;
                out_col = gui_.theme.dim;
            } else if (action == "Failed") {
                out_text = "资源加载失败：" + path;
                out_col = gui_.theme.err;
            } else {
                out_text = what + (path.empty() ? "" : ("：" + path));
            }
            return true;
        }
        if (prefix == "Node.Transition") {
            const std::string from = fstr("from"), to = fstr("to");
            out_text = "节点切换：" + from + " → " + to;
            return true;
        }
        if (prefix == "Node.NextList") {
            out_text = action == "Failed" ? "候选未命中：" + name
                     : action == "Succeeded" ? "候选命中：" + name
                     : (action == "Starting" ? "候选列表识别：" + name : "候选列表：" + name);
            out_col = action == "Failed" ? gui_.theme.dim
                    : (action == "Succeeded" ? gui_.theme.text : gui_.theme.text);
            return true;
        }
        if (prefix == "Node.WaitFreezes") {
            if (!parsed) {
                const std::string pat = "\"elapsed\":";
                const size_t p = raw.find(pat);
                if (p != std::string::npos) {
                    size_t q = p + pat.size();
                    while (q < raw.size() && raw[q] >= '0' && raw[q] <= '9') ++q;
                }
            }
            out_text = (action == "Starting" ? "等待画面静止：" : "画面已静止：") + name;
            out_col = gui_.theme.dim;
            return true;
        }
        if (prefix == "Context.Task") {
            if (action != "Failed") return false;
            out_text = "子任务失败：" + name;
            if (!reason.empty()) out_text += "（" + reason_cn(reason) + "）";
            out_col = gui_.theme.err;
            return true;
        }
        std::string label;
        if (prefix == "Tasker.Task") label = "任务";
        else if (prefix == "Context.Task") label = "子任务";
        else if (prefix == "Node.PipelineNode") label = "节点";
        else if (prefix == "Node.Action") label = "动作";
        else if (prefix == "Node.Recognition") label = "识别";
        else if (prefix == "Node.ActionNode") label = "动作节点";
        else if (prefix == "Node.RecognitionNode") label = "识别节点";
        if (!label.empty()) {
            if (action == "Starting") {
                out_text = label + "开始：" + name;
                out_col = (prefix == "Tasker.Task" || prefix == "Context.Task")
                    ? gui_.theme.primary : gui_.theme.text;
            } else if (action == "Succeeded") {
                const bool success_word = (label == "识别" || label == "识别节点");
                out_text = label + (success_word ? "成功：" : "完成：") + name;
                out_col = (prefix == "Tasker.Task" || prefix == "Context.Task")
                    ? gui_.theme.ok : gui_.theme.text;
            } else if (action == "Failed") {
                out_text = label + "失败：" + name;
                if (!reason.empty()) out_text += "（" + reason_cn(reason) + "）";
                const bool quiet = (prefix == "Node.Recognition" || prefix == "Node.NextList"
                                    || prefix == "Node.RecognitionNode");
                out_col = quiet ? gui_.theme.dim : gui_.theme.err;
            } else if (action == "Cancelled") {
                out_text = label + "取消：" + name;
                out_col = gui_.theme.warn;
            } else {
                out_text = what + (name.empty() ? "" : ("：" + name));
            }
            return true;
        }
        if (action == "Failed") out_col = gui_.theme.err;
        else if (action == "Cancelled") out_col = gui_.theme.warn;
        out_text = what;
        if (!name.empty()) out_text += "：" + name;
        if (action == "Failed" && !reason.empty()) out_text += "（" + reason_cn(reason) + "）";
        return true;
    };

    int64_t cleared_ts = is_maa ? maa_log_cleared_ts_[id] : 0;

    auto build_base_row = [&](const mj::Value& e, LogBaseRow& r) -> bool {
        int64_t ts = e.get_int("ts", 0);
        if (cleared_ts > 0 && ts > 0 && ts <= cleared_ts) return false;
        r.time = L"--:--:--";
        if (ts > 0) {
            time_t tt = (time_t)ts;
            struct tm tmv;
            if (localtime_s(&tmv, &tt) == 0) {
                wchar_t buf[16];
                swprintf(buf, 16, L"%02d:%02d:%02d",
                         tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
                r.time = buf;
            }
        }
        if (is_maa) {
            std::string formatted;
            if (!format_maa_event(e, formatted, r.col)) return false;
            r.text = gui::widen(formatted);
        } else if (kind == "maaend") {
            std::string formatted;
            format_maaend_event(e, formatted, r.col);
            r.text = gui::widen(formatted);
        } else {
            int sev = 0;
            std::wstring text;
            if (!format_src_event(e, text, sev)) return false;
            r.text = std::move(text);
            r.col = sev == 3 ? gui_.theme.err
                  : sev == 2 ? gui_.theme.warn
                  : sev == 4 ? gui_.theme.ok
                  : sev == 5 ? gui_.theme.primary
                  : gui_.theme.text;
        }
        return true;
    };
    auto wrap_row = [&](const LogBaseRow& b) -> LogRow {
        LogRow r;
        r.time = b.time;
        r.col = b.col;
        std::vector<std::wstring> lines = wrap(b.text, 0);
        r.height = 10 + 16 * (int)lines.size();
        if (r.height < 26) r.height = 26;
        for (auto& line : lines) {
            if (!r.text.empty()) r.text += L"\n";
            r.text += line;
        }
        return r;
    };
    auto build_row = [&](const mj::Value& e, LogRow& r) -> bool {
        LogBaseRow b;
        if (!build_base_row(e, b)) return false;
        r = wrap_row(b);
        return true;
    };
    // 历史非空时复用两级缓存：
    //   1) base：解析/格式化结果，只与主题、清空时间戳、历史内容有关，与窗口宽度无关；
    //   2) rows：按当前列宽折行后的行，宽度变化时只需从 base 折行，不再重解析 JSON。
    // 锁内只复制新增事件，解析/折行在锁外进行，避免卡住后台日志并入。
    LogRowsCache& cache = log_rows_cache_[id];
    std::vector<LogRow> fallback_rows;
    const std::vector<LogRow>* rows = nullptr;
    bool from_history = false;
    {
        std::vector<mj::Value> pending;
        bool rebuild = false;
        {
            std::lock_guard<std::mutex> lk(log_mtx_);
            auto hit = log_history_.find(id);
            const std::vector<mj::Value>* hist = hit != log_history_.end() ? &hit->second : nullptr;
            const size_t n = hist ? hist->size() : 0;
            bool base_ok = cache.valid && cache.theme_bg == gui_.theme.bg
                        && cache.cleared_ts == cleared_ts;
            bool prefix_ok = base_ok && n >= cache.processed;
            if (prefix_ok && cache.processed > 0) {
                prefix_ok = (*hist)[cache.processed - 1].get_str("id", "") == cache.last_id;
            }
            if (!prefix_ok) {
                rebuild = true;
                if (hist && n > 0) pending.assign(hist->begin(), hist->end());
            } else if (n > cache.processed) {
                pending.assign(hist->begin() + (ptrdiff_t)cache.processed, hist->end());
            }
            from_history = n > 0;
        }
        if (rebuild) {
            ++log_layout_rebuilds_;
            cache = LogRowsCache{};
            cache.valid = true;
            cache.theme_bg = gui_.theme.bg;
            cache.cleared_ts = cleared_ts;
        }
        if (!pending.empty()) {
            size_t start_base = cache.base.size();
            cache.base.reserve(cache.base.size() + pending.size());
            for (const auto& e : pending) {
                LogBaseRow b;
                if (build_base_row(e, b)) cache.base.push_back(std::move(b));
            }
            cache.processed += pending.size();
            cache.last_id = pending.back().get_str("id", "");
            if (cache.rows_valid && cache.maxw == maxw) {
                cache.rows.reserve(cache.rows.size() + (cache.base.size() - start_base));
                for (size_t i = start_base; i < cache.base.size(); ++i)
                    cache.rows.push_back(wrap_row(cache.base[i]));
                cache.wrapped_base = cache.base.size();
            } else {
                cache.rows_valid = false;
            }
        } else if (rebuild) {
            cache.rows_valid = false;
        }
        if (from_history) {
            if (!cache.rows_valid || cache.maxw != maxw || cache.wrapped_base != cache.base.size()) {
                ++log_wrap_rebuilds_;
                cache.rows.clear();
                cache.rows.reserve(cache.base.size());
                for (const auto& b : cache.base) cache.rows.push_back(wrap_row(b));
                cache.wrapped_base = cache.base.size();
                cache.maxw = maxw;
                cache.rows_valid = true;
            }
            rows = &cache.rows;
        } else {
            // 首帧/离屏渲染尚未并入历史时的回退。
            std::vector<mj::Value> events;
            {
                std::lock_guard<std::mutex> lk(snap_mtx_);
                if (auto* ev = snap_.find("events"); ev && ev->is_array()) {
                    for (auto& e : ev->items())
                        if (e.get_str("exec_id", "") == id) events.push_back(e);
                }
            }
            fallback_rows.reserve(events.size());
            for (const auto& e : events) {
                LogRow r;
                if (build_row(e, r)) fallback_rows.push_back(std::move(r));
            }
            rows = &fallback_rows;
        }
    }
    const std::vector<LogRow>& src = *rows;
    if (src.empty()) {
        gui_.text(x + 4, feed_top + 4, L"\u6682\u65e0\u65e5\u5fd7",
                  gui_.theme.dim, gui_.font_small);
        return;
    }

    int total_h = 8;
    for (const auto& row : src) total_h += row.height + 3;
    float& sy = scroll_["log-" + id];
    bool follow = log_follow_tail_.count(id) != 0 || log_follow_tail_.insert(id).second;
    if (gui_.hovered(area) && gui_.input().wheel) follow = false;
    if (gui_.input().pressed && gui_.hovered(area)
        && gui_.input().mouse.x >= area.right - 14) follow = false;
    if (follow) {
        log_follow_tail_.insert(id);
        sy = (float)(std::max)(0, total_h - (int)(area.bottom - area.top));
    } else {
        log_follow_tail_.erase(id);
    }
    gui_.begin_scroll(area, total_h, sy);
    int y = area.top + 4 - (int)sy;
    for (auto& row : src) {
        if (y + row.height < area.top) { y += row.height + 3; continue; }
        if (y > area.bottom) break;
        RECT card{ x, y, right, y + row.height };
        gui_.round_rect(card, gui_.theme.card_bg_soft, gui_.theme.border, 4);
        gui_.text(card.left + 5, card.top + 5, row.time,
                  gui_.theme.trace_text, gui_.font_small);
        int ty = card.top + 5;
        size_t start = 0;
        while (start <= row.text.size()) {
            size_t nl = row.text.find(L'\n', start);
            std::wstring line = row.text.substr(start, nl == std::string::npos
                                                        ? std::wstring::npos : nl - start);
            gui_.text(content_x, ty, line, row.col, gui_.font_small);
            if (nl == std::string::npos) break;
            start = nl + 1;
            ty += 16;
        }
        y += row.height + 3;
    }
    gui_.end_scroll();
}



// ================================================================ 实例页（MAA 1:1 布局）
// 复刻 MAA 官方 TaskQueueView：左列 190px 任务列表 + 右侧任务设置 + 底部控制栏。
// 配色/圆角(4)/控件高(28)/外边距(20) 对齐 HandyControl Light 主题。
void AutoHubWindow::page_welcome(RECT content) {
    mj::Value snap = snapshot_fields({ "cores", "emulators" });
    int core_n = 0, emu_n = 0;
    if (auto* a = snap.find("cores"); a && a->is_array()) core_n = (int)a->items().size();
    if (auto* a = snap.find("emulators"); a && a->is_array()) emu_n = (int)a->items().size();

    const int left = content.left + 20;
    const int right = content.right - 20;
    const int width = right - left;
    int y = content.top + 12;

    // 顶部欢迎卡：只保留标题与说明，具体操作全部放到下面三步卡片内
    RECT hero{ left, y, right, y + 116 };
    gui_.round_rect(hero, gui_.theme.primary_light, gui_.theme.border, 10);
    RECT chip{ hero.left + 24, hero.top + 16, hero.left + 116, hero.top + 40 };
    gui_.round_rect(chip, gui_.theme.primary, CLR_INVALID, 12);
    gui_.text_centered_clipped(chip, L"快速开始", RGB(255, 255, 255), gui_.font_small);
    gui_.text(hero.left + 24, hero.top + 46, L"欢迎使用 AutoHub", gui_.theme.text, gui_.font_hero);
    gui_.text(hero.left + 24, hero.top + 84, L"三步完成首次配置，每一步都可以直接操作。",
              gui_.theme.dim, gui_.font);
    RECT badge{ hero.right - 172, hero.top + 42, hero.right - 24, hero.top + 70 };
    gui_.round_rect(badge, gui_.theme.card_bg, gui_.theme.border, 14);
    gui_.text_centered_clipped(badge, L"全程约 1 分钟", gui_.theme.dim, gui_.font_small);
    y = hero.bottom + 18;

    const wchar_t* titles[3] = { L"创建执行器", L"准备运行环境", L"编排并启动任务" };
    const wchar_t* line1s[3] = { L"选择游戏类型并命名，", L"安装核心，并绑定模拟器", L"选择任务加入队列，" };
    const wchar_t* line2s[3] = { L"自动准备对应核心。", L"或现有游戏窗口。", L"立即执行或交给定时计划。" };
    const wchar_t* nums[3] = { L"1", L"2", L"3" };
    const int gap = 14;
    const int cw = (width - gap * 2) / 3;
    const int card_h = 374;
    RECT cards[3];
    for (int i = 0; i < 3; ++i) {
        int cx = left + i * (cw + gap);
        cards[i] = { cx, y, cx + cw, y + card_h };
        RECT card = cards[i];
        gui_.round_rect(card, gui_.theme.card_bg, gui_.theme.border, 8);
        RECT num{ card.left + 16, card.top + 16, card.left + 44, card.top + 44 };
        gui_.round_rect(num, gui_.theme.primary_light, gui_.theme.primary, 14);
        gui_.text_centered_clipped(num, nums[i], gui_.theme.accent_text, gui_.font_bold);
        gui_.text_clipped({ card.left + 54, card.top + 18, card.right - 12, card.top + 42 },
                          titles[i], gui_.theme.text, gui_.font_title);
        gui_.text(card.left + 16, card.top + 58, line1s[i], gui_.theme.dim, gui_.font_small);
        gui_.text(card.left + 16, card.top + 76, line2s[i], gui_.theme.dim, gui_.font_small);
        gui_.fill({ card.left + 16, card.top + 100, card.right - 16, card.top + 101 },
                  gui_.theme.border);
    }

    auto draw_pill = [&](int x, int y0, const std::wstring& text, bool ready) {
        SIZE ps = gui_.text_size(text, gui_.font_small);
        int pw = ps.cx + 18;
        RECT pill{ x, y0, x + pw, y0 + 22 };
        gui_.round_rect(pill, ready ? gui_.theme.status_done : gui_.theme.warn_bg,
                        CLR_INVALID, 11);
        gui_.text_centered_clipped(pill, text, ready ? gui_.theme.ok : gui_.theme.warn_text,
                                   gui_.font_small);
        return pw;
    };
    auto draw_right_pill = [&](RECT card, int y0, const std::wstring& text, bool ready) {
        SIZE ps = gui_.text_size(text, gui_.font_small);
        int pw = ps.cx + 18;
        draw_pill(card.right - 16 - pw, y0, text, ready);
    };

    // 第 1 步：直接创建执行器
    {
        RECT card = cards[0];
        int x0 = card.left + 16, xr = card.right - 16;
        gui_.text(x0, card.top + 114, L"立即开始", gui_.theme.dim, gui_.font_small);
        draw_pill(x0, card.top + 136, L"尚未创建", false);
        RECT btn{ x0, card.top + 172, xr, card.top + 216 };
        if (gui_.button("welcome-create", btn, L"＋ 创建第一个执行器", 1)) {
            show_new_exec_ = true;
            new_label_.clear();
        }
        gui_.text_centered_clipped({ x0, card.top + 222, xr, card.top + 240 },
                                   L"选择游戏类型和名称即可", gui_.theme.faint, gui_.font_small);
        RECT box{ x0, card.top + 262, xr, card.top + 356 };
        gui_.round_rect(box, gui_.theme.row_alt, CLR_INVALID, 8);
        gui_.text(box.left + 12, box.top + 10, L"支持的游戏类型", gui_.theme.dim, gui_.font_small);
        const wchar_t* games[3] = { L"明日方舟 · MAA", L"终末地 · MaaEnd", L"星穹铁道 · SRC" };
        int gy = box.top + 32;
        for (int i = 0; i < 3; ++i) {
            gui_.round_rect({ box.left + 12, gy + 5, box.left + 18, gy + 11 },
                            gui_.theme.primary, gui_.theme.primary, 3);
            gui_.text(box.left + 26, gy, games[i], gui_.theme.text, gui_.font_small);
            gy += 18;
        }
    }

    // 第 2 步：核心和模拟器的入口都放在这一步里
    {
        RECT card = cards[1];
        int x0 = card.left + 16, xr = card.right - 16;
        gui_.text(x0, card.top + 114, L"环境准备", gui_.theme.dim, gui_.font_small);
        auto env_block = [&](int y0, const wchar_t* title, const std::wstring& pill,
                             bool ready, const std::wstring& desc,
                             const std::wstring& btn_label, const char* btn_id,
                             bool open_download, bool open_emulator) {
            gui_.text(x0, y0, title, gui_.theme.text, gui_.font_bold);
            draw_right_pill(card, y0 - 3, pill, ready);
            gui_.text_clipped({ x0, y0 + 20, xr, y0 + 38 }, desc,
                              gui_.theme.dim, gui_.font_small);
            RECT b{ x0, y0 + 44, xr, y0 + 80 };
            if (gui_.button(btn_id, b, btn_label, 0)) {
                if (open_download) show_core_download_ = true;
                else if (open_emulator) open_emulator_config();
            }
        };
        env_block(card.top + 136, L"自动化核心",
                  core_n == 0 ? L"未安装" : (L"已安装 " + std::to_wstring(core_n) + L" 个"),
                  core_n > 0,
                  core_n == 0 ? L"尚未安装，创建前请先下载一个核心"
                              : L"核心已就绪，会自动匹配游戏类型",
                  core_n == 0 ? L"去下载核心" : L"管理核心", "welcome-core",
                  core_n == 0, false);
        env_block(card.top + 236, L"模拟设备",
                  emu_n == 0 ? L"未配置" : (L"已配置 " + std::to_wstring(emu_n) + L" 个"),
                  emu_n > 0,
                  emu_n == 0 ? L"还没有模拟器，可先创建托管实例"
                             : L"模拟器已就绪，可绑定给执行器",
                  emu_n == 0 ? L"去配置模拟器" : L"管理模拟器", "welcome-emu",
                  false, true);
        gui_.text_centered_clipped({ x0, card.top + 332, xr, card.top + 350 },
                                   L"核心和模拟器可稍后调整", gui_.theme.faint, gui_.font_small);
    }

    // 第 3 步：任务与定时计划的说明和入口
    {
        RECT card = cards[2];
        int x0 = card.left + 16, xr = card.right - 16;
        gui_.text(x0, card.top + 114, L"任务与计划", gui_.theme.dim, gui_.font_small);
        gui_.text(x0, card.top + 136, L"创建执行器后可以：", gui_.theme.text, gui_.font_bold);
        const wchar_t* perks[3] = {
            L"自由组合每日任务，一键执行",
            L"按星期与时间自动触发",
            L"完成后退出游戏或自动休眠",
        };
        int py = card.top + 168;
        for (int i = 0; i < 3; ++i) {
            gui_.round_rect({ x0, py + 5, x0 + 6, py + 11 },
                            gui_.theme.primary, gui_.theme.primary, 3);
            gui_.text(x0 + 14, py, perks[i], gui_.theme.dim, gui_.font_small);
            py += 26;
        }
        RECT btn{ x0, card.top + 266, xr, card.top + 302 };
        if (gui_.button("welcome-schedules", btn, L"查看定时计划", 0)) page_ = "schedules";
        gui_.text_centered_clipped({ x0, card.top + 312, xr, card.top + 330 },
                                   L"创建执行器后再来编排任务", gui_.theme.faint, gui_.font_small);
    }

    gui_.text(left, y + card_h + 14, L"创建后可随时在左侧调整核心、模拟器和定时计划。",
              gui_.theme.faint, gui_.font_small);
}


void AutoHubWindow::page_executor(RECT content) {
    mj::Value ex;
    if (!find_executor(selected_exec_, ex)) {
        if (hub_->executors().empty()) {
            page_welcome(content);
            return;
        }
        gui_.text(content.left + 24, content.top + 40,
                  L"左侧「执行器」里选择一个实例，或点「＋ 新建执行器」创建。",
                  gui_.theme.dim, gui_.font);
        return;
    }
    std::string id = ex.get_str("id", "");
    std::string kind = ex.get_str("kind", "");
    std::string conn = ex.get_str("conn", "unknown");
    bool busy = is_exec_busy(id, ex);
    std::string acc_label = ex.get_str("account_label", "");
    int64_t task_count = ex.get_int("task_count", 0);
    std::string core_version = ex.get_str("core_version", "");

    std::vector<mj::Value> all_tasks = catalog_of(kind);
    // 首次打开未建队列的实例：按核心类型初始化合理的默认日常队列与顺序，
    // 避免全目录（含 CloseDown/Roguelike/Daemon/Stop 等）默认全勾选或顺序倒置。
    // 只在 state/task-lists.json 里该实例还没有记录时初始化一次，之后完全交给用户。
    if (!task_ui_seeded_[id] && !all_tasks.empty()) {
        task_ui_seeded_[id] = true;
        if (task_list_.find(id) == task_list_.end()) {
            // 先尝试从磁盘补读（可能已由 Hub::create_executor / CLI 提前写入）
            load_task_list();
            load_task_order();
            load_task_checks();
        }
        if (task_list_.find(id) == task_list_.end()) {
            std::set<std::string> known;
            for (const auto& t : all_tasks) {
                std::string nm = t.get_str("name", "");
                if (!nm.empty()) known.insert(nm);
            }
            if (kind == "maaend") {
                // 优先读取 MaaEndCore 官方预设队列「全套日常」(DailyFull)：按官方顺序、
                // enabled 初态与 option 覆盖值铺设，然后做默认调整（不默认勾选关游，
                // ADB 模式下前置并勾选 AndroidOpenGame）。
                bool applied = false;
                std::vector<mj::Value> presets = task_presets_of(id);
                for (const auto& p : presets) {
                    if (p.get_str("name", "") == "DailyFull") {
                        applied = apply_maaend_preset(id, p, /*notify=*/false);
                        break;
                    }
                }
                if (applied) {
                    bool changed = false;
                    // 默认队列统一不勾选关游任务，交由「完成后」开关管控
                    for (const char* cg : { "CloseGame", "CloseGamePC" }) {
                        if (task_checks_[id].erase(cg) > 0) {
                            task_ui_[id][cg].checked = false;
                            changed = true;
                        }
                    }
                    // ADB 托管模拟器默认前置并勾选启动游戏
                    ExecutorEntry ee;
                    bool adb_exec = hub_->get_executor(id, ee)
                        && (!ee.emulator_id.empty()
                            || ee.connect.get_str("mode", "") == "adb"
                            || ee.config.get_path_str("connect.mode", "") == "adb");
                    if (adb_exec && known.count("AndroidOpenGame")
                        && !task_list_[id].count("AndroidOpenGame")) {
                        task_list_[id].insert("AndroidOpenGame");
                        task_order_[id].insert(task_order_[id].begin(), "AndroidOpenGame");
                        task_checks_[id].insert("AndroidOpenGame");
                        TaskUiState st;
                        st.checked = true;
                        task_ui_[id]["AndroidOpenGame"] = std::move(st);
                        task_ui_init_[id].insert("AndroidOpenGame");
                        changed = true;
                    }
                    if (changed) {
                        save_task_list();
                        save_task_order();
                        save_task_checks();
                    }
                } else {
                    std::vector<std::string> order;
                    std::set<std::string> picked;
                    for (auto& t : all_tasks) {
                        std::string nm = t.get_str("name", "");
                        auto* ps = t.find("presets");
                        if (!ps || !ps->is_array()) continue;
                        for (auto& p : ps->items()) {
                            if (p.is_string() && p.as_string() == "DailyFull") {
                                if (picked.insert(nm).second) order.push_back(nm);
                                break;
                            }
                        }
                    }
                    if (!order.empty()) {
                        order = Hub::canonical_task_order("maaend", std::move(order));
                        task_list_[id] = picked;
                        task_order_[id] = order;
                        save_task_order();
                        save_task_list();
                    }
                }
            } else if (kind == "maa") {
                static const char* kDefaultMaa[] = {
                    "StartUp", "Recruit", "Infrast", "Fight", "Mall", "Award"
                };
                std::vector<std::string> order;
                std::set<std::string> picked;
                for (const char* nm : kDefaultMaa) {
                    if (known.count(nm) && picked.insert(nm).second) order.push_back(nm);
                }
                if (!order.empty()) {
                    task_list_[id] = picked;
                    task_order_[id] = order;
                    if (task_checks_.find(id) == task_checks_.end()) {
                        task_checks_[id] = picked;
                        save_task_checks();
                    }
                    save_task_order();
                    save_task_list();
                    ExecutorEntry ee;
                    hub_->get_executor(id, ee);
                    mj::Value defs = Hub::default_task_params_for("maa", ee.account_id);
                    for (auto& t : defs.members()) {
                        if (!t.second.is_object()) continue;
                        if (!hub_->task_params(id, t.first).members().empty()) continue;
                        for (auto& kv : t.second.members())
                            hub_->set_task_param(id, t.first, kv.first, kv.second);
                    }
                }
            } else if (kind == "src") {
                static const char* kDefaultSrc[] = {
                    "Start", "Dungeon", "DailyQuest", "BattlePass",
                    "Assignment", "Freebies", "Weekly", "DataUpdate", "Ornament"
                };
                static const char* kDefaultSrcChecked[] = {
                    "Start", "Dungeon", "DailyQuest", "BattlePass",
                    "Assignment", "Freebies", "Weekly"
                };
                std::vector<std::string> order;
                std::set<std::string> picked, checked;
                for (const char* nm : kDefaultSrc) {
                    if (known.count(nm) && picked.insert(nm).second) order.push_back(nm);
                }
                for (const char* nm : kDefaultSrcChecked) {
                    if (picked.count(nm)) checked.insert(nm);
                }
                if (!order.empty()) {
                    task_list_[id] = picked;
                    task_order_[id] = order;
                    if (task_checks_.find(id) == task_checks_.end()) {
                        task_checks_[id] = checked;
                        save_task_checks();
                    }
                    save_task_order();
                    save_task_list();
                    if (hub_->task_params(id, "Freebies").members().empty())
                        hub_->set_task_param(id, "Freebies", "redemption_code", mj::Value(false));
                }
            }
        }
    }
    auto task_entries = ordered_task_entries(id, all_tasks);
    std::vector<mj::Value> tasks;
    tasks.reserve(task_entries.size());
    for (auto& entry : task_entries) tasks.push_back(entry.second);

    // 官方 TaskQueueView：<Grid Margin="20"> + 三列 Width="*"（各占 1/3）
    //   col0 = 210 宽任务列表卡片 +「完成后」+ LinkStart/停止/等待并停止
    //   col1 = 任务设置面板（控件列 220 宽、居中）→ 常规/高级 → 今日关卡提示
    //   col2 = 纯日志流（下载卡片 + 信息流）
    // 只有左列卡片有独立背景（RegionBrushOpacity25 + 1px BorderBrush + CornerRadius 4），
    // 中/右列直接放在页面背景上。
    RECT frame{ content.left + 10, content.top + 8, content.right - 10, content.bottom - 12 };
    gui::Input saved_in = gui_.input();
    bool local_modal = show_add_task_ || show_post_action_ || show_preset_modal_
                    || ctx_menu_open_ || !renaming_task_.empty() || task_split_open_;
    // r32：浮层的关闭按钮本身是 button()（按下记 active_ / 松开比对），
    // 一旦点击链失灵，浮层就永远关不掉，而 local_modal 会清空整页输入
    // （复选框、输入框全体失效，左栏/顶栏仍可用）——除重启无法自愈。
    // 这里给一条不依赖鼠标的退出路径。
    if (local_modal && input_.vk == VK_ESCAPE) {
        show_add_task_ = false;
        show_post_action_ = false;
        show_preset_modal_ = false;
        ctx_menu_open_ = false;
        task_split_open_ = false;
        renaming_task_.clear();
        local_modal = false;
    }
    if (local_modal) gui_.begin(gui::Input{});
    const int COL_W = (frame.right - frame.left) / 3;
    RECT col0{ frame.left, frame.top, frame.left + COL_W, frame.bottom };
    RECT col1{ col0.right, frame.top, col0.right + COL_W, frame.bottom };
    RECT col2{ col1.right, frame.top, frame.right, frame.bottom };
    const bool connected = conn == "connected";
    const bool is_end = (kind == "maaend");
    const bool is_src = (kind == "src");
    const bool show_reload = connected && !is_end && !is_src;

    // col0 的 Grid Margin="10"，行 = *（列表卡片）/ Auto（完成后）/ Auto（按钮组）
    int LEFT_CARD_W = COL_W - 20 < 210 ? COL_W - 20 : 210;   // 官方 Border Width=210
    int LEFT_W = LEFT_CARD_W - 20 < 190 ? LEFT_CARD_W - 20 : 190;  // 官方内部 Grid Width=190
    const int ADD_ROW_H = 40;               // 卡片底部固定行：菜单 + 全选 + 反选/清空
    const int POST_H = 78;                  // 「完成后」标题 + Divider + 说明
    const int START_H = 60;                 // 官方按钮 Width=100 Height=50 Margin=5
    const int RELOAD_H = 22;                // 自动重载资源勾选行（仅 MAA 显示）
    int c0x = col0.left + 10 + (COL_W - 20 - LEFT_CARD_W) / 2;
    if (c0x < col0.left + 10) c0x = col0.left + 10;
    // 执行器切换在左侧栏，这里回到官方单实例布局
    RECT left_card{ c0x, col0.top + 10, c0x + LEFT_CARD_W,
                    col0.bottom - 10 - POST_H - START_H - (show_reload ? RELOAD_H : 0) };
    if (left_card.bottom - left_card.top < 160) left_card.bottom = left_card.top + 160;
    gui_.round_rect(left_card, gui_.theme.card_bg, gui_.theme.border, 4);

    // 左列内容区（卡片内 190px，左右各留 10px）
    RECT left_col{ left_card.left + 10, left_card.top, left_card.left + 10 + LEFT_W,
                   left_card.bottom };
    if (left_col.right > left_card.right - 10) left_col.right = left_card.right - 10;
    // ---------------- 右侧：任务设置 ----------------
    // 右侧展示的任务：优先用户选中项；未选中时按官方默认（理智作战 Fight）
    std::string sel_task;
    for (auto& entry : task_entries) {
        if (task_ui_[id][entry.first].selected) { sel_task = entry.first; break; }
    }
    if (sel_task.empty() && !task_entries.empty()) {
        for (auto& entry : task_entries) {
            if (task_type_name(entry.first) == "Fight") { sel_task = entry.first; break; }
        }
        if (sel_task.empty()) sel_task = task_entries[0].first;
    }

    // 任务切换过渡动画（官方 TransitioningContentControl）：
    // 任务变化时按列表位置定向滑入（TransitionOrientation=Vertical）
    // anim_active / anim_frac 已在上面声明，此处只更新状态
    // 任务切换过渡动画（官方 TransitioningContentControl 的 GDI 简化实现）
    bool anim_active = false;
    double anim_frac = 1.0;
    if (sel_task != panel_anim_task_ || id != panel_anim_exec_) {
        if (sel_task != panel_anim_task_) {
            int idx_new = -1, idx_old = -1;
            for (size_t k = 0; k < task_entries.size(); ++k) {
                const std::string& key = task_entries[k].first;
                if (key == sel_task) idx_new = (int)k;
                if (key == panel_anim_task_) idx_old = (int)k;
            }
            panel_anim_dir_ = (idx_old >= 0 && idx_new >= 0 && idx_new < idx_old) ? -1 : 1;
        }
        panel_anim_task_ = sel_task;
        panel_anim_exec_ = id;
        panel_anim_t0_ = util::now_sec();
    }
    if (!sel_task.empty()) {
        double el = (util::now_sec() - panel_anim_t0_) * 1000.0;
        if (el < PANEL_ANIM_MS) {
            anim_active = true;
            anim_frac = el / PANEL_ANIM_MS;
        }
    }


    // col1：任务设置。MAA 底部有「今日关卡小提示」；终末地 (MaaEnd) 无此概念，腾出完整列高。
    const int PANEL_W = is_src ? (COL_W - 10)
                               : (COL_W - 10 < 220 ? COL_W - 10 : 220);
    const bool has_adv = !is_end && !is_src && task_has_advanced(task_type_name(sel_task)) && !sel_task.empty();
    const int TG_H = has_adv ? 28 : 0;      // 仅 Fight 拆分常规/高级页
    std::vector<std::wstring> tip_lines;
    size_t activity_tip_begin = 0;
    if (!is_end && !is_src) {
        ensure_stage_catalog(id);
        const double now = util::now_sec();
        int wday = stage_catalog::game_day_of_week(now, stage_catalog_.server);
        if (wday == 2 || wday == 4 || wday == 6 || wday == 0) tip_lines.push_back(L"CE-6: \u9f99\u95e8\u5e01");
        if (wday == 1 || wday == 4 || wday == 6 || wday == 0) tip_lines.push_back(L"AP-5: \u7ea2\u7968");
        if (wday == 2 || wday == 3 || wday == 5 || wday == 0) tip_lines.push_back(L"CA-5: \u6280\u80fd");
        if (wday == 1 || wday == 3 || wday == 5 || wday == 6) tip_lines.push_back(L"SK-5: \u78b3");
        tip_lines.push_back(L"LS-6: \u7ecf\u9a8c");
        if (wday == 1 || wday == 4 || wday == 5 || wday == 0) tip_lines.push_back(L"PR-A-1/2: \u5976&\u76fe\u82af\u7247");
        if (wday == 1 || wday == 2 || wday == 5 || wday == 6) tip_lines.push_back(L"PR-B-1/2: \u672f&\u72d9\u82af\u7247");
        if (wday == 3 || wday == 4 || wday == 6 || wday == 0) tip_lines.push_back(L"PR-C-1/2: \u5148&\u8f85\u82af\u7247");
        if (wday == 2 || wday == 3 || wday == 6 || wday == 0) tip_lines.push_back(L"PR-D-1/2: \u8fd1&\u7279\u82af\u7247");
        if (wday == 1) tip_lines.push_back(L"\u5468\u4e00\u4e86\uff0c\u53ef\u4ee5\u6253\u527f\u706d\u4e86~");
        if (wday == 0) tip_lines.push_back(L"\u5468\u65e5\u4e86\uff0c\u8bb0\u5f97\u6253\u527f\u706d\u54e6~");
        activity_tip_begin = tip_lines.size();
        for (const auto& line : stage_catalog::today_activity_tips(stage_catalog_, now)) {
            tip_lines.push_back(gui::widen(line));
        }
    }
    const int SCROLL_GUTTER = 10;           // 右侧滚动条槽宽：内容与滑块之间留白，避免滑块压住控件
    const int TIP_H = (is_end || is_src) ? 0 : (24 + (int)tip_lines.size() * 16);      // 终末地 / 星铁不显示 MAA「今日开放关卡」提示
    int c1x = is_src ? col1.left + 6 : col1.left + (COL_W - (PANEL_W + 10)) / 2;
    if (c1x < col1.left + 2) c1x = col1.left + 2;
    if (c1x + PANEL_W > col1.right - 2) c1x = col1.right - 2 - PANEL_W;
    const int TG_TOP = col1.bottom - 10 - TIP_H - TG_H - (has_adv ? 6 : 0);
    const int TIP_TOP = col1.bottom - 10 - TIP_H;
    RECT right_col{ c1x, col1.top + 10, c1x + PANEL_W,
                    has_adv ? (TG_TOP - 8) : (col1.bottom - 10 - ((is_end || is_src) ? 0 : TIP_H + 6)) };
    // 未偏移的中列边界：底部按钮组与提示固定在列底部，不随动画偏移
    const int RC_LEFT = right_col.left;
    const int RC_RIGHT = right_col.right - SCROLL_GUTTER;
    const int RC_BOTTOM = right_col.bottom;
    if (right_col.bottom - right_col.top < 160) right_col.bottom = right_col.top + 160;
    if (anim_active) {
        // ease-out：1-(1-t)^2，模拟官方滑入
        double e = 1.0 - (1.0 - anim_frac) * (1.0 - anim_frac);
        int off = (int)((1.0 - e) * 28.0 * panel_anim_dir_);
        right_col.top += off;
        right_col.bottom += off;
    }
    // col2：日志流（官方 Grid.Column="2" Margin="10,10,0,10"）
    RECT log_col{ col2.left + 10, col2.top + 10, col2.right, col2.bottom - 10 };

    // ---------------- 左列：任务列表 ----------------
    // 官方左列无「任务列表」标题文字，直接是 ListBox（MinHeight=220）
    // MaaEnd 左列顶部多一行「官方预设队列」入口，列表起点随之让出 36px
    const int PRESET_ROW_H = is_end ? 36 : 0;
    const int SRC_HEADER_H = is_src ? 42 : 0;
    int list_top = left_card.top + 10 + PRESET_ROW_H + SRC_HEADER_H;
    int n = (int)tasks.size();
    // 官方 ItemContainer MinHeight=24.5；行高取 24 并把可视区对齐到整行，避免首屏把末行复选框切成半截。
    const int item_h = 24;
    int list_bottom = list_top + ((left_card.bottom - ADD_ROW_H - list_top) / item_h) * item_h;
    if (list_bottom < list_top) list_bottom = list_top;
    if (is_end) {
        RECT pb{ left_col.left, left_card.top + 6, left_col.right, left_card.top + 34 };
        if (gui_.button(("end-preset-" + id).c_str(), pb, L"\u5b98\u65b9\u9884\u8bbe\u961f\u5217", 0, !busy)) {
            show_preset_modal_ = !show_preset_modal_;
            show_add_task_ = false;
            show_post_action_ = false;
            task_split_open_ = false;
            ctx_menu_open_ = false;
            renaming_task_.clear();
        }
    }
    if (is_src) {
        RECT hb{ left_col.left, left_card.top + 5, left_col.right, left_card.top + 39 };
        gui_.round_rect(hb, gui_.theme.card_bg, gui_.theme.border, 4);
        gui_.text(hb.left + 8, hb.top + 4, L"★ StarRailCopilot", gui_.theme.accent_text, gui_.font_bold);
        gui_.text_clipped({ hb.left + 8, hb.top + 20, hb.right - 6, hb.top + 34 },
                          L"崩坏：星穹铁道 · 星铁速溶茶",
                          gui_.theme.dim, gui_.font_small);
    }

    // ---- 拖拽排序状态机（官方左列可拖动调整顺序，4px 移动阈值避免误触勾选/按钮）----
    if (!busy && gui_.input().pressed
        && gui_.input().mouse.x >= left_col.left + 20
        && gui_.input().mouse.x < left_col.right - SCROLL_GUTTER - 66
        && gui_.input().mouse.y >= list_top && gui_.input().mouse.y < list_bottom) {
        int idx = (gui_.input().mouse.y - (list_top - (int)scroll_["tasks-" + id])) / item_h;
        if (idx >= 0 && idx < n) {
            drag_pending_task_ = task_entries[idx].first;
            drag_start_y_ = gui_.input().mouse.y;
        }
    }
    if (busy) {
        drag_pending_task_.clear();
        drag_task_.clear();
        drop_before_ = -1;
    }
    if (!drag_pending_task_.empty() && !busy && gui_.input().down) {
        if (std::abs(gui_.input().mouse.y - drag_start_y_) >= 4) {
            drag_task_ = drag_pending_task_;
            drag_pending_task_.clear();
        }
    }
    if (!drag_task_.empty()) {
        drag_y_ = gui_.input().mouse.y;
        int base = list_top - (int)scroll_["tasks-" + id];
        int idx = (drag_y_ - base + item_h / 2) / item_h;
        if (idx < 0) idx = 0;
        if (idx > n) idx = n;
        drop_before_ = idx;
        if (!gui_.input().down) {
            int from = -1;
            for (int k = 0; k < n; ++k) {
                if (task_entries[k].first == drag_task_) { from = k; break; }
            }
            if (from >= 0 && drop_before_ >= 0 && drop_before_ != from
                && drop_before_ != from + 1) {
                int to = drop_before_;
                if (to > from) --to;
                std::string nm = drag_task_;
                task_order_[id].clear();
                for (auto& entry : task_entries) {
                    if (entry.first != nm) task_order_[id].push_back(entry.first);
                }
                if (to < 0) to = 0;
                if (to > (int)task_order_[id].size()) to = (int)task_order_[id].size();
                task_order_[id].insert(task_order_[id].begin() + to, nm);
                save_task_order();
                // 调度器按 task-lists.json 保序，拖拽后同步重写，避免定时顺序与界面不一致。
                save_task_list();
            }
            drag_task_.clear();
            drag_pending_task_.clear();
            drop_before_ = -1;
        }
    } else {
        if (!gui_.input().down) drag_pending_task_.clear();
        drop_before_ = -1;
    }

    gui_.begin_scroll({ left_col.left, list_top, left_col.right, list_bottom },
                      n * item_h + 8, scroll_["tasks-" + id]);
    int y = list_top - (int)scroll_["tasks-" + id];
    for (int ti = 0; ti < n; ++ti) {
        auto& entry = task_entries[(size_t)ti];
        const mj::Value& t = entry.second;
        std::string name = entry.first;
        std::string type = task_type_name(name);
        TaskUiState& ui = task_ui_[id][name];
        if (task_ui_init_[id].insert(name).second) {
            // 缺失勾选记录时不默认全选，避免把关游戏/肉鸽/停止等任务误勾上
            auto cit = task_checks_.find(id);
            ui.checked = cit != task_checks_.end() && cit->second.count(name) > 0;
        }
        if (y + item_h < list_top) { y += item_h; continue; }
        if (y + item_h - 1 > list_bottom) break;
        // 右侧留出滚动条槽：齿轮不贴着滑块，行悬停/选择也不会被滚动条压住
        RECT item{ left_col.left, y, left_col.right - SCROLL_GUTTER, y + item_h - 1 };
        bool hov = gui_.input().mouse.x >= item.left && gui_.input().mouse.x < item.right
                && gui_.input().mouse.y >= item.top && gui_.input().mouse.y < item.bottom;
        // 官方 NoSelectedHighlightListBoxItemStyle：
        //   默认与选中背景都是 RegionBrushOpacity25（选中不高亮，只文字变深），
        //   hover = MouseOverRegionBrushOpacity75，且没有边框线（BorderThickness=0）；
        //   状态色仅在本/上次运行有结果时叠加（InProgress 蓝 / Completed 绿 / Error 红，
        //   均为 #20 Alpha 叠在白底上）。当前显示设置的任务只由齿轮变 Primary 表示。
        std::string running = hub_->running_task_of(id);
        std::string last_res = hub_->last_task_result(id, type);
        COLORREF fill_c;
        if (running == type) fill_c = gui_.theme.status_running;
        else if (last_res == "error") fill_c = gui_.theme.status_error;
        else if (last_res == "skipped") fill_c = gui_.theme.status_skipped;
        else if (last_res == "ok") fill_c = gui_.theme.status_done;
        else if (hov) fill_c = gui_.theme.item_hover;
        else fill_c = gui_.theme.item_bg;
        if (drag_task_ == name) fill_c = gui_.theme.primary_light;
        gui_.round_rect(item, fill_c, fill_c, 4);
        // 官方 CheckBox MaxWidth=140
        // 官方 ItemContainer Padding=10,0,0,0
        // 复选框矩形 = 整个任务项（内部自行垂直居中）
        RECT cbr{ item.left + 2, item.top, item.left + 2 + 140, item.bottom };
        std::wstring label = display_name(kind, type);
        auto al = task_alias_.find(id + "|" + name);
        if (al != task_alias_.end() && !al->second.empty()) {
            label = gui::widen(al->second);
        }
        if (kind == "maa" && type == "DepotMaintain")
            label += L"（未支持）";
        // 齿轮始终保留在右端；hover 时复制/重命名/删除出现在齿轮左侧。
        // 任务名在 hover 时收窄，避免文字与操作按钮重叠。
        const int ACT_W = 66;                    // 3 × 22
        const int gear_left = item.right - 22;   // 16px 图标 + 6px 右边距
        const int act_left = gear_left - 4 - ACT_W;
        RECT lr = cbr;
        if (hov && !busy && act_left - 2 > lr.left + 40) lr.right = act_left - 2;
        CheckState st = ui.once ? CheckState::Once
                                : (ui.checked ? CheckState::On : CheckState::Off);
        bool prev_checked = ui.checked;
        bool state_changed = gui_.checkbox3(("cb-" + id + "-" + name).c_str(), lr, label, st,
                                           nullptr, !hov, !busy);
        if (state_changed) {
            if (st == CheckState::Once) {
                // Once 是覆盖态，不能把原始 checked=true 写成 false。
                ui.once = true;
            } else {
                ui.checked = st == CheckState::On;
                ui.once = false;
            }
        }
        if (ui.checked != prev_checked) sync_task_checks(id, task_entries);
        bool act_hit = false;
        if (hov && !busy) {
            // hover 操作按钮（从左往右：复制、重命名、删除）
            int bx = act_left;
            int by = item.top + ((item.bottom - item.top) - 22) / 2;
            struct Act { const wchar_t* tip; int kind; };
            const Act acts[] = {
                { L"\u590d\u5236", 0 },
                { L"\u91cd\u547d\u540d", 1 },
                { L"\u5220\u9664", 2 },
            };
            for (auto& a : acts) {
                RECT br{ bx, by, bx + 22, by + 22 };
                bool bh = gui_.input().mouse.x >= br.left
                       && gui_.input().mouse.x < br.right
                       && gui_.input().mouse.y >= br.top
                       && gui_.input().mouse.y < br.bottom;
                if (bh) gui_.round_rect(br, gui_.theme.hover, gui_.theme.hover, 3);
                RECT ir{ br.left + 4, br.top + 4, br.right - 4, br.bottom - 4 };
                if (a.kind == 0) gui_.icon_copy_task(ir, gui_.theme.dim);
                else if (a.kind == 1) gui_.icon_rename_task(ir, gui_.theme.dim);
                else gui_.icon_delete_task(ir, gui_.theme.err);
                if (bh && gui_.input().pressed) {
                    act_hit = true;
                    if (a.kind == 1) {
                        renaming_task_ = name;
                        rename_exec_ = id;
                        auto alr = task_alias_.find(id + "|" + name);
                        rename_buf_ = alr == task_alias_.end() ? "" : alr->second;
                    } else if (a.kind == 0) {
                        duplicate_task(id, name);
                    } else {
                        request_remove_task(id, name);
                        set_notice("\u8bf7\u786e\u8ba4\u662f\u5426\u5220\u9664\u4efb\u52a1");
                    }
                }
                bx += 22;
            }
        }
        int isz = 16;
        int iy = item.top + ((item.bottom - item.top) - isz) / 2;
        gui_.icon_gear({ gear_left, iy, gear_left + isz, iy + isz },
                       (name == sel_task) ? gui_.theme.primary : gui_.theme.dim);
        if (hov && !act_hit && gui_.input().pressed) {
            for (auto& kv : task_ui_[id]) kv.second.selected = false;
            ui.selected = true;
        }
        // 右键 = 打开任务菜单（官方 ContextMenu）
        if (hov && !act_hit && gui_.input().rpressed) {
            ctx_menu_open_ = true;
            ctx_menu_x_ = gui_.input().mouse.x;
            ctx_menu_y_ = gui_.input().mouse.y;
            ctx_menu_task_ = name;
            ctx_menu_exec_ = id;
        }
        y += item_h;
    }
    if (!drag_task_.empty() && drop_before_ >= 0) {
        int line_y = list_top - (int)scroll_["tasks-" + id] + drop_before_ * item_h - 1;
        if (line_y >= list_top && line_y < list_bottom) {
            gui_.fill({ left_col.left + 2, line_y, left_col.right - SCROLL_GUTTER - 2, line_y + 2 },
                      gui_.theme.primary);
        }
    }
    gui_.end_scroll();

    // 官方左列底部 40px 行（Grid.Row=1，RowDefinition Height="40"）：
    //   MenuButton 30x30（TaskQueueAddTaskIcon）| 全选 | 反选/清空，三段同高相邻
    RECT split_anchor{};
    {
        int ry = left_card.bottom - ADD_ROW_H + (ADD_ROW_H - 30) / 2;
        int lx = left_col.left;
        int rw = left_col.right - left_col.left;
        std::vector<RECT> cells;
        int hit = gui_.button_group(
            ("taskgrp-" + id).c_str(), { lx, ry, lx + rw, ry + 30 },
            { L"", L"\u5168\u9009", L"\u53cd\u9009" }, { 30, 0, 0 }, 0, &cells, !busy);
        if (cells.size() == 3) split_anchor = cells[2];
        if (hit == 0) {
            show_add_task_ = !show_add_task_;
            task_split_open_ = false;
        } else if (hit == 1) {
            for (auto& entry : task_entries) task_ui_[id][entry.first].checked = true;
            task_split_open_ = false;
        } else if (hit == 2) {
            if (cells.size() == 3 && gui_.input().mouse.x >= cells[2].right - 18) {
                task_split_open_ = !task_split_open_;
            } else {
                for (auto& entry : task_entries) {
                    TaskUiState& s = task_ui_[id][entry.first];
                    s.checked = !s.checked;
                }
                task_split_open_ = false;
            }
        }
        if (hit == 1 || (hit == 2 && !task_split_open_)) sync_task_checks(id, task_entries);
        if (!cells.empty())
            gui_.icon_add_task({ cells[0].left + 8, cells[0].top + 8,
                                 cells[0].left + 22, cells[0].bottom - 8 },
                               gui_.theme.primary);
        // 官方末格是 SplitButton：右侧下拉箭头（点击弹出 反选 / 清空）
        if (cells.size() == 3) {
            RECT& last = cells[2];
            gui_.fill({ last.right - 18, last.top + 4, last.right - 17, last.bottom - 4 },
                      gui_.theme.border);
            gui_.icon_chevron_down({ last.right - 16, last.top, last.right - 4, last.bottom },
                                    gui_.theme.dim);
        }
    }

    bool sel_valid = false;
    for (auto& entry : task_entries) {
        if (entry.first == sel_task) { sel_valid = true; break; }
    }
    if (!sel_valid) {
        // 选中项不在当前目录中（任务下线/名称变化）：提示而不是静默显示别的任务
        if (!sel_task.empty()) {
            int rx0 = right_col.left + 16;
            gui_.text(rx0, right_col.top + 16,
                      L"\u4efb\u52a1\u300c" + gui::widen(sel_task) +
                      L"\u300d\u4e0d\u5728\u5f53\u524d\u6838\u5fc3\u7684\u4efb\u52a1\u76ee\u5f55\u4e2d",
                      gui_.theme.warn, gui_.font);
            gui_.text(rx0, right_col.top + 40,
                      L"\u8bf7\u5728\u5de6\u4fa7\u91cd\u65b0\u9009\u62e9\u4efb\u52a1\uff0c\u6216\u66f4\u65b0\u6838\u5fc3\u7248\u672c",
                      gui_.theme.dim, gui_.font_small);
        }
    }

    int rx = right_col.left;
    const std::string sel_type = task_type_name(sel_task);
    if (!sel_task.empty() && sel_valid) {
        TaskUiState& ui = task_ui_[id][sel_task];
        // 参数加载改为事件驱动（r24 P0）：只在首次使用、切换执行器/任务、导入完成
        // 时从 Hub 同步一次；其余帧以 ui.params 为权威，不再每帧拷贝再写回
        std::map<std::string, mj::Value> panel_before;
        {
            std::string sync_key = id + "|" + sel_task;
            bool first_use = panel_loaded_.insert(sync_key).second;
            bool need_reload = panel_params_stale_ || first_use || sync_key != panel_synced_key_;
            if (need_reload && !gui_.focused_with_prefix(sync_key + ":")) {
                panel_synced_key_ = sync_key;
                panel_params_stale_ = false;
                mj::Value saved = hub_->task_params(id, sel_task);
                for (auto& kv : saved.members()) {
                    // "__once_" 前缀为一次性标记，不持久化
                    if (kv.first.rfind("__once_", 0) == 0) continue;
                    ui.params[kv.first] = kv.second;
                }
            }
            panel_before = ui.params;
        }
        // 官方：ScrollViewer Grid.Row=0 → SimpleStackPanel Width=220，
        // 面板直接坐在页面背景上——无大标题、无独立卡片、无左侧竖线
        const mj::Value* spec = nullptr;
        for (auto& entry : task_entries) {
            if (entry.first == sel_task) { spec = &entry.second; break; }
        }
        std::vector<mj::Value> specs;
        if (spec) {
            if (auto* ps = spec->find("params"); ps && ps->is_array()) specs = ps->items();
        }
        int panel_h = RC_BOTTOM - right_col.top;
        if (panel_h < 80) panel_h = 80;
        // 内容高度：用上一帧实测值（首帧先按视口高，画完立刻校正）。
        // 原来按 specs 条数×40 估，估多了会把滚动条拉出一屏空白，估少了够不到底部。
        std::string skey = "panel-" + id + "-" + sel_task;
        float& psy = scroll_[skey];
        int& measured = content_h_[skey];
        int content_h = measured > 0 ? measured : panel_h;
        int panel_start_y = right_col.top - (int)psy;
        gui_.begin_scroll({ rx, right_col.top, right_col.right, RC_BOTTOM },
                          content_h, psy);
        // 滚动偏移必须真的减进内容起点，否则滚轮只动滚动条、内容不动
        if (!is_src) ensure_stage_catalog(id);
        PanelCtx pctx{ gui_, rx, panel_start_y, RC_RIGHT,
                       ui.params, id, sel_task, kind, advanced_view_,
                       nullptr,
                       [this, id, sel_task](const std::string& key, const wchar_t* title, const wchar_t* filter) {
                           std::wstring t = title ? title : L"";
                           std::wstring f;
                           if (filter) {
                               size_t i = 0;
                               while (filter[i] || filter[i + 1]) ++i;
                               f.assign(filter, i + 2);
                           }
                           defer_ui([this, id, sel_task, key, t, f] {
                               std::string picked = browse_file_dialog(
                                   t.empty() ? nullptr : t.c_str(),
                                   f.empty() ? nullptr : f.c_str());
                               if (!picked.empty()) {
                                   hub_->set_task_param(id, sel_task, key, mj::Value(picked));
                                   panel_params_stale_ = true;
                               }
                           });
                       },
                       [this] { return &stage_catalog_; } };
        pctx.visible_bottom = RC_BOTTOM;
        if (sel_type == "StartUp") {
            // 这些增强项尚未接入 MaaAdapter，明确禁用，避免“保存但无效”的伪控件。
            for (const char* key : { "mumu_extras", "mumu_bridge", "ld_extras", "ld_manual_index" })
                gui_.set_control_disabled((id + ":" + sel_task + ":" + key).c_str(), true);
        }
        if (kind == "maa" && sel_type == "UserDataUpdate") {
            gui_.text_clipped({ rx, pctx.y, right_col.right, pctx.y + 20 },
                              L"与队列中的识别任务合并，不重复执行",
                              gui_.theme.dim, gui_.font_small);
            pctx.note_bottom(pctx.y + 20);
            pctx.y += 22;
            gui_.text_clipped({ rx, pctx.y, right_col.right, pctx.y + 20 },
                              L"触发间隔须为 0，否则跳过更新",
                              gui_.theme.warn, gui_.font_small);
            pctx.note_bottom(pctx.y + 20);
            pctx.y += 22;
            // 副本也使用专用面板；保留完整 key 区分控件与配置。
            panel_user_data_update(pctx);
        } else if (kind == "maa" && sel_type == "DepotMaintain") {
            gui_.text_clipped({ rx, pctx.y, right_col.right, pctx.y + 20 },
                              L"库存保持暂未支持，运行时跳过",
                              gui_.theme.warn, gui_.font_small);
            pctx.note_bottom(pctx.y + 20);
            pctx.y += 24;
            gui_.tip_line(rx, pctx.y, RC_RIGHT, L"该任务尚未接入核心，当前无可生效配置项");
            pctx.note_bottom(pctx.y + 16);
            pctx.y += 20;
        } else {
            draw_task_panel(pctx, &specs);
        }
        // 面板三态与任务勾选共用同一规则：Once 只覆盖本次运行，原始 bool 不得变 false。
        for (auto& kv : ui.params) {
            if (kv.first.rfind("__once_", 0) != 0 || !kv.second.as_bool(false)) continue;
            std::string base = kv.first.substr(7);
            bool original = false;
            auto bit = panel_before.find(base);
            if (bit != panel_before.end()) {
                original = bit->second.as_bool(false);
            } else {
                for (auto& spec_item : specs) {
                    if (spec_item.get_str("name", "") != base || !spec_item.has("default")) continue;
                    original = spec_item["default"].as_bool(false);
                    break;
                }
            }
            if (original) ui.params[base] = mj::Value(true);
        }
        measured = pctx.y - panel_start_y + 16;
        if (measured < panel_h) measured = panel_h;
        // 滚动区底边不把控件切成半截：把最后一个完整可见控件之后的残行擦回页面底色
        // （内容高度仍用 measured 计入滚动范围，滚下去即可看到被收起的那一行）。
        if (pctx.y > RC_BOTTOM && pctx.safe_bottom > right_col.top && pctx.safe_bottom < RC_BOTTOM) {
            gui_.fill({ rx, pctx.safe_bottom, RC_RIGHT, RC_BOTTOM }, gui_.theme.bg);
        }
        // 面板修改写回持久层（一次性标记除外）：与帧初快照逐键对比，只写真正变过的键
        for (auto& kv : ui.params) {
            if (kv.first.rfind("__once_", 0) == 0) continue;
            auto bit = panel_before.find(kv.first);
            if (bit != panel_before.end() && mj::Value::dump(bit->second) == mj::Value::dump(kv.second))
                continue;
            hub_->set_task_param(id, sel_task, kv.first, kv.second);
        }
        gui_.end_scroll();
    }

    // 中列 Grid.Row=1：常规设置 / 高级设置（仅对拆分为两页的任务显示，避免无效切换）
    {
        if (has_adv) {
            int gh = gui_.option_strip(("tg-" + id + "-" + sel_task).c_str(),
                                       { RC_LEFT, TG_TOP, RC_RIGHT, TG_TOP + TG_H },
                                       { L"\u5e38\u89c4\u8bbe\u7f6e", L"\u9ad8\u7ea7\u8bbe\u7f6e" },
                                       advanced_view_ ? 1 : 0, false, true);
            if (gh == 0) advanced_view_ = false;
            if (gh == 1) advanced_view_ = true;
        }
    }

    // 中列 Grid.Row=2（仅 MAA 显示「今日关卡小提示」，终末地/星铁无需该卡片）
    if (!is_end && !is_src) {
        int tx = col1.left + (COL_W - 200) / 2;
        if (tx < col1.left + 2) tx = col1.left + 2;
        gui_.text(tx, TIP_TOP + 2, L"\u4eca\u65e5\u5173\u5361\u5c0f\u63d0\u793a:",
                  gui_.theme.text, gui_.font_bold);
        RECT hint_r{ tx + 186, TIP_TOP + 2, tx + 200, TIP_TOP + 16 };
        gui_.round_rect(hint_r, gui_.theme.card_bg, gui_.theme.faint, 7);
        gui_.text(hint_r.left + 4, hint_r.top + 1, L"?", gui_.theme.faint, gui_.font_small);
        for (size_t i = 0; i < tip_lines.size(); ++i) {
            RECT line_r{ tx + 12, TIP_TOP + 22 + (int)i * 16, tx + 200, TIP_TOP + 22 + (int)(i + 1) * 16 };
            gui_.text_clipped(line_r, tip_lines[i],
                              i >= activity_tip_begin ? gui_.theme.primary : gui_.theme.trace_text,
                              gui_.font_small);
        }
    }

    // ---------------- col0 底部（官方 Grid.Row=1 / Row=2）----------------
    //   Row1 = 「完成后」：ActionTitle + Divider + ActionDescription，右侧齿轮 RadioButton
    //   Row2 = Link Start! / 停止（官方同一时刻只可见一个，Width=100 Height=50 Margin=5，居中）
    //          其下 = 自动重载资源（CanShowAutoReload 时可见）
    // Grid.Row=1：完成后（官方 StackPanel Width=210 = 内层 185 文本 + 右侧齿轮）
    {
        int py = left_card.bottom;
        int txt_w = 185;                    // 官方内层 StackPanel Width=185
        if (txt_w > LEFT_CARD_W - 25) txt_w = LEFT_CARD_W - 25;
        std::wstring post_title = L"\u5b8c\u6210\u540e";
        int tw = gui_.text_size(post_title, gui_.font).cx;
        // \u6807\u9898\u3001\u5206\u9694\u7ebf\u3001\u8bf4\u660e\u5171\u7528 txt_w \u7684\u4e2d\u8f74\uff0c\u907f\u514d\u4e09\u8005\u5404\u81ea\u504f\u79fb\uff08\u539f\u8bf4\u660e\u5de6\u5bf9\u9f50\u3001\u6807\u9898\u504f\u53f3 10px\uff09
        gui_.text(c0x + (txt_w - tw) / 2, py + 15, post_title,
                  gui_.theme.text, gui_.font);
        gui_.divider({ c0x + 10, py + 39, c0x + txt_w - 10, py + 40 });
        gui_.text_centered_clipped({ c0x + 10, py + 47, c0x + txt_w - 10, py + POST_H },
                                   post_action_desc(id), gui_.theme.dim, gui_.font_small);
        // 齿轮 RadioButton：Background=Transparent、BorderThickness=0、
        // Foreground=SecondaryTextBrush，高亮色 = Primary（打开完成后设置浮层）
        RECT gear{ c0x + txt_w + 4, py + (POST_H - 20) / 2,
                   c0x + txt_w + 24, py + (POST_H + 20) / 2 };
        bool gear_hov = gui_.hovered(gear);
        gui_.icon_gear(gear, (show_post_action_ || gear_hov) ? gui_.theme.primary
                                                             : gui_.theme.dim);
        if (gear_hov && gui_.input().pressed) show_post_action_ = !show_post_action_;
    }

    // Grid.Row=2：Link Start! / 停止 —— 官方可见性互斥，同一时刻只画一个 100x50
    {
        const int BW = 100, BH = 50;
        int by = left_card.bottom + POST_H;
        int bx = c0x + (LEFT_CARD_W - BW) / 2;
        RECT main_btn{ bx, by + 5, bx + BW, by + 5 + BH };
        if (busy) {
            const std::string running_task = hub_->running_task_of(id);
            const bool roguelike_running = (kind == "maa")
                && task_type_name(running_task) == "Roguelike";
            if (roguelike_running) {
                int gx = c0x + (LEFT_CARD_W - 200) / 2;
                if (gx < c0x) gx = c0x;
                int hit = gui_.button_group("btn-roguelike-controls",
                    { gx, by + 5, gx + 200, by + 5 + BH },
                    { L"\u505c\u6b62", L"\u7b49\u5f85\u5e76\u505c\u6b62" }, { 100, 100 });
                if (hit == 0) {
                    post_action([this, id] { hub_->request_stop_executor(id); }, "\u505c\u6b62");
                } else if (hit == 1 && wait_stop_exec_.empty()) {
                    wait_stop_exec_ = id;
                    wait_stop_started_ = util::now_sec();
                    set_notice("\u7b49\u5f85\u5f53\u524d\u6218\u6597\u7ed3\u675f\uff1b\u6700\u957f\u7b49\u5f85 10 \u5206\u949f\u540e\u505c\u6b62");
                }
            } else if (gui_.button("btn-stop-exec", main_btn, L"\u505c\u6b62", 0)) {
                post_action([this, id] { hub_->request_stop_executor(id); }, "\u505c\u6b62");
            }
        } else {
            // 官方 LinkStart = MaaButtonDefaultStyle（RegionBrushOpacity25 白底 +
            // PrimaryTextBrush 前景）、IconElement.Geometry=x:Null —— 不是蓝色按钮
            if (gui_.button("btn-linkstart-exec", main_btn, is_src ? L"开始执行" : L"Link Start!", 0)) {
                auto steps = collect_checked_steps(id);
                post_action([this, id, steps = std::move(steps)]() mutable {
                    launch_ui_sequence(id, std::move(steps), "\u94fe\u63a5\u5f00\u59cb");
                }, "\u94fe\u63a5\u5f00\u59cb");
            }
        }
        // 自动重载资源（仅 MAA 显示；终末地无热重载资源选项）
        if (show_reload) {
            std::wstring ar_label = L"\u81ea\u52a8\u91cd\u8f7d\u8d44\u6e90";
            int ar_w = 24 + gui_.text_size(ar_label, gui_.font).cx;
            int ar_x = c0x + (LEFT_CARD_W - ar_w) / 2;
            CheckState st = auto_reload_ ? CheckState::On : CheckState::Off;
            gui_.checkbox3("auto-reload",
                           { ar_x, by + START_H, ar_x + ar_w, by + START_H + RELOAD_H },
                           ar_label, st);
            auto_reload_ = (st == CheckState::On);
        }
    }

    // ---------------- col2：状态灯 + 日志流 ----------------
    {
        const bool game_running = ex.get_bool("game_running", false);
        RECT top_bar{ log_col.left, log_col.top, log_col.right, log_col.top + 24 };
        // 执行器工作态（含「正在拉起模拟器」）优先显示运行色，任务/拉起期间一眼可见。
        COLORREF dot = conn == "failed" ? gui_.theme.err :
                       busy ? gui_.theme.primary :
                       connected ? gui_.theme.ok :
                       (conn == "connecting" || game_running) ? gui_.theme.warn : gui_.theme.faint;
        gui_.round_rect({ top_bar.left + 4, top_bar.top + 7, top_bar.left + 14, top_bar.top + 17 },
                        dot, dot, 5);

        int btn_right = top_bar.right;
        if (!is_end) {
            RECT clr_btn{ btn_right - 46, top_bar.top + 1, btn_right, top_bar.top + 22 };
            if (gui_.button("maa-log-clear", clr_btn, L"\u6e05\u7a7a", 0)) {
                int64_t ts = (int64_t)util::now_sec();
                maa_log_cleared_ts_[id] = ts;
                clear_log_history(id, ts);
                log_follow_tail_.insert(id);
                scroll_["log-" + id] = 0;
            }
            btn_right = clr_btn.left - 6;
        }
        RECT edit_btn{ btn_right - 46, top_bar.top + 1, btn_right, top_bar.top + 22 };
        if (gui_.button("btn-edit-exec", edit_btn, L"\u7f16\u8f91", 0)) {
            open_edit_executor(id);
        }

        RECT feed{ log_col.left, top_bar.bottom + 6, log_col.right, log_col.bottom };
        draw_log_column(feed, id, kind);
    }

    // ---------------- 浮层（最上层）----------------
    if (local_modal) gui_.begin(saved_in);
    gui_.flush_combo_popup();   // 下拉层要盖住本帧后续控件，但仍在模态浮层之下
    if (task_split_open_ && split_anchor.right > split_anchor.left) {
        const int mw = 84, mh = 56;
        RECT pop{ split_anchor.right - mw, split_anchor.top - mh - 4,
                  split_anchor.right, split_anchor.top - 4 };
        gui_.round_rect(pop, gui_.theme.panel, gui_.theme.border, 4);
        RECT r1{ pop.left + 2, pop.top + 2, pop.right - 2, pop.top + 27 };
        RECT r2{ pop.left + 2, pop.top + 29, pop.right - 2, pop.bottom - 2 };
        if (gui_.button("split-invert", r1, L"\u53cd\u9009", 0, !busy)) {
            for (auto& entry : task_entries) {
                TaskUiState& s = task_ui_[id][entry.first];
                s.checked = !s.checked;
            }
            sync_task_checks(id, task_entries);
            task_split_open_ = false;
        } else if (gui_.button("split-clear", r2, L"\u6e05\u7a7a", 0, !busy)) {
            for (auto& entry : task_entries) {
                TaskUiState& s = task_ui_[id][entry.first];
                s.checked = false;
                s.once = false;
            }
            sync_task_checks(id, task_entries);
            task_split_open_ = false;
        } else if (gui_.input().pressed && !gui_.hovered(pop) && !gui_.hovered(split_anchor)) {
            task_split_open_ = false;
        }
    }
    if (show_add_task_) draw_add_task_overlay(frame, id, kind, busy);
    if (show_post_action_) draw_post_action(frame, id);
    if (show_preset_modal_) draw_preset_overlay(frame, id, busy);
    draw_task_ctx_menu();
    draw_rename_box(frame, id);
}


// ================================================================ 执行器管理
static std::wstring kind_game_cn(const std::string& kind) {
    if (kind == "maa") return L"明日方舟";
    if (kind == "maaend") return L"终末地";
    if (kind == "src") return L"星穹铁道";
    return gui::widen(kind.empty() ? "-" : kind);
}

void AutoHubWindow::page_executors(RECT content) {
    mj::Value snap = snapshot_fields({ "emulators", "executors" });

    RECT form{ content.left, content.top, content.right, content.top + 52 };
    gui_.panel(form);
    int fx = form.left + 16;
    int fy = form.top + 13;
    gui_.text_input("exec-form-label", { fx, fy, fx + 220, fy + 26 },
                    exec_form_label_, L"执行器名称（留空自动命名）");
    fx += 230;
    int gi = gui_.option_strip("exec-form-kind", { fx, fy, fx + 300, fy + 26 },
                               { L"明日方舟 (MAA)", L"终末地 (MaaEnd)", L"星穹铁道 (SRC)" }, exec_form_kind_);
    if (gi >= 0) exec_form_kind_ = gi;
    fx += 310;
    if (gui_.button("exec-form-add", { fx, fy, fx + 120, fy + 26 }, L"＋ 新建执行器", 1)) {
        std::string kind = exec_form_kind_ == 0 ? "maa" : (exec_form_kind_ == 1 ? "maaend" : "src");
        std::string label = exec_form_label_;
        if (label.empty()) {
            int n = 1;
            for (auto& e : hub_->executors()) if (e.kind == kind) ++n;
            label = (kind == "maa" ? "MAA " : (kind == "maaend" ? "MaaEnd " : "StarRailCopilot ")) + std::to_string(n);
        }
        exec_form_label_.clear();
        post_action([this, kind, label] {
            std::string id = hub_->create_executor(kind, label, "");
            if (id.empty()) {
                const std::string why = hub_->last_executor_error();
                const std::string kind_name = kind == "maa" ? "MAA"
                                            : (kind == "maaend" ? "MaaEnd" : "StarRailCopilot");
                if (why.find("没有可用核心") != std::string::npos) {
                    show_core_download_ = true;
                    set_notice("还没有 " + kind_name + " 核心，已打开下载窗口；下载完成后会自动创建默认执行器");
                } else {
                    set_notice("创建失败：" + why);
                }
                return;
            }
            hub_->ensure_worker(id);
            set_notice("已创建执行器 " + label);
        }, "新建执行器");
    }

    RECT panel{ content.left, content.top + 64, content.right, content.bottom };
    gui_.panel(panel, L"⚙ 执行器列表");
    std::string binding_notice;
    {
        std::lock_guard<std::mutex> lk(msg_mtx_);
        binding_notice = action_now_ == "更新账号绑定" ? "正在更新账号绑定…" : account_binding_notice_;
    }
    gui_.text_clipped({ panel.left + 150, panel.top + 10, panel.right - 14, panel.top + 31 },
                      gui::widen(binding_notice), gui_.theme.dim, gui_.font_small);
    int ty = panel.top + 38;
    int pw = panel.right - panel.left;
    int cols[] = { panel.left + pw * 2 / 100,  panel.left + pw * 15 / 100,
                   panel.left + pw * 24 / 100, panel.left + pw * 47 / 100,
                   panel.left + pw * 62 / 100, panel.left + pw * 70 / 100 };
    const wchar_t* heads[] = { L"名称", L"类型", L"账号绑定", L"连接 / 托管模拟器", L"状态", L"操作" };
    for (int i = 0; i < 6; ++i) gui_.text(cols[i], ty, heads[i], gui_.theme.dim, gui_.font_small);
    ty += 22;
    gui_.fill({ panel.left + 12, ty - 4, panel.right - 12, ty - 3 }, gui_.theme.border);

    std::vector<mj::Value> execs;
    if (auto* a = snap.find("executors"); a && a->is_array()) execs = a->items();
    std::map<std::string, std::string> emu_names;
    if (auto* ems = snap.find("emulators"); ems && ems->is_array()) {
        for (const auto& em : ems->items()) {
            emu_names[em.get_str("id", "")] = em.get_str("name", "") + " (" + em.get_str("adb_serial", "") + ")";
        }
    }
    const std::vector<Account> all_accounts = hub_->accounts().list();

    int row_h = 36;
    gui_.begin_scroll({ panel.left + 10, ty, panel.right - 10, panel.bottom - 10 },
                      (int)execs.size() * row_h + 10, scroll_["exec_mgr"]);
    int ry = ty + 6 - (int)scroll_["exec_mgr"];
    if (execs.empty()) {
        gui_.text(panel.left + 16, ry + 6, L"尚未创建执行器", gui_.theme.dim, gui_.font_small);
    }
    for (const auto& ex : execs) {
        if (ry + row_h <= ty) { ry += row_h; continue; }
        if (ry >= panel.bottom - 10) break;

        std::string id = ex.get_str("id", "");
        std::string kind = ex.get_str("kind", "");
        std::string label = ex.get_str("label", id);
        std::string conn = ex.get_str("conn", "unknown");
        std::string run = ex.get_str("run", "idle");
        std::string emu_id = ex.get_str("emulator_id", "");

        std::string target = "-";
        if (!emu_id.empty() && emu_names.count(emu_id)) {
            target = "托管: " + emu_names[emu_id];
        } else if (auto* ctrl = ex.find("controller"); ctrl && ctrl->is_object()) {
            std::string m = ctrl->get_str("mode", "win32");
            std::string addr = ctrl->get_str("address", "");
            target = (m == "adb" && !addr.empty()) ? ("ADB: " + addr) : m;
        }

        std::wstring st_txt = run == "running" ? L"运行中"
                            : conn == "connected" ? L"已连接"
                            : conn == "failed" ? L"连接失败" : L"未连接";
        COLORREF st_col = run == "running" ? gui_.theme.primary
                        : conn == "connected" ? gui_.theme.ok
                        : conn == "failed" ? gui_.theme.err : gui_.theme.dim;

        gui_.text_clipped({ cols[0], ry + 4, cols[1] - 8, ry + 24 },
                          gui::widen(label), gui_.theme.text, gui_.font_small);
        gui_.text(cols[1], ry + 6, kind_game_cn(kind), gui_.theme.dim, gui_.font_small);

        // 仅列出同游戏账号。选项用稳定 ID，弹层打开期间列表变化也不会错绑。
        static constexpr char account_prefix[] = "account:";
        std::vector<std::wstring> aopts{ L"未绑定" };
        std::vector<std::string> akeys{ "unbind" };
        const std::string cur_aid = ex.get_str("account_id", "");
        int acur = cur_aid.empty() ? 0 : -1;
        for (const auto& a : all_accounts) {
            if (a.game != kind || a.id.empty()) continue;
            if (a.id == cur_aid) acur = (int)aopts.size();
            std::wstring al = gui::widen(a.label.empty() ? a.id : a.label);
            al += L"（" + kind_game_cn(a.game) + L"）";
            if (!a.enabled) al += L"·停用";
            aopts.push_back(std::move(al));
            akeys.push_back(account_prefix + a.id);
        }
        int apick = gui_.combo(("exm-acc-" + id).c_str(),
                               { cols[2], ry + 3, cols[3] - 8, ry + 29 },
                               aopts, acur, L"绑定失效", false, false, &akeys);
        if (apick >= 0 && apick != acur) {
            std::string aid = apick == 0 ? "" : akeys[(size_t)apick].substr(sizeof(account_prefix) - 1);
            if (!post_action([this, id, aid] {
                mj::Value patch = mj::Value::object();
                patch.set("account_id", aid);
                std::string err;
                if (!hub_->update_executor(id, patch, mj::Value::object(), err)) {
                    set_account_binding_notice("绑定失败：" + err);
                } else {
                    account_binding_changed_ = true;
                    set_account_binding_notice(aid.empty() ? "已解除账号绑定" : "已绑定账号，将自动调整参数");
                }
                refresh_snapshot();
            }, "更新账号绑定")) {
                set_account_binding_notice("更新账号绑定失败：操作队列已满，请稍后重试");
            }
        }

        gui_.text_clipped({ cols[3], ry + 4, cols[4] - 8, ry + 24 },
                          gui::widen(target), gui_.theme.dim, gui_.font_small);
        gui_.text(cols[4], ry + 6, st_txt, st_col, gui_.font_small);

        RECT b1{ cols[5], ry + 2, cols[5] + 48, ry + 26 };
        RECT b2{ cols[5] + 54, ry + 2, cols[5] + 102, ry + 26 };
        bool del_cfm = (exec_del_confirm_ == id);
        RECT b3{ cols[5] + 108, ry + 2, cols[5] + (del_cfm ? 180 : 156), ry + 26 };

        if (gui_.button(("exm-open-" + id).c_str(), b1, L"打开", 0)) {
            selected_exec_ = id;
            page_ = "executor";
        }
        if (gui_.button(("exm-edit-" + id).c_str(), b2, L"编辑", 0)) {
            open_edit_executor(id);
        }
        if (gui_.button(("exm-del-" + id).c_str(), b3, del_cfm ? L"确认删除?" : L"删除", 2)) {
            if (!del_cfm) {
                exec_del_confirm_ = id;
            } else {
                exec_del_confirm_.clear();
                action_delete_executor(id);
            }
        }
        ry += row_h;
        // 用主题边框色，暗色主题下不再是一条近白的硬编码分隔线；矩形上<下才有高度
        gui_.fill({ panel.left + 12, ry - 4, panel.right - 12, ry - 3 }, gui_.theme.border);
    }
    gui_.end_scroll();
    gui_.flush_combo_popup();
}

void AutoHubWindow::refresh_system_theme() {
    std::string tm = hub_->settings().get().theme;
    bool dark = false;
    if (tm == "dark") dark = true;
    else if (tm == "system") {
        HKEY hk = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER,
                L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                0, KEY_READ, &hk) == ERROR_SUCCESS) {
            DWORD v = 1, sz = sizeof(v);
            if (RegQueryValueExW(hk, L"AppsUseLightTheme", nullptr, nullptr,
                    (LPBYTE)&v, &sz) == ERROR_SUCCESS)
                dark = (v == 0);
            RegCloseKey(hk);
        }
    }
    gui_.set_theme_mode(dark);
}

bool AutoHubWindow::is_exec_busy(const std::string& id, const mj::Value& ex) const {
    if (id.empty()) return false;
    std::string erun = ex.get_str("run", "");
    return hub_->is_seq_running(id)
        || !hub_->running_task_of(id).empty()
        || ex.get_bool("busy", false)
        || erun == "running"
        || erun == "stopping";
}

// ================================================================ 核心管理
void AutoHubWindow::inspect_copilot_file(const std::string& path) {
    {
        std::lock_guard<std::mutex> lk(copilot_mtx_);
        if (path.empty()) {
            copilot_preview_path_.clear();
            copilot_inspecting_path_.clear();
            copilot_preview_ = {};
            return;
        }
        if (copilot_inspecting_path_ == path) return;
        copilot_inspecting_path_ = path;
        copilot_preview_path_ = path;
    }
    auto parse_one = [](const std::string& p) {
        CopilotFileEntry entry;
        read_copilot_metadata(p, entry);
        return entry;
    };
    if (offscreen_) {
        CopilotFileEntry entry = parse_one(path);
        std::lock_guard<std::mutex> lk(copilot_mtx_);
        copilot_preview_ = std::move(entry);
        copilot_inspecting_path_.clear();
        if (copilot_stage_.empty() && !copilot_preview_.stage.empty()) {
            copilot_stage_ = copilot_preview_.stage;
        }
        return;
    }
    post_action([this, path, parse_one] {
        CopilotFileEntry entry = parse_one(path);
        {
            std::lock_guard<std::mutex> lk(copilot_mtx_);
            if (copilot_preview_path_ == path) {
                copilot_preview_ = std::move(entry);
            }
            if (copilot_inspecting_path_ == path) copilot_inspecting_path_.clear();
        }
        if (hwnd_) PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
    }, "");
}

void AutoHubWindow::refresh_copilot_list(const std::string& maa_install_dir, bool force) {
    {
        std::lock_guard<std::mutex> lk(copilot_mtx_);
        if (copilot_scanning_) return;
        if (!force && copilot_scanned_ && copilot_scan_dir_ == maa_install_dir) return;
        copilot_scan_dir_ = maa_install_dir;
        copilot_scanned_ = true;
        copilot_scanning_ = true;
    }

    auto do_scan = [maa_install_dir]() {
        std::vector<CopilotFileEntry> out;
        auto scan_dir = [&](const std::string& root, const std::string& default_cat) {
            if (root.empty() || !util::dir_exists(root)) return;
            std::vector<std::string> queue{ root };
            while (!queue.empty() && out.size() < 240) {
                std::string d = queue.back();
                queue.pop_back();
                WIN32_FIND_DATAW fd;
                HANDLE h = FindFirstFileW(util::utf8_to_wide(d + "\\*").c_str(), &fd);
                if (h == INVALID_HANDLE_VALUE) continue;
                do {
                    std::wstring wn = fd.cFileName;
                    if (wn == L"." || wn == L"..") continue;
                    std::string full = d + "\\" + util::wide_to_utf8(wn);
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                        queue.push_back(full);
                        continue;
                    }
                    if (full.size() <= 5 || _stricmp(full.c_str() + full.size() - 5, ".json") != 0)
                        continue;
                    std::string fname = util::wide_to_utf8(wn);
                    CopilotFileEntry entry;
                    read_copilot_metadata(full, entry);
                    if (!entry.metadata_valid) {
                        entry.cat = default_cat;
                        entry.path = full;
                        entry.title = fname.substr(0, fname.size() - 5);
                    } else if (default_cat == "local" && entry.cat == "main") {
                        entry.cat = "local";
                    }
                    out.push_back(std::move(entry));
                } while (FindNextFileW(h, &fd) && out.size() < 240);
                FindClose(h);
            }
        };

        if (!maa_install_dir.empty()) scan_dir(maa_install_dir + "\\resource\\copilot", "main");
        scan_dir(util::data_sub("state") + "\\copilot", "local");

        std::sort(out.begin(), out.end(),
                  [](const CopilotFileEntry& a, const CopilotFileEntry& b) {
                      auto rank = [](const std::string& c) {
                          return c == "local" ? 0 : c == "main" ? 1 : c == "sss" ? 2 : 3;
                      };
                      if (rank(a.cat) != rank(b.cat)) return rank(a.cat) < rank(b.cat);
                      return a.title < b.title;
                  });
        return out;
    };

    if (offscreen_) {
        auto out = do_scan();
        std::lock_guard<std::mutex> lk(copilot_mtx_);
        copilot_files_ = std::move(out);
        copilot_scanning_ = false;
        return;
    }

    post_action([this, do_scan] {
        auto out = do_scan();
        {
            std::lock_guard<std::mutex> lk(copilot_mtx_);
            copilot_files_ = std::move(out);
            copilot_scanning_ = false;
        }
        if (hwnd_) PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
    }, "");
}

bool AutoHubWindow::resolve_copilot_params(const std::string& id, mj::Value& params,
                                          std::string& error) const {
    error.clear();
    ExecutorEntry executor;
    CoreInfo core;
    if (hub_->get_executor(id, executor)) hub_->cores().get(executor.core_id, core);
    if (core.id.empty()) core = hub_->cores().default_core("maa");
    std::string current = core.version;
    if (current.empty()) {
        mj::Value status = hub_->executor_status(id, 0);
        current = status.get_str("version", "");
    }
    // 多作业模式（对齐 MAA GUI Copilot）：Copilot 用 copilot_list，悖论模拟用 list。
    auto check_file_version = [&](const CopilotFileEntry& metadata, const std::string& p) -> bool {
        if (metadata.minimum_required.empty()) return true;
        if (current.empty()) {
            error = "无法确认当前 MAA 核心版本，已拒绝运行该作业";
            return false;
        }
        if (!version_at_least(current, metadata.minimum_required)) {
            error = "当前 MAA 核心 " + current + " 低于作业要求 "
                  + metadata.minimum_required + "（" + p + "），已拒绝运行";
            return false;
        }
        return true;
    };
    for (const char* list_key : { "copilot_list", "list" }) {
        auto* arr = params.find(list_key);
        if (!arr || !arr->is_array()) continue;
        std::vector<std::string> names;
        for (auto& it : arr->items()) {
            if (!it.is_object()) continue;
            names.push_back(it.get_str("filename", ""));
        }
        if (names.empty()) {
            error = "多作业列表中没有任何作业";
            return false;
        }
        for (const auto& p : names) {
            CopilotFileEntry metadata;
            if (p.empty() || !read_copilot_metadata(p, metadata)) {
                error = "无法读取有效的 Copilot JSON：" + p;
                return false;
            }
            if (!check_file_version(metadata, p)) return false;
        }
        params.members().erase("copilot_file");
        if (std::string(list_key) == "list") params["copilot_type"] = mj::Value((int64_t)2);
        else if (!params.has("copilot_type")) params["copilot_type"] = mj::Value((int64_t)0);
        return true;
    }
    std::string path = params.get_str("filename", "");
    if (path.empty()) path = params.get_str("copilot_file", "");
    CopilotFileEntry metadata;
    if (path.empty() || !read_copilot_metadata(path, metadata)) {
        error = "无法读取有效的 Copilot JSON：" + path;
        return false;
    }
    if (!check_file_version(metadata, path)) return false;
    params.set("filename", path);
    // 分类只认 JSON 顶层 type；上面已解析，这里按 metadata.cat 回填。
    params["copilot_type"] = mj::Value((int64_t)(
        metadata.cat == "sss" ? 1 : metadata.cat == "paradox" ? 2 : 0));
    params.members().erase("copilot_file");
    return true;
}

// ---- 官方 Copilot 辅助：链接识别 / 代码识别 / 一图流数据 / 剪贴板图像 ----
static std::string detect_bilibili_video_url(const std::string& details) {
    if (details.empty()) return "";
    const std::string low_src = details;
    std::string lower = low_src;
    for (char& ch : lower) if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
    size_t best_pos = std::string::npos;
    size_t best_len = 0;
    for (size_t i = 0; i + 2 < lower.size(); ++i) {
        size_t len = 0;
        if (lower[i] == 'a' && lower[i + 1] == 'v') {
            size_t j = i + 2;
            while (j < lower.size() && isdigit((unsigned char)lower[j])) ++j;
            if (j > i + 2) len = j - i;
        } else if (lower[i] == 'b' && lower[i + 1] == 'v') {
            size_t j = i + 2;
            size_t end = (std::min)(lower.size(), i + 2 + 10);
            while (j < end && ((lower[j] >= 'a' && lower[j] <= 'z') || isdigit((unsigned char)lower[j]))) ++j;
            if (j == i + 12) len = 10 + 2;
        }
        if (len == 0) continue;
        size_t j = i + len;
        // 可选 "/?p=digits"（官方正则 `(?:\/?\?p=\d+)?`：斜杠可有可无）
        size_t k = j;
        if (k < lower.size() && lower[k] == '/') ++k;
        if (k + 2 < lower.size() && lower[k] == '?' && lower[k + 1] == 'p' && lower[k + 2] == '=') {
            size_t d = k + 3;
            while (d < lower.size() && isdigit((unsigned char)lower[d])) ++d;
            if (d > k + 3) len = d - i;
        }
        if (best_pos == std::string::npos || i < best_pos) { best_pos = i; best_len = len; }
    }
    if (best_pos == std::string::npos) return "";
    return "https://www.bilibili.com/video/" + details.substr(best_pos, best_len);
}

static std::string copilot_map_url_for(const std::string& stage) {
    if (stage.empty()) return "https://map.ark-nights.com/areas?coord_override=maa";
    return "https://map.ark-nights.com/map/" + stage + "?coord_override=maa";
}

enum class CopilotCodeKind { None, Copilot, Set };
static CopilotCodeKind parse_copilot_code(const std::string& s, int& out_id) {
    out_id = 0;
    if (s.empty()) return CopilotCodeKind::None;
    auto to_int = [](const std::string& t, int& out) -> bool {
        if (t.empty()) return false;
        size_t i = 0;
        if (t[0] == '-' || t[0] == '+') i = 1;
        if (i >= t.size()) return false;
        for (size_t k = i; k < t.size(); ++k)
            if (!isdigit((unsigned char)t[k])) return false;
        try { out = std::stoi(t); } catch (...) { return false; }
        return true;
    };
    std::string lower = s;
    for (char& ch : lower) if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
    auto tail_ok = [&](size_t off) -> bool {
        int id = 0;
        if (!to_int(s.substr(off), id) || id <= 0) return false;
        out_id = id;
        return true;
    };
    if (lower.rfind("prts://s", 0) == 0) return tail_ok(8) ? CopilotCodeKind::Set : CopilotCodeKind::None;
    if (lower.rfind("prts://", 0) == 0) return tail_ok(7) ? CopilotCodeKind::Copilot : CopilotCodeKind::None;
    if (lower.rfind("maa://", 0) == 0) return tail_ok(6) ? CopilotCodeKind::Copilot : CopilotCodeKind::None;
    if ((s[0] == 's' || s[0] == 'S') && s.size() > 1 && to_int(s.substr(1), out_id) && out_id > 0)
        return CopilotCodeKind::Set;
    if (to_int(s, out_id) && out_id > 0) return CopilotCodeKind::Copilot;
    out_id = 0;
    return CopilotCodeKind::None;
}

static std::string operbox_data_file_path() {
    return util::data_sub("data") + "\\OperBoxData.json";
}

static std::string format_iso_local(const std::string& iso) {
    // 解析 "YYYY-MM-DDTHH:MM:SS..." 为 MM/dd HH:mm:ss
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
    if (sscanf(iso.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &se) < 6) return "";
    char buf[32];
    snprintf(buf, sizeof(buf), "%02d/%02d %02d:%02d:%02d", mo, d, h, mi, se);
    return buf;
}

// 读取 data/OperBoxData.json：可用条件 source=yituliu 且 own_opers 非空且存在 skills 非空项（官方 CheckData）
static void read_operbox_assist_state(const std::string& path, bool& usable, std::string& sync_text) {
    usable = false;
    sync_text.clear();
    std::string raw;
    if (!util::read_file(path, raw)) return;
    mj::Value j;
    if (!mj::try_parse(raw, j) || !j.is_object()) return;
    sync_text = format_iso_local(j.get_str("syncTime", ""));
    if (j.get_str("source", "") != "yituliu") return;
    auto* ops = j.find("own_opers");
    if (!ops || !ops->is_array() || ops->items().empty()) return;
    bool has_skills = false;
    for (auto& o : ops->items()) {
        if (!o.is_object()) continue;
        auto* sk = o.find("skills");
        if (sk && sk->is_array() && !sk->items().empty()) { has_skills = true; break; }
    }
    usable = has_skills;
}

// 剪贴板 → 像素画：官方优先级 图片/DIB → 文件列表 → 文本
// kind: 1=图像 2=文件 3=文本
static bool read_clipboard_for_pixel_paint(HWND owner, pixel_paint::Image& img,
                                           std::string& file_path, std::wstring& text, int& kind) {
    kind = 0;
    if (!OpenClipboard(owner)) return false;
    bool got = false;
    auto try_dib = [&](UINT fmt) -> bool {
        HANDLE h = GetClipboardData(fmt);
        if (!h) return false;
        SIZE_T sz = GlobalSize(h);
        if (sz < 40) return false;
        void* p = GlobalLock(h);
        if (!p) return false;
        bool ok = pixel_paint::decode_dib_as_bmp((const uint8_t*)p, (size_t)sz, img);
        GlobalUnlock(h);
        return ok;
    };
    if (try_dib(CF_DIBV5) || try_dib(CF_DIB)) { got = true; kind = 1; }
    if (!got) {
        HANDLE hb = GetClipboardData(CF_BITMAP);
        if (hb) {
            BITMAP bm{};
            if (GetObjectW(hb, sizeof(bm), &bm) && bm.bmWidth > 0 && bm.bmHeight > 0) {
                int w = bm.bmWidth, h = bm.bmHeight;
                BITMAPINFO bi{};
                bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bi.bmiHeader.biWidth = w;
                bi.bmiHeader.biHeight = -h;
                bi.bmiHeader.biPlanes = 1;
                bi.bmiHeader.biBitCount = 32;
                bi.bmiHeader.biCompression = BI_RGB;
                std::vector<uint8_t> pixels((size_t)w * (size_t)h * 4);
                HDC dc = GetDC(nullptr);
                int lines = dc ? GetDIBits(dc, (HBITMAP)hb, 0, (UINT)h, pixels.data(), &bi, DIB_RGB_COLORS) : 0;
                if (dc) ReleaseDC(nullptr, dc);
                if (lines > 0) {
                    img.w = w; img.h = h; img.bgra = std::move(pixels);
                    for (size_t i = 3; i < img.bgra.size(); i += 4) img.bgra[i] = 255;
                    got = true; kind = 1;
                }
            }
        }
    }
    if (!got) {
        UINT png_fmt = RegisterClipboardFormatW(L"PNG");
        HANDLE h = png_fmt ? GetClipboardData(png_fmt) : nullptr;
        if (h) {
            SIZE_T sz = GlobalSize(h);
            void* p = GlobalLock(h);
            if (p && sz > 8 && pixel_paint::decode_image_bytes((const uint8_t*)p, (size_t)sz, img)) {
                got = true; kind = 1;
            }
            if (p) GlobalUnlock(h);
        }
    }
    if (!got) {
        HANDLE h = GetClipboardData(CF_HDROP);
        if (h) {
            wchar_t buf[1024];
            if (DragQueryFileW((HDROP)h, 0, buf, 1024) > 0) {
                file_path = util::wide_to_utf8(buf);
                std::string low = file_path;
                for (char& ch : low) if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
                static const char* exts[] = { ".png", ".jpg", ".jpeg", ".bmp", ".webp", ".gif" };
                for (const char* e : exts) {
                    size_t l = std::strlen(e);
                    if (low.size() >= l && low.compare(low.size() - l, l, e) == 0) {
                        got = true; kind = 2;
                        break;
                    }
                }
            }
        }
    }
    if (!got) {
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        if (h) {
            const wchar_t* w = (const wchar_t*)GlobalLock(h);
            if (w && *w) { text = w; got = true; kind = 3; }
            if (w) GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return got;
}

static std::vector<std::string> browse_files_multi_json(HWND owner, const wchar_t* title) {
    std::vector<std::string> out;
    std::vector<wchar_t> buf(65536, 0);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"JSON\0*.json\0";
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = (DWORD)buf.size();
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return out;
    std::wstring dir = buf.data();
    const wchar_t* p = buf.data() + dir.size() + 1;
    if (*p == L'\0') {   // 单选：只返回完整路径
        out.push_back(util::wide_to_utf8(dir));
        return out;
    }
    std::wstring folder = dir;
    if (!folder.empty() && folder.back() != L'\\' && folder.back() != L'/') folder += L"\\";
    while (*p) {
        std::wstring name = p;
        out.push_back(util::wide_to_utf8(folder + name));
        p += name.size() + 1;
    }
    return out;
}

void AutoHubWindow::push_ui_log(const std::string& exec_id, const std::string& text, const char* category) {
    if (exec_id.empty() || text.empty()) return;
    static std::atomic<uint64_t> ui_seq{ 1 };
    mj::Value e = mj::Value::object();
    e.set("id", "ui:" + std::to_string(ui_seq.fetch_add(1)));
    e.set("ts", (double)time(nullptr));
    e.set("exec_id", exec_id);
    e.set("app", std::string("maa"));
    e.set("source", std::string("hub"));
    e.set("category", std::string(category ? category : "info"));
    e.set("what", text);
    e.set("task", std::string(""));
    std::lock_guard<std::mutex> lk(log_mtx_);
    auto& v = log_history_[exec_id];
    v.push_back(std::move(e));
    if (v.size() > 2000) v.erase(v.begin(), v.begin() + 500);
}

void AutoHubWindow::open_external_url(const std::string& url) {
    if (url.empty() || offscreen_) return;
    ShellExecuteW(hwnd_, L"open", util::utf8_to_wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void AutoHubWindow::action_fetch_copilot_code(const std::string& code_or_url) {
    std::string s = code_or_url;
    while (!s.empty() && (s.front() == ' ' || s.front() == '\r' || s.front() == '\n' || s.front() == '\t')) s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\r' || s.back() == '\n' || s.back() == '\t')) s.pop_back();
    if (s.empty()) {
        set_notice("\u8bf7\u8f93\u5165\u4f5c\u4e1a\u795e\u79d8\u4ee3\u7801\u6216 JSON \u5185\u5bb9");
        return;
    }

    std::string dir = util::data_sub("state") + "\\copilot";
    util::ensure_dir(dir);

    auto store_copilot_content = [&](const std::string& content_json, const std::string& save_id,
                                     int web_id) -> bool {
        mj::Value parsed;
        if (!mj::try_parse(content_json, parsed) || !parsed.is_object()) return false;
        std::string out_path = dir + "\\prts_" + save_id + ".json";
        if (!util::write_file(out_path, mj::Value::dump_pretty(parsed))) return false;
        {
            std::lock_guard<std::mutex> lk(msg_mtx_);
            fetched_copilot_path_ = out_path;
            fetched_copilot_web_id_ = web_id;
        }
        return true;
    };

    if (s.front() == '{') {
        if (!store_copilot_content(s, util::random_hex(4), 0)) {
            set_notice("\u4fdd\u5b58\u4f5c\u4e1a\u6587\u4ef6\u5931\u8d25");
            return;
        }
        if (hwnd_) PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
        set_notice("\u5df2\u4fdd\u5b58\u624b\u52a8\u7c98\u8d34\u7684\u4f5c\u4e1a JSON");
        return;
    }

    int code_id = 0;
    CopilotCodeKind kind = parse_copilot_code(s, code_id);
    if (kind == CopilotCodeKind::None) {
        set_notice("\u65e0\u6cd5\u8bc6\u522b\u7684\u795e\u79d8\u4ee3\u7801\uff1a" + s);
        return;
    }
    AppSettings st = hub_->app_settings();

    // 取单个作业内容：兼容 data.content 为字符串或对象
    auto fetch_one = [&](int id, std::string& content_json, std::string& err) -> bool {
        err.clear();
        std::string resp = CoreManager::fetch_url(
            "https://prts.maa.plus/copilot/get/" + std::to_string(id), 15000, &st);
        if (resp.empty()) {
            resp = CoreManager::fetch_url(
                "https://prts.plus/api/copilot/get/" + std::to_string(id), 15000, &st);
        }
        if (resp.empty()) { err = "\u7f51\u7edc\u6216\u670d\u52a1\u4e0d\u53ef\u8fbe"; return false; }
        mj::Value wrapped;
        if (!mj::try_parse(resp, wrapped) || !wrapped.is_object()) { err = "\u8fd4\u56de\u975e\u6cd5 JSON"; return false; }
        auto* d = wrapped.find("data");
        if (d && d->is_object()) {
            auto* c = d->find("content");
            if (c && c->is_string()) content_json = c->as_string();
            else if (c && c->is_object()) content_json = mj::Value::dump_pretty(*c);
            else content_json = mj::Value::dump_pretty(*d);
        } else {
            content_json = resp;
        }
        return true;
    };

    if (kind == CopilotCodeKind::Set) {
        std::string resp = CoreManager::fetch_url(
            "https://prts.maa.plus/set/get?id=" + std::to_string(code_id), 15000, &st);
        if (resp.empty()) {
            set_notice("\u83b7\u53d6\u4f5c\u4e1a\u96c6 " + std::to_string(code_id) + " \u5931\u8d25\uff08\u7f51\u7edc\u6216\u670d\u52a1\u4e0d\u53ef\u8fbe\uff09");
            return;
        }
        mj::Value wrapped;
        if (!mj::try_parse(resp, wrapped) || !wrapped.is_object()) {
            set_notice("\u4f5c\u4e1a\u96c6\u8fd4\u56de\u975e\u6cd5 JSON");
            return;
        }
        std::vector<int> ids;
        if (auto* d = wrapped.find("data"); d && d->is_object()) {
            if (auto* arr = d->find("copilot_ids"); arr && arr->is_array()) {
                for (auto& v : arr->items()) {
                    if (v.is_number()) ids.push_back((int)v.as_int(0));
                    else if (v.is_string()) { try { ids.push_back(std::stoi(v.as_string())); } catch (...) {} }
                }
            }
        }
        if (ids.empty()) {
            set_notice("\u4f5c\u4e1a\u96c6\u4e0d\u5b58\u5728\u6216\u4e3a\u7a7a");
            return;
        }
        std::vector<std::string> paths;
        int ok_count = 0;
        for (int id : ids) {
            std::string content, err;
            if (!fetch_one(id, content, err)) continue;
            if (!store_copilot_content(content, std::to_string(id), id)) continue;
            std::string p;
            {
                std::lock_guard<std::mutex> lk(msg_mtx_);
                p = fetched_copilot_path_;
            }
            if (!p.empty()) { paths.push_back(p); ++ok_count; }
        }
        if (paths.empty()) {
            set_notice("\u4f5c\u4e1a\u96c6\u4e2d\u7684\u4f5c\u4e1a\u5168\u90e8\u83b7\u53d6\u5931\u8d25");
            return;
        }
        {
            std::lock_guard<std::mutex> lk(msg_mtx_);
            fetched_copilot_path_.clear();
            fetched_copilot_web_id_ = 0;
            fetched_copilot_set_paths_ = paths;
        }
        if (hwnd_) PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
        set_notice("\u5df2\u83b7\u53d6\u4f5c\u4e1a\u96c6\uff08" + std::to_string(ok_count) + " \u4e2a\u4f5c\u4e1a\uff09");
        return;
    }

    std::string content_json, err;
    if (!fetch_one(code_id, content_json, err)) {
        set_notice("\u83b7\u53d6\u795e\u79d8\u4ee3\u7801 " + std::to_string(code_id) + " \u5931\u8d25\uff08" + err + "\uff09");
        return;
    }
    if (!store_copilot_content(content_json, std::to_string(code_id), code_id)) {
        set_notice("\u4fdd\u5b58\u4f5c\u4e1a\u6587\u4ef6\u5931\u8d25");
        return;
    }
    if (hwnd_) PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
    mj::Value parsed;
    std::string stg;
    if (mj::try_parse(content_json, parsed)) stg = parsed.get_str("stage_name", "");
    set_notice("\u5df2\u83b7\u53d6\u5e76\u4fdd\u5b58\u4f5c\u4e1a" + (stg.empty() ? "" : (" (" + stg + ")")));
}

void AutoHubWindow::copilot_rate_web(int web_id, int rating) {
    if (web_id <= 0) return;
    copilot_rated_ = true;
    std::string body = "{\"id\":" + std::to_string(web_id)
                     + ",\"rating\":\"" + (rating > 0 ? "Like" : "Dislike") + "\"}";
    post_action([this, body] {
        std::string resp;
        AppSettings st = hub_->app_settings();
        bool ok = CoreManager::post_json("https://prts.maa.plus/copilot/rating", body, resp, 15000, &st);
        set_notice(ok ? "\u611f\u8c22\u8bc4\u4ef7\uff01\n\u7f51\u9875\u5df2\u7ecf\u5f00\u653e\u8bc4\u8bba\u533a\uff0c\u6b22\u8fce\u524d\u5f80\u7559\u4e0b\u4f60\u7684\u8bc4\u8bba\uff01"
                      : "\u51fa\u73b0\u9519\u8bef\uff0c\u8bc4\u4ef7\u5931\u8d25 : <");
    }, "\u8bc4\u4ef7\u4f5c\u4e1a");
}

void AutoHubWindow::copilot_sync_operbox(const std::string& exec_id) {
    AppSettings st = hub_->app_settings();
    std::string token = st.yituliu_token;
    while (!token.empty() && (token.front() == ' ' || token.front() == '\t')) token.erase(token.begin());
    while (!token.empty() && (token.back() == ' ' || token.back() == '\t' || token.back() == '\r' || token.back() == '\n')) token.pop_back();
    if (token.empty()) {
        operbox_sync_note_ = "\u8bf7\u5148\u586b\u5199\u4e00\u56fe\u6d41 OpenAPI Token";
        set_notice(operbox_sync_note_);
        return;
    }
    operbox_syncing_ = true;
    operbox_sync_note_.clear();
    std::string core_path;
    ExecutorEntry ee;
    CoreInfo core;
    if (hub_->get_executor(exec_id, ee) && hub_->cores().get(ee.core_id, core)) core_path = core.path;
    post_action([this, token, core_path] {
        AppSettings st = hub_->app_settings();
        std::string resp = CoreManager::fetch_url("https://backend.yituliu.cn/open-api/operator/info",
                                                  15000, &st, { { "Authorization", token } });
        if (resp.empty()) {
            operbox_syncing_ = false;
            operbox_sync_note_ = "\u4ece\u4e00\u56fe\u6d41\u83b7\u53d6\u5931\u8d25\uff1a\u7f51\u7edc\u4e0d\u53ef\u8fbe";
            set_notice(operbox_sync_note_);
            return;
        }
        mj::Value root;
        if (!mj::try_parse(resp, root) || !root.is_object()) {
            operbox_syncing_ = false;
            operbox_sync_note_ = "\u4ece\u4e00\u56fe\u6d41\u83b7\u53d6\u5931\u8d25\uff1a\u8fd4\u56de\u975e\u6cd5 JSON";
            set_notice(operbox_sync_note_);
            return;
        }
        int code = (int)root.get_int("code", 0);
        if (code != 200) {
            operbox_syncing_ = false;
            if (code == 20027) operbox_sync_note_ = "\u4e00\u56fe\u6d41 Token \u65e0\u6548";
            else if (code == 20010) operbox_sync_note_ = "\u4e00\u56fe\u6d41 Token \u6743\u9650\u4e0d\u8db3";
            else operbox_sync_note_ = "\u4ece\u4e00\u56fe\u6d41\u83b7\u53d6\u5931\u8d25\uff1a" + root.get_str("msg", std::to_string(code));
            set_notice(operbox_sync_note_);
            return;
        }
        auto* data = root.find("data");
        if (!data || !data->is_array()) {
            operbox_syncing_ = false;
            operbox_sync_note_ = "\u4ece\u4e00\u56fe\u6d41\u83b7\u53d6\u5931\u8d25\uff1a\u6570\u636e\u4e3a\u7a7a";
            set_notice(operbox_sync_note_);
            return;
        }
        // 读取核心 resource/battle_data.json 的干员中文名与稀有度
        std::map<std::string, std::pair<std::string, int>> chars;
        std::string bd_raw;
        if (!core_path.empty() && util::read_file(core_path + "\\resource\\battle_data.json", bd_raw)) {
            mj::Value bd;
            if (mj::try_parse(bd_raw, bd) && bd.is_object()) {
                if (auto* cs = bd.find("chars"); cs && cs->is_object()) {
                    for (auto& kv : cs->members()) {
                        if (!kv.second.is_object()) continue;
                        chars[kv.first] = { kv.second.get_str("name", kv.first), (int)kv.second.get_int("rarity", 0) };
                    }
                }
            }
        }
        mj::Value own = mj::Value::array();
        for (auto& it : data->items()) {
            if (!it.is_object()) continue;
            std::string id = it.get_str("id", "");
            if (id.empty()) continue;
            auto cit = chars.find(id);
            if (!chars.empty() && cit == chars.end()) continue;
            std::string name = cit != chars.end() ? cit->second.first : id;
            int rarity = cit != chars.end() ? cit->second.second : 0;
            mj::Value o = mj::Value::object();
            o.set("id", id);
            o.set("name", name);
            o.set("own", true);
            o.set("elite", (int64_t)it.get_int("evolvePhase", 0));
            o.set("level", (int64_t)it.get_int("level", 0));
            o.set("potential", (int64_t)it.get_int("potentialRank", 0));
            o.set("mainSkillLevel", (int64_t)it.get_int("mainSkillLevel", 0));
            o.set("rarity", (int64_t)rarity);
            if (auto* sk = it.find("skills"); sk && sk->is_array()) o.set("skills", *sk);
            if (auto* eq = it.find("equips"); eq && eq->is_array()) o.set("equips", *eq);
            own.push(std::move(o));
        }
        if (own.items().empty()) {
            operbox_syncing_ = false;
            operbox_sync_note_ = "Token \u5bf9\u5e94\u7684\u4e00\u56fe\u6d41\u8d26\u53f7\u6682\u65e0\u5e72\u5458\u70bc\u5ea6\u6570\u636e\uff0c\u5df2\u4fdd\u7559\u672c\u5730\u8bc6\u522b\u7ed3\u679c";
            set_notice(operbox_sync_note_);
            return;
        }
        // 本地 ISO 时间（带本地时区偏移）
        SYSTEMTIME lt;
        GetLocalTime(&lt);
        TIME_ZONE_INFORMATION tzi{};
        DWORD tzid = GetTimeZoneInformation(&tzi);
        int off_min = -(int)tzi.Bias;
        if (tzid == TIME_ZONE_ID_DAYLIGHT) off_min -= (int)tzi.DaylightBias;
        char sign = off_min >= 0 ? '+' : '-';
        int aoff = off_min >= 0 ? off_min : -off_min;
        char iso[64];
        snprintf(iso, sizeof(iso), "%04d-%02d-%02dT%02d:%02d:%02d%c%02d:%02d",
                 lt.wYear, lt.wMonth, lt.wDay, lt.wHour, lt.wMinute, lt.wSecond,
                 sign, aoff / 60, aoff % 60);
        mj::Value doc = mj::Value::object();
        doc.set("done", true);
        doc.set("own_opers", std::move(own));
        doc.set("source", "yituliu");
        doc.set("syncTime", std::string(iso));
        util::ensure_dir(util::data_sub("data"));
        if (!util::write_file(operbox_data_file_path(), mj::Value::dump_pretty(doc))) {
            operbox_syncing_ = false;
            operbox_sync_note_ = "\u4fdd\u5b58 OperBoxData.json \u5931\u8d25";
            set_notice(operbox_sync_note_);
            return;
        }
        operbox_syncing_ = false;
        operbox_state_checked_ = 0.0;
        operbox_state_inited_ = false;
        operbox_sync_note_ = "\u5df2\u540c\u6b65 " + std::to_string((int)doc["own_opers"].items().size())
                           + " \u540d\u5e72\u5458\u7684\u4e00\u56fe\u6d41\u70bc\u5ea6\u6570\u636e";
        set_notice(operbox_sync_note_);
    }, "\u540c\u6b65\u4e00\u56fe\u6d41\u5e72\u5458\u6570\u636e");
}

// ================================================================ 自动战斗 (Copilot)
void AutoHubWindow::page_copilot(RECT content) {
    if (!copilot_prefs_loaded_) {
        copilot_prefs_loaded_ = true;
        AppSettings st = hub_->app_settings();
        yituliu_token_ = st.yituliu_token;
        yituliu_enabled_ = st.yituliu_enabled;
        copilot_enable_operbox_ = st.copilot_operbox_assist;
        copilot_use_formation_ = st.copilot_use_formation;
        copilot_formation_index_ = st.copilot_formation_index;
        if (copilot_formation_index_ < 1 || copilot_formation_index_ > 4) copilot_formation_index_ = 1;
        if (copilot_support_ == 2) copilot_support_ = 1;
        if (copilot_support_ != 3) copilot_support_ = 1;
    }
    if (!cp_list_loaded_) {
        cp_list_loaded_ = true;
        std::string raw;
        mj::Value saved;
        if (util::read_file(util::data_sub("state") + "\\copilot-list.json", raw)
            && mj::try_parse(raw, saved) && saved.is_array()) {
            for (auto& it : saved.items()) {
                if (!it.is_object()) continue;
                std::string fp = it.get_str("file_path", "");
                if (fp.empty()) continue;
                cp_list_paths_.push_back(fp);
                cp_list_names_.push_back(it.get_str("name", ""));
                cp_list_checked_.push_back(it.get_bool("is_checked", true));
                cp_list_raid_.push_back(it.get_bool("is_raid", false));
                cp_list_nav_override_.push_back(it.get_bool("nav_override", false));
            }
        }
    }
    auto save_cp_prefs = [this] {
        hub_->settings().update([this](AppSettings& s) {
            s.yituliu_token = yituliu_token_;
            s.yituliu_enabled = yituliu_enabled_;
            s.copilot_operbox_assist = copilot_enable_operbox_;
            s.copilot_use_formation = copilot_use_formation_;
            s.copilot_formation_index = copilot_formation_index_;
        });
    };

    auto save_cp_list = [this] {
        mj::Value arr = mj::Value::array();
        for (size_t i = 0; i < cp_list_paths_.size(); ++i) {
            mj::Value it = mj::Value::object();
            it.set("name", i < cp_list_names_.size() ? cp_list_names_[i] : std::string(""));
            it.set("file_path", cp_list_paths_[i]);
            it.set("is_raid", i < cp_list_raid_.size() && cp_list_raid_[i]);
            it.set("is_checked", i < cp_list_checked_.size() ? cp_list_checked_[i] : true);
            it.set("nav_override", i < cp_list_nav_override_.size() && cp_list_nav_override_[i]);
            arr.push(std::move(it));
        }
        util::write_file(util::data_sub("state") + "\\copilot-list.json", mj::Value::dump_pretty(arr));
    };

    // 神秘代码/作业集拉取回传
    {
        std::string fetched;
        int fwid = 0;
        std::vector<std::string> fset;
        {
            std::lock_guard<std::mutex> lk(msg_mtx_);
            if (!fetched_copilot_path_.empty()) {
                fetched = fetched_copilot_path_;
                fwid = fetched_copilot_web_id_;
                fetched_copilot_path_.clear();
                fetched_copilot_web_id_ = 0;
            } else if (!fetched_copilot_set_paths_.empty()) {
                fset = fetched_copilot_set_paths_;
                fetched_copilot_set_paths_.clear();
            }
        }
        if (!fset.empty()) {
            for (const auto& p : fset) {
                if (std::find(cp_list_paths_.begin(), cp_list_paths_.end(), p) != cp_list_paths_.end()) continue;
                CopilotFileEntry meta;
                read_copilot_metadata(p, meta);
                cp_list_paths_.push_back(p);
                cp_list_names_.push_back(!meta.stage.empty() ? meta.stage : meta.title);
                cp_list_checked_.push_back(true);
                cp_list_raid_.push_back(false);
                cp_list_nav_override_.push_back(false);
            }
            if (!fset.empty()) {
                copilot_path_ = fset[0];
                copilot_web_id_ = 0;
                copilot_rated_ = false;
                copilot_stage_.clear();
                copilot_type_bound_path_.clear();
                inspect_copilot_file(copilot_path_);
            }
            copilot_use_list_ = true;
            copilot_tab_ = 0;
            save_cp_list();
            set_notice("已获取作业集");
        } else if (!fetched.empty()) {
            copilot_path_ = fetched;
            copilot_stage_.clear();
            copilot_web_id_ = fwid;
            copilot_rated_ = false;
            copilot_fetched_for_ = fetched;
            copilot_type_bound_path_.clear();
            inspect_copilot_file(copilot_path_);
            copilot_scanned_ = false;
        }
    }

    mj::Value ex;
    std::string id;
    if (find_executor(selected_exec_, ex) && ex.get_str("kind", "") == "maa") {
        id = ex.get_str("id", "");
    } else {
        for (const auto& e : hub_->executors()) {
            if (e.kind == "maa") { find_executor(e.id, ex); id = e.id; break; }
        }
    }
    std::string maa_dir;
    if (!id.empty()) {
        ExecutorEntry ee;
        if (hub_->get_executor(id, ee)) maa_dir = ee.config.get_str("install_dir", "");
    }
    refresh_copilot_list(maa_dir, false);

    // 一图流数据可用性（每秒检查一次）
    const double now_sec = util::now_sec();
    if (!operbox_state_inited_ || now_sec - operbox_state_checked_ > 1.0) {
        operbox_state_checked_ = now_sec;
        operbox_state_inited_ = true;
        read_operbox_assist_state(operbox_data_file_path(), operbox_usable_, operbox_sync_text_);
        if ((!yituliu_enabled_ || !operbox_usable_) && copilot_enable_operbox_) {
            copilot_enable_operbox_ = false;
            save_cp_prefs();
        }
    }
    const bool can_operbox = yituliu_enabled_ && operbox_usable_;

    // 路径框里是神秘代码/作业集时自动拉取（离开焦点后）
    if (!copilot_path_.empty() && !util::file_exists(copilot_path_)
        && !gui_.focused_with_prefix("copilot-path")) {
        int cid = 0;
        if (parse_copilot_code(copilot_path_, cid) != CopilotCodeKind::None
            && copilot_fetched_for_ != copilot_path_) {
            copilot_fetched_for_ = copilot_path_;
            std::string code = copilot_path_;
            post_action([this, code] { action_fetch_copilot_code(code); }, "获取作业");
        }
    }

    auto log_msg = [&](const std::string& text, const char* cat = "info") {
        push_ui_log(id, text, cat);
        set_notice(text);
    };

    gui_.text(content.left, content.top, L"自动战斗",
              gui_.theme.text, gui_.font_bold);
    gui_.text(content.left + 86, content.top + 3,
              id.empty() ? L"未找到 MAA 执行器"
                         : (L"当前实例：" + gui::widen(ex.get_str("label", ""))),
              gui_.theme.dim, gui_.font_small);
    {
        std::string notice;
        { std::lock_guard<std::mutex> lk(msg_mtx_); notice = core_msg_; }
        if (!notice.empty()) {
            gui_.text_clipped({ content.left + 260, content.top + 2, content.right, content.top + 22 },
                              gui::widen(notice),
                              notice.find("失败") != std::string::npos ? gui_.theme.err : gui_.theme.ok,
                              gui_.font_small);
        }
    }

    // 顶部四类页签（官方 CopilotTabList）
    int tabs_y = content.top + 28;
    {
        int th = gui_.option_strip("cp-tabs", { content.left, tabs_y, content.right, tabs_y + 28 },
                                   { L"主线/故事集/SideStory", L"保全派驻",
                                     L"悖论模拟", L"其他活动" },
                                   copilot_tab_);
        if (th >= 0 && th != copilot_tab_) {
            copilot_tab_ = th;
            copilot_type_ = th == 1 ? 1 : th == 2 ? 2 : 0;
            if (th == 1 || th == 3) copilot_use_list_ = false;
            copilot_loop_enabled_ = false;
        }
    }

    int top_y = tabs_y + 36;
    int total_w = content.right - content.left;
    int list_w = (std::min)(210, total_w * 31 / 100);
    if (list_w < 176) list_w = 176;

    // ---- 左侧：作业文件列表 ----
    {
        std::vector<CopilotFileEntry> files_snap;
        bool scanning = false;
        {
            std::lock_guard<std::mutex> lk(copilot_mtx_);
            files_snap = copilot_files_;
            scanning = copilot_scanning_;
        }
        RECT card{ content.left, top_y, content.left + list_w, content.bottom };
        gui_.round_rect(card, gui_.theme.card_bg, gui_.theme.border, 4);
        // 与右侧首行标签（opt_r.top+9）及刷新按钮中心对齐，不再比右列低 8~9px
        gui_.text(card.left + 12, card.top + 8,
                  L"作业列表 (" + std::to_wstring(files_snap.size()) + L")",
                  gui_.theme.dim, gui_.font_small);
        RECT ref_b{ card.right - 58, card.top + 6, card.right - 8, card.top + 26 };
        if (gui_.button("copilot-refresh", ref_b, L"刷新", 0, !scanning)) {
            refresh_copilot_list(maa_dir, true);
        }
        RECT list_r{ card.left + 8, card.top + 32, card.right - 8, card.bottom - 8 };
        const int ROW_H = 38;
        int total_h = (int)files_snap.size() * ROW_H + 8;
        gui_.begin_scroll(list_r, total_h, scroll_["copilot-list"]);
        int ry = list_r.top + 4 - (int)scroll_["copilot-list"];
        if (files_snap.empty()) {
            gui_.text_clipped({ list_r.left + 6, ry + 8, list_r.right - 14, ry + 30 },
                              scanning ? L"正在扫描作业目录..."
                                       : L"未发现作业 JSON，可点右侧选择",
                              gui_.theme.faint, gui_.font_small);
        }
        for (size_t i = 0; i < files_snap.size(); ++i) {
            const auto& cf = files_snap[i];
            if (ry + ROW_H < list_r.top) { ry += ROW_H; continue; }
            if (ry > list_r.bottom) break;
            // 右侧留出滚动条槽，滑块不压住行卡右边框
            RECT ir{ list_r.left + 2, ry, list_r.right - 10, ry + ROW_H - 4 };
            bool sel = (copilot_path_ == cf.path);
            bool hov = gui_.hovered(ir);
            COLORREF bg = sel ? gui_.theme.primary_light : (hov ? gui_.theme.hover : gui_.theme.card_bg_soft);
            COLORREF bd = sel ? gui_.theme.primary : gui_.theme.border;
            gui_.round_rect(ir, bg, bd, 3);
            std::wstring tag = cf.cat == "sss" ? L"[保全]"
                             : cf.cat == "paradox" ? L"[悖论]"
                             : cf.cat == "local" ? L"[本地]" : L"[主线]";
            std::wstring title_w = tag + L" " + gui::widen(cf.title);
            gui_.text_clipped({ ir.left + 8, ir.top + 3, ir.right - 8, ir.top + 19 },
                              title_w, sel ? gui_.theme.accent_text : gui_.theme.text, gui_.font_small);
            std::wstring sub = cf.stage.empty() ? gui::widen(cf.path) : gui::widen(cf.stage);
            gui_.text_clipped({ ir.left + 8, ir.top + 18, ir.right - 8, ir.bottom - 2 },
                              sub, gui_.theme.dim, gui_.font_small);
            if (hov && gui_.input().pressed) {
                copilot_path_ = cf.path;
                copilot_type_ = (cf.cat == "sss") ? 1 : (cf.cat == "paradox" ? 2 : 0);
                copilot_tab_ = copilot_type_;
                copilot_type_bound_path_ = cf.path;
                copilot_web_id_ = 0;
                copilot_rated_ = false;
                copilot_fetched_for_.clear();
                inspect_copilot_file(cf.path);
            }
            ry += ROW_H;
        }
        gui_.end_scroll();
    }

    // ---- 右侧：选项列 + 官方共享日志列 ----
    int rx = content.left + list_w + 12;
    int rw = content.right - rx;
    int log_w = (rw >= 520) ? 216 : 0;
    int opt_w = rw - (log_w > 0 ? log_w + 12 : 0);
    RECT opt_r{ rx, top_y, rx + opt_w - 3, content.bottom - 44 };
    RECT log_r{ rx + opt_w + 9, top_y, content.right, content.bottom };
    const int ox = opt_r.left;
    // 内缩 10px 给滚动条：否则滑块会划开 获取代码 按钮与预览卡右缘
    const int ow = opt_r.right - opt_r.left - 10;

    int& rh = content_h_["copilot-right"];
    int view_h = opt_r.bottom - opt_r.top;
    int ch = (rh > view_h) ? rh : view_h;
    float& rsy = scroll_["copilot-right"];
    gui_.begin_scroll(opt_r, ch, rsy);
    // 标签与左列「作业列表」/刷新按钮同一视觉行，再进入原有 20px 行距
    int y0 = opt_r.top + 7 - (int)rsy;
    int y = y0;

    auto draw_link = [&](const char* lid, const std::wstring& text, const std::string& url, int lx, int ly) {
        SIZE sz = gui_.text_size(text, gui_.font_small);
        RECT lr{ lx, ly, lx + sz.cx + 2, ly + 18 };
        bool hov = gui_.hovered(lr);
        gui_.text(lx, ly, text, hov ? gui_.theme.primary : gui_.theme.accent_text, gui_.font_small);
        if (hov && gui_.input().pressed) open_external_url(url);
        (void)lid;
    };

    gui_.text(ox, y + 2, L"作业路径/神秘代码",
              gui_.theme.dim, gui_.font_small);
    y += 20;
    {
        int bw1 = 50, bw2 = 66;
        int iw = ow - bw1 - bw2 - 10;
        if (iw < 100) iw = 100;
        std::string before_path = copilot_path_;
        gui_.text_input("copilot-path", { ox, y, ox + iw, y + 26 },
                        copilot_path_, L"作业路径/神秘代码");
        if (copilot_path_ != before_path) {
            copilot_web_id_ = 0;
            copilot_rated_ = false;
            copilot_fetched_for_.clear();
            copilot_type_bound_path_.clear();
            if (!copilot_path_.empty() && util::file_exists(copilot_path_)) {
                inspect_copilot_file(copilot_path_);
            }
        }
        if (gui_.button("copilot-pick", { ox + iw + 4, y, ox + iw + 4 + bw1, y + 26 }, L"选择", 0)) {
            defer_ui([this] {
                std::string picked = browse_file_dialog(L"选择 Copilot 作业 JSON",
                                                        L"JSON\0*.json\0All Files\0*.*\0");
                if (!picked.empty()) {
                    copilot_path_ = picked;
                    copilot_web_id_ = 0;
                    copilot_rated_ = false;
                    copilot_fetched_for_.clear();
                    copilot_type_bound_path_.clear();
                    inspect_copilot_file(picked);
                }
            });
        }
        if (gui_.button("copilot-fetch", { ox + iw + bw1 + 8, y, ox + ow, y + 26 }, L"获取代码", 1)) {
            std::string code = copilot_path_;
            post_action([this, code] { action_fetch_copilot_code(code); }, "获取作业");
        }
    }
    y += 32;

    // 粘贴（读取剪贴板文本→Filename，自动识别作业/作业集）
    {
        if (gui_.button("copilot-clip-btn", { ox, y, ox + 104, y + 24 }, L"读取剪贴板", 0)) {
            std::string clip = read_clipboard_utf8(hwnd_);
            if (clip.empty() && OpenClipboard(hwnd_)) {
                HANDLE hd = GetClipboardData(CF_HDROP);
                if (hd) {
                    wchar_t buf[1024];
                    if (DragQueryFileW((HDROP)hd, 0, buf, 1024) > 0) clip = util::wide_to_utf8(buf);
                }
                CloseClipboard();
            }
            while (!clip.empty() && (clip.front() == ' ' || clip.front() == '\r' || clip.front() == '\n' || clip.front() == '\t')) clip.erase(clip.begin());
            while (!clip.empty() && (clip.back() == ' ' || clip.back() == '\r' || clip.back() == '\n' || clip.back() == '\t')) clip.pop_back();
            if (clip.empty()) {
                log_msg("剪贴板为空", "error");
            } else if (util::file_exists(clip)) {
                copilot_path_ = clip;
                copilot_web_id_ = 0;
                copilot_rated_ = false;
                copilot_type_bound_path_.clear();
                inspect_copilot_file(clip);
            } else {
                std::string c = clip;
                post_action([this, c] { action_fetch_copilot_code(c); }, "解析剪贴板");
            }
        }
        gui_.text(ox + 112, y + 4, L"识别作业/作业集/JSON", gui_.theme.dim, gui_.font_small);
    }
    y += 30;

    {
        std::string prev_path;
        { std::lock_guard<std::mutex> lk(copilot_mtx_); prev_path = copilot_preview_path_; }
        if (copilot_path_ != prev_path && !copilot_path_.empty()) {
            inspect_copilot_file(copilot_path_);
        }
    }

    // 预览卡 + 视频/分享链接 + 地图坐标
    CopilotFileEntry preview_snap;
    {
        std::lock_guard<std::mutex> lk(copilot_mtx_);
        preview_snap = copilot_preview_;
    }
    {
        if (preview_snap.metadata_valid && copilot_preview_path_ == copilot_path_
            && copilot_type_bound_path_ != copilot_path_) {
            copilot_type_ = preview_snap.cat == "sss" ? 1
                           : preview_snap.cat == "paradox" ? 2 : 0;
            if (copilot_type_ == 1) copilot_tab_ = 1;
            else if (copilot_type_ == 2) copilot_tab_ = 2;
            else if (copilot_tab_ == 1 || copilot_tab_ == 2) copilot_tab_ = 0;
            copilot_type_bound_path_ = copilot_path_;
        }
        RECT pcard{ ox, y, ox + ow, y + 66 };
        gui_.round_rect(pcard, gui_.theme.card_bg_soft, gui_.theme.border, 4);
        if (!preview_snap.title.empty() || !preview_snap.stage.empty()) {
            std::wstring h1 = gui::widen(preview_snap.title)
                + (preview_snap.stage.empty() ? L"" : (L"  [" + gui::widen(preview_snap.stage) + L"]"));
            gui_.text_clipped({ pcard.left + 10, pcard.top + 6, pcard.right - 10, pcard.top + 24 },
                              h1, gui_.theme.primary, gui_.font_small);
            std::wstring h2 = preview_snap.opers_summary.empty()
                ? L"未包含干员需求"
                : gui::widen(preview_snap.opers_summary);
            gui_.text_clipped({ pcard.left + 10, pcard.top + 25, pcard.right - 10, pcard.top + 42 },
                              h2, gui_.theme.text, gui_.font_small);
            gui_.text_clipped({ pcard.left + 10, pcard.top + 43, pcard.right - 10, pcard.bottom - 4 },
                              preview_snap.details.empty() ? gui::widen(preview_snap.path) : gui::widen(preview_snap.details),
                              gui_.theme.dim, gui_.font_small);
        } else {
            gui_.text_clipped({ pcard.left + 10, pcard.top + 22, pcard.right - 10, pcard.top + 44 },
                              L"选择左侧作业或输入神秘代码后在此预览作业信息",
                              gui_.theme.faint, gui_.font_small);
        }
        y = pcard.bottom + 6;
    }
    {
        bool has_preview = preview_snap.metadata_valid && copilot_preview_path_ == copilot_path_ && !copilot_path_.empty();
        if (has_preview) {
            copilot_video_url_ = detect_bilibili_video_url(preview_snap.details);
            copilot_map_url_ = copilot_map_url_for(preview_snap.stage);
        } else {
            copilot_video_url_.clear();
            copilot_map_url_ = copilot_map_url_for("");
        }
        int lx = ox;
        if (!copilot_video_url_.empty()) {
            draw_link("cp-video-link", L"视频链接", copilot_video_url_, lx, y);
            lx += gui_.text_size(L"视频链接", gui_.font_small).cx + 16;
        }
        draw_link("cp-prts-link", L"自动战斗作业分享", "https://prts.plus", lx, y);
        lx += gui_.text_size(L"自动战斗作业分享", gui_.font_small).cx + 16;
        if (log_w == 0) draw_link("cp-map-link-inline", L"自动战斗地图坐标", copilot_map_url_, lx, y);
        y += 24;
    }

    const bool cp_form_tab = (copilot_tab_ == 0 || copilot_tab_ == 3);
    const bool cp_list_tab = (copilot_tab_ == 0 || copilot_tab_ == 2);
    if (!cp_list_tab) copilot_use_list_ = false;
    const bool form_on = cp_form_tab && copilot_opt_["formation"];
    const bool effective_operbox = copilot_enable_operbox_ && form_on && cp_form_tab;

    auto chk = [&](const char* cid, const char* key, const wchar_t* label, bool enabled = true) {
        CheckState st = copilot_opt_[key] ? CheckState::On : CheckState::Off;
        if (gui_.checkbox3(cid, { ox, y, ox + ow, y + 22 }, label, st, nullptr, true, enabled)) {
            copilot_opt_[key] = (st == CheckState::On);
        }
        y += 26;
    };

    if (cp_form_tab) {
        chk("cp-formation", "formation", L"自动编队");
    }
    if (form_on) {
        // 使用编队 + 编队序号 1..4
        {
            CheckState st = copilot_use_formation_ ? CheckState::On : CheckState::Off;
            if (gui_.checkbox3("cp-use_formation", { ox, y, ox + 110, y + 22 }, L"使用编队", st)) {
                copilot_use_formation_ = (st == CheckState::On);
                save_cp_prefs();
            }
            if (copilot_use_formation_) {
                int cur = std::clamp(copilot_formation_index_, 1, 4) - 1;
                int hit = gui_.option_strip("cp-formation-index", { ox + 118, y - 1, ox + 118 + 152, y + 23 },
                                            { L"1", L"2", L"3", L"4" }, cur);
                if (hit >= 0 && hit + 1 != copilot_formation_index_) {
                    copilot_formation_index_ = hit + 1;
                    save_cp_prefs();
                }
            }
            y += 28;
        }
        chk("cp-ignore_requirements", "ignore_requirements", L"忽略干员属性要求");
        {
            CheckState st = copilot_use_support_ ? CheckState::On : CheckState::Off;
            if (gui_.checkbox3("cp-use-support", { ox, y, ox + 120, y + 22 }, L"借助战", st)) {
                copilot_use_support_ = (st == CheckState::On);
            }
            if (copilot_use_support_) {
                int cur = copilot_support_ == 3 ? 1 : 0;
                int hit = gui_.option_strip("cp-support", { ox + 128, y, ox + 128 + 152, y + 24 },
                                            { L"补漏", L"随机" }, cur);
                if (hit >= 0) copilot_support_ = hit == 1 ? 3 : 1;
            }
            y += 28;
        }
        chk("cp-add_trust", "add_trust", L"补充低信赖干员");
        {
            CheckState st = copilot_opt_["user_additional"] ? CheckState::On : CheckState::Off;
            if (gui_.checkbox3("cp-user_add", { ox, y, ox + 150, y + 22 }, L"追加自定干员", st)) {
                copilot_opt_["user_additional"] = (st == CheckState::On);
            }
            if (gui_.button("cp-user_edit", { ox + 158, y, ox + 214, y + 22 },
                            cp_add_edit_ ? L"收起" : L"编辑", 0)) {
                cp_add_edit_ = !cp_add_edit_;
            }
            if (!cp_add_name_.empty()) {
                gui_.text(ox + 222, y + 3,
                          L"已添加 " + std::to_wstring(cp_add_name_.size()) + L" 名",
                          gui_.theme.dim, gui_.font_small);
            }
            y += 28;
        }
        if (cp_add_edit_) {
            // 追加自定干员编辑器：压缩到选项列内（原 x+344 超出 320px 列宽，压到右侧日志列）
            int ix = ox + 2;
            int iy = y;
            const int gap = 6;
            const int name_w = 92, skill_w = 68, module_w = 76, add_w = 42;
            gui_.text_input("cp-add-name", { ix, iy, ix + name_w, iy + 24 }, cp_add_name_in_, L"干员名");
            int nx = ix + name_w + gap;
            gui_.number_input("cp-add-skill", { nx, iy, nx + skill_w, iy + 24 }, L"技能", cp_add_skill_in_, 1, 0, 3);
            nx += skill_w + gap;
            gui_.number_input("cp-add-module", { nx, iy, nx + module_w, iy + 24 }, L"模组", cp_add_module_in_, 1, 0, 4);
            nx += module_w + gap;
            if (gui_.button("cp-add-do", { nx, iy, nx + add_w, iy + 24 }, L"添加", 0)) {
                if (cp_add_name_in_.empty()) log_msg("干员名称不合法：", "error");
                else {
                    cp_add_name_.push_back(cp_add_name_in_);
                    cp_add_skill_.push_back(cp_add_skill_in_);
                    cp_add_module_.push_back(cp_add_module_in_);
                    cp_add_name_in_.clear();
                }
            }
            y += 28;
            static const wchar_t* kModNames[] = { L"不使用模组", L"χ", L"γ", L"α", L"Δ" };
            for (size_t i = 0; i < cp_add_name_.size(); ++i) {
                if (y + 22 < opt_r.top) { y += 24; continue; }
                int md = std::clamp(cp_add_module_[i], 0, 4);
                std::string line = cp_add_name_[i] + "  技能" + std::to_string(cp_add_skill_[i])
                                 + "  模组:" + util::wide_to_utf8(kModNames[md]);
                gui_.text_clipped({ ox + 8, y + 3, ox + ow - 52, y + 21 }, gui::widen(line),
                                  gui_.theme.text, gui_.font_small);
                if (gui_.button(("cp-add-del-" + std::to_string(i)).c_str(),
                                { ox + ow - 46, y, ox + ow, y + 22 }, L"删除", 0)) {
                    cp_add_name_.erase(cp_add_name_.begin() + (long)i);
                    cp_add_skill_.erase(cp_add_skill_.begin() + (long)i);
                    cp_add_module_.erase(cp_add_module_.begin() + (long)i);
                    break;
                }
                y += 24;
            }
        }
        // 使用一图流数据辅助编队
        {
            CheckState st = copilot_enable_operbox_ ? CheckState::On : CheckState::Off;
            if (gui_.checkbox3("cp-use_operbox", { ox, y, ox + 178, y + 22 },
                               L"使用一图流数据辅助编队", st, nullptr, true, can_operbox)) {
                copilot_enable_operbox_ = (st == CheckState::On);
                save_cp_prefs();
            }
            if (gui_.button("cp-operbox_cfg", { ox + 184, y, ox + 236, y + 22 }, L"配置", 0)) {
                operbox_cfg_open_ = !operbox_cfg_open_;
            }
            y += 26;
            if (!can_operbox && !operbox_cfg_open_) {
                gui_.text_clipped({ ox + 8, y, ox + ow, y + 18 },
                                  L"需启用一图流 Token 并同步干员数据",
                                  gui_.theme.faint, gui_.font_small);
                y += 20;
            }
            if (operbox_cfg_open_) {
                RECT cfg{ ox, y, ox + ow, y + 84 };
                gui_.round_rect(cfg, gui_.theme.card_bg_soft, gui_.theme.border, 3);
                int cy = y + 6;
                CheckState en = yituliu_enabled_ ? CheckState::On : CheckState::Off;
                if (gui_.checkbox3("cp-yituliu-en", { ox + 6, cy, ox + 190, cy + 22 },
                                   L"从一图流获取干员数据", en)) {
                    yituliu_enabled_ = (en == CheckState::On);
                    save_cp_prefs();
                }
                cy += 28;
                gui_.text(ox + 6, cy + 4, L"Token", gui_.theme.dim, gui_.font_small);
                std::string before_tok = yituliu_token_;
                int sync_bw = 56;
                gui_.text_input("cp-yituliu-token", { ox + 54, cy, ox + ow - sync_bw - 12, cy + 24 },
                                yituliu_token_, L"OpenAPI Token");
                if (yituliu_token_ != before_tok) save_cp_prefs();
                if (gui_.button("cp-yituliu-sync", { ox + ow - sync_bw - 6, cy, ox + ow - 6, cy + 24 },
                                operbox_syncing_ ? L"同步中" : L"同步", 1,
                                !operbox_syncing_ && !id.empty())) {
                    if (!yituliu_enabled_) {
                        yituliu_enabled_ = true;
                        save_cp_prefs();
                    }
                    copilot_sync_operbox(id);
                }
                cy += 28;
                if (!operbox_sync_note_.empty()) {
                    gui_.text_clipped({ ox + 8, cy, ox + ow - 6, cy + 18 }, gui::widen(operbox_sync_note_),
                                      gui_.theme.dim, gui_.font_small);
                } else if (!operbox_sync_text_.empty()) {
                    gui_.text_clipped({ ox + 8, cy, ox + ow - 6, cy + 18 },
                                      L"上次同步时间：" + gui::widen(operbox_sync_text_),
                                      gui_.theme.dim, gui_.font_small);
                }
                y = cfg.bottom + 8;
            } else if (copilot_enable_operbox_ && can_operbox) {
                gui_.text(ox + 8, y + 3, L"上次同步时间：" + gui::widen(operbox_sync_text_),
                          gui_.theme.dim, gui_.font_small);
                if (gui_.button("cp-operbox-sync2", { ox + ow - 62, y, ox + ow, y + 22 },
                                operbox_syncing_ ? L"同步中" : L"同步", 0,
                                !operbox_syncing_ && !id.empty())) {
                    copilot_sync_operbox(id);
                }
                y += 28;
            }
        }
    }

    if (cp_list_tab) {
        CheckState st = copilot_use_list_ ? CheckState::On : CheckState::Off;
        if (gui_.checkbox3("cp-use_list", { ox, y, ox + ow, y + 22 },
                           L"多作业模式", st)) {
            copilot_use_list_ = (st == CheckState::On);
        }
        y += 28;
    }
    if (copilot_use_list_ && copilot_tab_ == 0) {
        CheckState st = copilot_opt_["use_sanity_potion"] ? CheckState::On : CheckState::Off;
        if (gui_.checkbox3("cp-use_sanity_potion", { ox, y, ox + ow, y + 22 },
                           L"使用药剂", st)) {
            copilot_opt_["use_sanity_potion"] = (st == CheckState::On);
        }
        y += 26;
    }
    if (!copilot_use_list_ && (copilot_tab_ == 1 || copilot_tab_ == 3)) {
        CheckState st = copilot_loop_enabled_ ? CheckState::On : CheckState::Off;
        if (gui_.checkbox3("cp-loop-en", { ox, y, ox + 90, y + 22 }, L"循环次数", st)) {
            copilot_loop_enabled_ = (st == CheckState::On);
        }
        gui_.number_input("cp-loop", { ox + 96, y, ox + 190, y + 22 }, L"", copilot_loop_, 1, 0, 9999);
        y += 28;
    }

    // 官方作业列表面板：保全/其他活动恒显示；主线/悖论在多作业模式显示
    const bool show_list = (copilot_use_list_ && (copilot_tab_ == 0 || copilot_tab_ == 2))
                        || copilot_tab_ == 1 || copilot_tab_ == 3;
    if (show_list) {
        if (cp_list_checked_.size() != cp_list_paths_.size()) cp_list_checked_.assign(cp_list_paths_.size(), true);
        if (cp_list_raid_.size() != cp_list_paths_.size()) cp_list_raid_.assign(cp_list_paths_.size(), false);
        if (cp_list_nav_override_.size() != cp_list_paths_.size()) cp_list_nav_override_.assign(cp_list_paths_.size(), false);
        if (cp_list_names_.size() != cp_list_paths_.size()) cp_list_names_.resize(cp_list_paths_.size());
        gui_.text(ox, y + 2, L"作业列表（" + std::to_wstring(cp_list_paths_.size()) + L"）",
                  gui_.theme.dim, gui_.font_small);
        y += 20;
        int erase_i = -1;
        int select_i = -1;
        for (size_t i = 0; i < cp_list_paths_.size(); ++i) {
            if (y + 24 < opt_r.top) { y += 26; continue; }
            bool has_chk = (copilot_tab_ == 0 || copilot_tab_ == 2);
            int btn_w = 76;
            RECT row{ ox, y, ox + ow - btn_w, y + 24 };
            bool sel = (cp_list_sel_ == (int)i);
            bool hov = gui_.hovered(row);
            gui_.round_rect(row, sel ? gui_.theme.primary_light : (hov ? gui_.theme.hover : gui_.theme.card_bg_soft),
                            sel ? gui_.theme.primary : gui_.theme.border, 3);
            if (cp_list_raid_[i]) gui_.fill({ row.left + 2, row.top + 2, row.left + 5, row.bottom - 2 }, gui_.theme.warn);
            int tx = row.left + 8;
            if (has_chk) {
                CheckState st = cp_list_checked_[i] ? CheckState::On : CheckState::Off;
                if (gui_.checkbox3(("cp-list-chk-" + std::to_string(i)).c_str(),
                                   { row.left + 4, row.top + 2, row.left + 22, row.bottom - 2 }, L"", st)) {
                    cp_list_checked_[i] = (st == CheckState::On);
                    if (!is_exec_busy(id, ex)) save_cp_list();
                }
                tx = row.left + 26;
            }
            std::string title = cp_list_names_[i];
            if (title.empty()) {
                size_t slash = cp_list_paths_[i].find_last_of("\\/");
                title = slash == std::string::npos ? cp_list_paths_[i] : cp_list_paths_[i].substr(slash + 1);
            }
            if (cp_list_raid_[i]) title += " [突袭]";
            gui_.text_clipped({ tx, row.top + 4, row.right - 4, row.bottom - 2 },
                              gui::widen(title), sel ? gui_.theme.accent_text : gui_.theme.text, gui_.font_small);
            if (hov && gui_.input().pressed) cp_list_sel_ = (int)i;
            if (gui_.button(("cp-list-view-" + std::to_string(i)).c_str(),
                            { ox + ow - btn_w + 2, y, ox + ow - 38, y + 24 }, L"查看", 0)) {
                select_i = (int)i;
            }
            if (gui_.button(("cp-list-del-" + std::to_string(i)).c_str(),
                            { ox + ow - 34, y, ox + ow, y + 24 }, L"删除", 0)) {
                erase_i = (int)i;
            }
            y += 26;
        }
        if (select_i >= 0 && select_i < (int)cp_list_paths_.size()) {
            copilot_path_ = cp_list_paths_[(size_t)select_i];
            copilot_web_id_ = 0;
            copilot_rated_ = false;
            copilot_type_bound_path_.clear();
            inspect_copilot_file(copilot_path_);
        }
        if (erase_i >= 0 && erase_i < (int)cp_list_paths_.size()) {
            cp_list_paths_.erase(cp_list_paths_.begin() + erase_i);
            cp_list_names_.erase(cp_list_names_.begin() + erase_i);
            cp_list_checked_.erase(cp_list_checked_.begin() + erase_i);
            cp_list_raid_.erase(cp_list_raid_.begin() + erase_i);
            cp_list_nav_override_.erase(cp_list_nav_override_.begin() + erase_i);
            cp_list_sel_ = -1;
            save_cp_list();
        }
        // 底部按钮：批量导入 / 清空 / 添加
        {
            RECT b_imp{ ox, y, ox + 76, y + 26 };
            if (gui_.button("cp-list-import", b_imp, L"批量导入", 0)) {
                defer_ui([this, save_cp_list] {
                    auto files = browse_files_multi_json(hwnd_, L"批量导入作业");
                    int added = 0;
                    for (const auto& f : files) {
                        CopilotFileEntry meta;
                        if (!read_copilot_metadata(f, meta)) continue;
                        cp_list_paths_.push_back(f);
                        cp_list_names_.push_back(!meta.stage.empty() ? meta.stage : meta.title);
                        cp_list_checked_.push_back(true);
                        cp_list_raid_.push_back(false);
                        cp_list_nav_override_.push_back(false);
                        ++added;
                    }
                    if (added > 0) {
                        save_cp_list();
                        set_notice("已导入 " + std::to_string(added) + " 个作业");
                    }
                });
            }
            RECT b_clr{ ox + 82, y, ox + 132, y + 26 };
            if (gui_.button("cp-list-clear", b_clr, L"清空", 0)) {
                cp_list_paths_.clear(); cp_list_names_.clear(); cp_list_checked_.clear();
                cp_list_raid_.clear(); cp_list_nav_override_.clear(); cp_list_sel_ = -1;
                save_cp_list();
            } else if (gui_.hovered(b_clr) && gui_.input().rpressed) {
                for (int i = (int)cp_list_paths_.size() - 1; i >= 0; --i) {
                    if (i < (int)cp_list_checked_.size() && !cp_list_checked_[(size_t)i]) {
                        cp_list_paths_.erase(cp_list_paths_.begin() + i);
                        cp_list_names_.erase(cp_list_names_.begin() + i);
                        cp_list_checked_.erase(cp_list_checked_.begin() + i);
                        cp_list_raid_.erase(cp_list_raid_.begin() + i);
                        cp_list_nav_override_.erase(cp_list_nav_override_.begin() + i);
                    }
                }
                cp_list_sel_ = -1;
                save_cp_list();
            }
            RECT b_add{ ox + 138, y, ox + 188, y + 26 };
            bool lclick = gui_.button("cp-list-add", b_add, L"添加", 0);
            bool rclick = gui_.hovered(b_add) && gui_.input().rpressed;
            if (lclick || rclick) {
                std::string name = copilot_stage_;
                while (!name.empty() && (name.front() == ' ' || name.front() == '\t')) name.erase(name.begin());
                while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();
                if (copilot_path_.empty()) {
                    log_msg("未选择作业", "error");
                } else if (!name.empty() && name.find_first_of(":',.()|[]?，。【】｛｝；：") != std::string::npos) {
                    log_msg("关卡名无效，无法导航", "error");
                } else {
                    CopilotFileEntry meta;
                    read_copilot_metadata(copilot_path_, meta);
                    std::string disp = !name.empty() ? name
                        : (!meta.stage.empty() ? meta.stage
                           : (!meta.title.empty() ? meta.title : copilot_path_));
                    cp_list_paths_.push_back(copilot_path_);
                    cp_list_names_.push_back(disp);
                    cp_list_checked_.push_back(true);
                    cp_list_raid_.push_back(rclick);
                    cp_list_nav_override_.push_back(!name.empty());
                    cp_list_sel_ = (int)cp_list_paths_.size() - 1;
                    save_cp_list();
                }
            }
            y += 32;
        }
        {
            gui_.text(ox, y + 4, L"关卡名", gui_.theme.dim, gui_.font_small);
            gui_.text_input("cp-list-name", { ox + 52, y, ox + ow, y + 24 },
                            copilot_stage_, L"关卡名, 例: 1-7");
            y += 30;
        }
    }

    rh = y - y0 + 12;
    gui_.end_scroll();

    // 右侧日志列（官方共享日志）+ 评价 + 地图坐标
    const bool show_like = copilot_web_id_ > 0 && !copilot_rated_;
    const std::string map_url_now = copilot_map_url_.empty() ? copilot_map_url_for("") : copilot_map_url_;
    if (log_w > 0) {
        int bottom_res = 30 + (show_like ? 44 : 0);
        RECT log_area{ log_r.left, log_r.top, log_r.right, log_r.bottom - bottom_res };
        if (log_area.bottom > log_area.top + 40) draw_log_column(log_area, id, "maa");
        int ly = log_r.bottom - bottom_res + 6;
        if (show_like) {
            gui_.text_clipped({ log_r.left, ly, log_r.right, ly + 18 },
                              L"作业怎么样？评价下吧！", gui_.theme.text, gui_.font_small);
            RECT like_b{ log_r.left + 20, ly + 22, log_r.left + 72, ly + 44 };
            RECT dislike_b{ log_r.left + 84, ly + 22, log_r.left + 136, ly + 44 };
            auto emoji_btn = [&](RECT r, const wchar_t* glyph) -> bool {
                bool hov = gui_.hovered(r);
                gui_.round_rect(r, hov ? gui_.theme.hover : gui_.theme.card_bg, gui_.theme.border, 4);
                static HFONT ef = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                    DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI Emoji");
                SIZE sz = gui_.text_size(glyph, ef);
                gui_.text(r.left + (r.right - r.left - sz.cx) / 2, r.top + (r.bottom - r.top - sz.cy) / 2,
                          glyph, gui_.theme.text, ef);
                return hov && gui_.input().pressed;
            };
            if (emoji_btn(like_b, L"\U0001f44d")) copilot_rate_web(copilot_web_id_, 1);
            if (emoji_btn(dislike_b, L"\U0001f44e")) copilot_rate_web(copilot_web_id_, -1);
        }
        draw_link("cp-map-link", L"自动战斗地图坐标", map_url_now, log_r.left, log_r.bottom - 20);
    }

    // 开始 / 停止
    {
        bool busy = is_exec_busy(id, ex);
        RECT sb{ ox, content.bottom - 34, ox + 120, content.bottom };
        if (busy) {
            if (gui_.button("copilot-stop", sb, L"停止", 2)) {
                log_msg("正在停止……");
                post_action([this, id] { hub_->request_stop_executor(id); }, "停止作业");
            }
        } else if (gui_.button("copilot-start", sb, L"开始", 1, !id.empty())) {
            auto do_start = [&](mj::Value p) {
                post_action([this, id, p]() mutable {
                    std::string error;
                    if (!resolve_copilot_params(id, p, error)) {
                        push_ui_log(id, error, "error");
                        set_notice(error);
                        return;
                    }
                    apply_startup_connect(id);
                    if (!hub_->connect_executor(id)) {
                        std::string err = "连接失败：" + hub_->executor_status(id).get_str("last_error", "");
                        push_ui_log(id, err, "error");
                        set_notice(err);
                        return;
                    }
                    action_run(id, "Copilot", p);
                }, "自动战斗");
            };
            if (effective_operbox && !can_operbox) {
                log_msg("当前没有可用的一图流干员数据，无法辅助编队。请先从一图流获取干员数据，或关闭 “使用一图流数据辅助编队”。", "error");
            } else if (copilot_use_list_) {
                std::vector<int> selected;
                for (size_t i = 0; i < cp_list_paths_.size(); ++i) {
                    bool checked = i < cp_list_checked_.size() ? cp_list_checked_[i] : true;
                    if (checked) selected.push_back((int)i);
                }
                if (selected.empty()) {
                    log_msg("正在使用 “多作业模式”，但未添加任何作业", "error");
                } else {
                    if (selected.size() == 1) {
                        log_msg("正在使用 “多作业模式” 执行单个作业, 不推荐此行为。 单个作业请直接运行", "warning");
                    }
                    std::set<int> types;
                    bool unknown = false;
                    for (int idx : selected) {
                        mj::Value j;
                        std::string raw;
                        if (!util::read_file(cp_list_paths_[(size_t)idx], raw)
                            || !mj::try_parse(raw, j) || !j.is_object()) {
                            unknown = true;
                            continue;
                        }
                        types.insert(copilot_type_from_json(j));
                    }
                    if (unknown) log_msg("部分作业类型解析失败，跳过类型检查", "warning");
                    bool fail = false;
                    if (types.size() > 1) {
                        log_msg("正在使用 “多作业模式”，不支持混用不同类型作业", "error");
                        fail = true;
                    } else if (!types.empty()) {
                        int only = *types.begin();
                        if ((copilot_tab_ == 2 && only != 2) || (copilot_tab_ == 0 && only != 0)) {
                            log_msg("当前选择的作业与页签不匹配", "error");
                            fail = true;
                        }
                    }
                    if (!fail) {
                        mj::Value p = mj::Value::object();
                        mj::Value arr = mj::Value::array();
                        for (int idx : selected) {
                            mj::Value it = mj::Value::object();
                            it.set("id", (int64_t)idx);
                            it.set("filename", cp_list_paths_[(size_t)idx]);
                            if (copilot_tab_ != 2) {
                                bool nav = idx < (int)cp_list_nav_override_.size() && cp_list_nav_override_[(size_t)idx];
                                if (nav && idx < (int)cp_list_names_.size() && !cp_list_names_[(size_t)idx].empty())
                                    it.set("nav_name_override", cp_list_names_[(size_t)idx]);
                                it.set("is_raid", idx < (int)cp_list_raid_.size() && cp_list_raid_[(size_t)idx]);
                            }
                            arr.push(std::move(it));
                        }
                        if (copilot_tab_ == 2) {
                            p.set("copilot_type", (int64_t)2);
                            p.set("list", std::move(arr));
                        } else {
                            p.set("copilot_type", (int64_t)0);
                            p.set("copilot_list", std::move(arr));
                            p.set("formation", form_on);
                            p.set("support_unit_usage", (int64_t)(
                                copilot_use_support_ ? (copilot_support_ == 3 ? 3 : 1) : 0));
                            p.set("add_trust", copilot_opt_["add_trust"]);
                            p.set("ignore_requirements", copilot_opt_["ignore_requirements"]);
                            p.set("loop_times", (int64_t)1);
                            p.set("use_sanity_potion", copilot_opt_["use_sanity_potion"]);
                            p.set("operbox_data_path", std::string(effective_operbox ? operbox_data_file_path() : ""));
                            if (copilot_use_formation_ && copilot_formation_index_ > 0)
                                p.set("formation_index", (int64_t)copilot_formation_index_);
                            if (copilot_opt_["user_additional"] && !cp_add_name_.empty()) {
                                mj::Value ua = mj::Value::array();
                                for (size_t i = 0; i < cp_add_name_.size(); ++i) {
                                    mj::Value u = mj::Value::object();
                                    u.set("name", cp_add_name_[i]);
                                    u.set("skill", (int64_t)cp_add_skill_[i]);
                                    u.set("module", (int64_t)cp_add_module_[i]);
                                    ua.push(std::move(u));
                                }
                                p.set("user_additional", std::move(ua));
                            }
                        }
                        do_start(std::move(p));
                    }
                }
            } else {
                // 单作业
                if (copilot_path_.empty()) {
                    log_msg("未选择作业", "error");
                } else {
                    int t = (preview_snap.metadata_valid && copilot_preview_path_ == copilot_path_)
                        ? (preview_snap.cat == "sss" ? 1 : preview_snap.cat == "paradox" ? 2 : 0)
                        : copilot_type_;
                    bool is_sss = (t == 1);
                    if ((is_sss && copilot_tab_ != 1) || (!is_sss && copilot_tab_ == 1)) {
                        log_msg("当前选择的作业与页签不匹配", "error");
                    } else if (t == 2 || copilot_tab_ == 2) {
                        mj::Value p = mj::Value::object();
                        p.set("filename", copilot_path_);
                        p.set("copilot_type", (int64_t)2);
                        do_start(std::move(p));
                    } else {
                        mj::Value p = mj::Value::object();
                        p.set("filename", copilot_path_);
                        p.set("copilot_type", (int64_t)(is_sss ? 1 : 0));
                        int loop_times = 1;
                        if (copilot_tab_ == 1 || copilot_tab_ == 3)
                            loop_times = copilot_loop_enabled_ ? copilot_loop_ : 1;
                        p.set("formation", form_on);
                        p.set("support_unit_usage", (int64_t)(
                            copilot_use_support_ ? (copilot_support_ == 3 ? 3 : 1) : 0));
                        p.set("add_trust", copilot_opt_["add_trust"]);
                        p.set("ignore_requirements", copilot_opt_["ignore_requirements"]);
                        p.set("loop_times", (int64_t)loop_times);
                        p.set("use_sanity_potion", false);
                        p.set("operbox_data_path", std::string(effective_operbox ? operbox_data_file_path() : ""));
                        if (copilot_use_formation_ && copilot_formation_index_ > 0)
                            p.set("formation_index", (int64_t)copilot_formation_index_);
                        if (copilot_opt_["user_additional"] && !cp_add_name_.empty()) {
                            mj::Value ua = mj::Value::array();
                            for (size_t i = 0; i < cp_add_name_.size(); ++i) {
                                mj::Value u = mj::Value::object();
                                u.set("name", cp_add_name_[i]);
                                u.set("skill", (int64_t)cp_add_skill_[i]);
                                u.set("module", (int64_t)cp_add_module_[i]);
                                ua.push(std::move(u));
                            }
                            p.set("user_additional", std::move(ua));
                        }
                        do_start(std::move(p));
                    }
                }
            }
        }
    }
}

// ================================================================ 小工具 (Toolbox)
// 小游戏条目（对齐 MAA GUI：StageActivityV2 动态条目 + StageManager 预置条目）
// 小游戏条目（对齐 MAA GUI「牛杂」v6.23.4：StageActivityV2 动态条目 + StageManager 预置条目）
struct MiniGameItem {
    std::string value;
    std::wstring display;
    std::wstring category;
    std::wstring tip;
};

static std::wstring mg_l10n_expand(const std::string& in, int depth = 0) {
    std::wstring out;
    size_t i = 0;
    while (i < in.size()) {
        if (in.compare(i, 5, "{key=") == 0) {
            size_t end = in.find('}', i + 5);
            if (end != std::string::npos && depth < 6) {
                std::string key = in.substr(i + 5, end - (i + 5));
                auto it = autohub_mg_l10n::table().find(key);
                if (it != autohub_mg_l10n::table().end()) {
                    out += mg_l10n_expand(it->second, depth + 1);
                    i = end + 1;
                    continue;
                }
            }
        }
        size_t next = in.find("{key=", i + 1);
        size_t chunk_end = (next == std::string::npos) ? in.size() : next;
        out += gui::widen(in.substr(i, chunk_end - i));
        i = chunk_end;
    }
    return out;
}

static std::wstring mg_l10n_get(const std::string& key, const std::wstring& fallback) {
    auto it = autohub_mg_l10n::table().find(key);
    if (it == autohub_mg_l10n::table().end()) return fallback;
    return mg_l10n_expand(it->second);
}

static std::wstring mg_fmt(std::wstring tmpl, const std::vector<std::wstring>& args) {
    for (size_t k = 0; k < args.size(); ++k) {
        std::wstring ph = L"{" + std::to_wstring(k) + L"}";
        size_t pos = 0;
        while ((pos = tmpl.find(ph, pos)) != std::wstring::npos) {
            tmpl.replace(pos, ph.size(), args[k]);
            pos += args[k].size();
        }
    }
    return tmpl;
}

// "yyyy/MM/dd HH:mm:ss" 按 UTC 解析后再减 TimeZone 小时（与官方 StageManager.ParseMiniGameEntry 一致）
static int64_t mg_parse_act_time(const std::string& s, int tz_hours) {
    int Y = 0, Mo = 0, D = 0, h = 0, mi = 0, se = 0;
    if (sscanf(s.c_str(), "%d/%d/%d %d:%d:%d", &Y, &Mo, &D, &h, &mi, &se) != 6) return 0;
    struct tm t{};
    t.tm_year = Y - 1900;
    t.tm_mon = Mo - 1;
    t.tm_mday = D;
    t.tm_hour = h;
    t.tm_min = mi;
    t.tm_sec = se;
    time_t e = _mkgmtime(&t);
    if (e <= 0) return 0;
    return (int64_t)e - (int64_t)tz_hours * 3600;
}

static std::vector<MiniGameItem> collect_minigame_items(const std::string& server,
                                                        const std::string& core_version) {
    std::vector<MiniGameItem> out;
    const double now = util::now_sec();
    std::string content;
    if (util::read_file(util::data_sub("state") + "\\StageActivityV2.json", content)) {
        mj::Value root;
        if (mj::try_parse(content, root) && root.is_object()) {
            const std::string srv = stage_catalog::normalize_server(server);
            const mj::Value* r = root.find(srv);
            if (!r || !r->is_object()) r = root.find("Official");
            if (r && r->is_object()) {
                if (auto* mg = r->find("miniGame")) {
                    std::vector<const mj::Value*> tokens;
                    if (mg->is_array()) for (auto& x : mg->items()) tokens.push_back(&x);
                    else if (mg->is_object()) tokens.push_back(mg);
                    for (const mj::Value* it : tokens) {
                        if (!it->is_object()) continue;   // 字符串 token 无时间字段，官方 BeingOpen=false 被过滤
                        std::string val = it->get_str("Value", it->get_str("value", ""));
                        std::string disp_key = it->get_str("DisplayKey", "");
                        std::string tip_key = it->get_str("TipKey", "");
                        std::string disp_raw = it->get_str("Display", "");
                        std::string tip_raw = it->get_str("Tip", "");
                        std::string cat_raw = it->get_str("Category", "");
                        std::string cat_key = it->get_str("CategoryKey", "");
                        int tz = (int)it->get_int("TimeZone", 0);
                        int64_t start = mg_parse_act_time(it->get_str("UtcStartTime", ""), tz);
                        int64_t expire = mg_parse_act_time(it->get_str("UtcExpireTime", ""), tz);
                        if (start == 0 && expire == 0) continue;
                        if (start != 0 && now <= (double)start) continue;
                        if (expire != 0 && now >= (double)expire) continue;
                        std::string min_req = it->get_str("MinimumRequired", "");
                        std::wstring tip_override;
                        if (!min_req.empty()) {
                            if (core_version.empty() || !version_at_least(core_version, min_req)) {
                                tip_override = mg_l10n_get("VersionUpdate.LowVersion")
                                             + L"\n" + mg_l10n_get("VersionUpdate.MinimumRequirements")
                                             + gui::widen(min_req);
                            }
                        }
                        std::wstring display;
                        if (!disp_raw.empty()) display = gui::widen(disp_raw);
                        else if (!disp_key.empty()) display = mg_l10n_get(disp_key, gui::widen(disp_key));
                        if (display.empty()) display = gui::widen(val);
                        if (val.empty()) val = util::wide_to_utf8(display);
                        std::wstring category;
                        if (!cat_key.empty()) {
                            std::wstring c = mg_l10n_get(cat_key, L"");
                            if (!c.empty()) category = c;
                        }
                        if (category.empty() && !cat_raw.empty()) category = gui::widen(cat_raw);
                        bool has_time_fields = !it->get_str("UtcStartTime", "").empty() || !it->get_str("UtcExpireTime", "").empty();
                        if (category.empty()) {
                            category = mg_l10n_get(has_time_fields ? "Toolbox.MiniGame.Category.CurrentEvent"
                                                                   : "Toolbox.MiniGame.Category.Permanent");
                        }
                        std::wstring tip;
                        if (!tip_override.empty()) tip = tip_override;
                        else if (!tip_key.empty()) tip = mg_l10n_get(tip_key, L"");
                        if (tip.empty() && !tip_raw.empty()) tip = gui::widen(tip_raw);
                        if (tip.empty() && !disp_key.empty()) tip = mg_l10n_get(disp_key + ".Tip", L"");
                        if (tip.empty() && !disp_key.empty()) tip = mg_l10n_get(disp_key, L"");
                        if (tip.empty()) tip = gui::widen(disp_raw);
                        out.push_back({ val, display, category, tip });
                    }
                }
            }
        }
    }
    struct Def {
        const char* value;
        const char* display_key;
        const char* tip_key;
        const char* category_key;
    };
    static const Def defs[] = {
        { "MiniGame@SecretFront", "Toolbox.MiniGame.SecretFront", "Toolbox.MiniGame.SecretFront.Tip", "Toolbox.MiniGame.Category.Permanent" },
        { "Reclamation", "Toolbox.MiniGame.Reclamation.Title", nullptr, "Toolbox.MiniGame.Category.Permanent" },
        { "SS@Store@Begin", "Toolbox.MiniGame.Name.SsStore", "Toolbox.MiniGame.Name.SsStore.Tip", "Toolbox.MiniGame.Category.PermanentFeature" },
        { "GreenTicket@Store@Begin", "Toolbox.MiniGame.Name.GreenTicketStore", "Toolbox.MiniGame.Name.GreenTicketStore.Tip", "Toolbox.MiniGame.Category.PermanentFeature" },
        { "YellowTicket@Store@Begin", "Toolbox.MiniGame.Name.YellowTicketStore", "Toolbox.MiniGame.Name.YellowTicketStore.Tip", "Toolbox.MiniGame.Category.PermanentFeature" },
        { "RA@Store@Begin", "Toolbox.MiniGame.Name.RAStore", "Toolbox.MiniGame.Name.RAStore.Tip", "Toolbox.MiniGame.Category.PermanentFeature" },
        { "MiniGame@AutoRaisePotential@Begin", "Toolbox.MiniGame.AutoRaisePotential", "Toolbox.MiniGame.AutoRaisePotential.Tip", "Toolbox.MiniGame.Category.PermanentFeature" },
        { "MiniGame@MaterialSynthesis@Begin", "Toolbox.MiniGame.MaterialSynthesis", "Toolbox.MiniGame.MaterialSynthesis.Tip", "Toolbox.MiniGame.Category.PermanentFeature" },
        { "MiniGame@CursedRelic@Begin", "Toolbox.MiniGame.CursedRelic", "Toolbox.MiniGame.CursedRelic.Tip", "Toolbox.MiniGame.Category.PermanentFeature" },
        { "StrongholdProtocol@Farm@Begin", "Toolbox.MiniGame.StrongholdProtocol", nullptr, "Toolbox.MiniGame.Category.Permanent" },
    };
    for (const auto& d : defs) {
        std::wstring disp = mg_l10n_get(d.display_key, gui::widen(d.display_key));
        std::wstring tip = d.tip_key ? mg_l10n_get(d.tip_key, L"") : L"";
        std::wstring cat = mg_l10n_get(d.category_key, L"");
        out.push_back({ d.value, disp, cat, tip });
    }
    return out;
}

// 中文/英文等按分号切分（全角；先归一为 ;），去空白、去空项
static std::vector<std::string> mg_split_semicolon(const std::string& in, bool distinct) {
    std::string s = in;
    const std::string fw = "\xEF\xBC\x9B";   // ；
    size_t pos = 0;
    while ((pos = s.find(fw, pos)) != std::string::npos) {
        s.replace(pos, fw.size(), ";");
        pos += 1;
    }
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= s.size()) {
        size_t e = s.find(';', start);
        if (e == std::string::npos) e = s.size();
        std::string tok = s.substr(start, e - start);
        size_t a = 0, b = tok.size();
        while (a < b && (tok[a] == ' ' || tok[a] == '\t' || tok[a] == '\r' || tok[a] == '\n')) ++a;
        while (b > a && (tok[b - 1] == ' ' || tok[b - 1] == '\t' || tok[b - 1] == '\r' || tok[b - 1] == '\n')) --b;
        if (b > a) {
            tok = tok.substr(a, b - a);
            if (!distinct || std::find(out.begin(), out.end(), tok) == out.end()) out.push_back(tok);
        }
        if (e == s.size()) break;
        start = e + 1;
    }
    return out;
}

// 卫戍协议提示（官方 GetStrongholdProtocolTip：badge 带干员优先名单，PC 端追加提示）
static std::wstring mg_stronghold_tip(const std::string& core_path, int season, int mode, bool pc_connect) {
    if (season == 0) return mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.Alliance.Tip");
    if (mode != 0) {
        std::wstring t = mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.Regulation.Tip.Score");
        if (pc_connect) t += L"\n\n" + mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.Regulation.PC.Tip");
        return t;
    }
    std::wstring squad_names, shop_names;
    std::string bd_raw;
    mj::Value bd;
    if (!core_path.empty() && util::read_file(core_path + "\\resource\\battle_data.json", bd_raw)
        && mj::try_parse(bd_raw, bd) && bd.is_object()) {
        auto* cs = bd.find("chars");
        if (cs && cs->is_object()) {
            auto read_priority = [&](const std::string& path,
                                     std::vector<std::pair<std::string, bool>>& out) -> bool {
                std::string raw;
                mj::Value j;
                if (!util::read_file(path, raw) || !mj::try_parse(raw, j) || !j.is_object()) return false;
                auto* pr = j.find("priority");
                if (!pr || !pr->is_array()) return false;
                out.clear();
                for (auto& it : pr->items()) {
                    if (!it.is_object()) continue;
                    std::string id = it.get_str("id", "");
                    if (id.empty()) continue;
                    out.push_back({ id, it.get_bool("squad", false) });
                }
                return true;
            };
            std::vector<std::pair<std::string, bool>> list, custom;
            read_priority(core_path + "\\resource\\stronghold_protocol\\regulation\\purchase.json", list);
            if (read_priority(core_path + "\\resource\\purchase_custom.json", custom) && !custom.empty())
                list = custom;
            for (auto& e : list) {
                auto* ch = cs->find(e.first);
                if (!ch || !ch->is_object()) continue;
                std::string nm = ch->get_str("name", "");
                if (nm.empty()) continue;
                if (!shop_names.empty()) shop_names += L" → ";
                shop_names += gui::widen(nm);
                if (e.second) {
                    if (!squad_names.empty()) squad_names += L" → ";
                    squad_names += gui::widen(nm);
                }
            }
        }
    }
    if (squad_names.empty()) squad_names = L"—";
    if (shop_names.empty()) shop_names = L"—";
    std::wstring t = mg_fmt(mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.Regulation.Tip.Badge"),
                            { squad_names, shop_names });
    if (pc_connect) t += L"\n\n" + mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.Regulation.PC.Tip");
    return t;
}

void AutoHubWindow::page_toolbox(RECT content) {
    mj::Value snap = snapshot_fields({ "events" });
    mj::Value ex;
    std::string id;
    if (find_executor(selected_exec_, ex) && ex.get_str("kind", "") == "maa") {
        id = ex.get_str("id", "");
    } else {
        for (const auto& e : hub_->executors()) {
            if (e.kind == "maa") { find_executor(e.id, ex); id = e.id; break; }
        }
    }

    gui_.text(content.left, content.top, L"\u5c0f\u5de5\u5177", gui_.theme.text, gui_.font_bold);
    gui_.text(content.left + 72, content.top + 3,
              id.empty() ? L"\u672a\u627e\u5230 MAA \u6267\u884c\u5668"
                         : (L"\u5f53\u524d\u5b9e\u4f8b\uff1a" + gui::widen(ex.get_str("label", ""))),
              gui_.theme.dim, gui_.font_small);
    {
        std::string notice;
        { std::lock_guard<std::mutex> lk(msg_mtx_); notice = core_msg_; }
        if (!notice.empty()) {
            gui_.text_clipped({ content.left + 250, content.top + 2, content.right, content.top + 22 },
                              gui::widen(notice),
                              notice.find("\u5931\u8d25") != std::string::npos ? gui_.theme.err : gui_.theme.ok,
                              gui_.font_small);
        }
    }

    int y = content.top + 30;
    int hit = gui_.option_strip("tb-subtabs", { content.left, y, content.right, y + 28 },
                                { L"\u516c\u62db\u8bc6\u522b", L"\u4ed3\u5e93 / \u5e72\u5458\u8bc6\u522b",
                                  L"\u751f\u606f\u6f14\u7b97", L"\u725b\u6742", L"\u89c6\u9891\u8bc6\u522b" },
                                toolbox_tab_);
    if (hit >= 0) toolbox_tab_ = hit;
    y += 38;

    auto dispatch_tool = [this, id](const std::string& task, const mj::Value& params, const char* msg) {
        if (id.empty()) { set_notice("\u672a\u627e\u5230 MAA \u6267\u884c\u5668"); return; }
        post_action([this, id, task, params] {
            apply_startup_connect(id);
            if (!hub_->connect_executor(id)) {
                set_notice("\u8fde\u63a5\u5931\u8d25\uff1a" + hub_->executor_status(id).get_str("last_error", ""));
                return;
            }
            action_run(id, task, params);
        }, msg);
    };

    mj::Value exec_data = id.empty() ? mj::Value::object() : snapshot_exec_data(id);
    bool busy = is_exec_busy(id, ex);

    RECT body{ content.left, y, content.right, content.bottom };
    gui_.panel(body);

    if (toolbox_tab_ == 0) {
        int ay = body.top + 14;
        if (!busy) {
            if (gui_.button("tb-rec-run", { body.left + 14, ay, body.left + 214, ay + 30 },
                            L"\u25b6 \u5f00\u59cb\u516c\u62db\u8bc6\u522b (\u4ec5\u8ba1\u7b97)", 1, !id.empty())) {
                mj::Value p = mj::Value::object();
                p.set("times", (int64_t)0);
                p.set("refresh", false);
                mj::Value sel = mj::Value::array();
                sel.push((int64_t)6); sel.push((int64_t)5); sel.push((int64_t)4); sel.push((int64_t)3);
                p.set("select", std::move(sel));
                p.set("confirm", mj::Value::array());
                dispatch_tool("Recruit", p, "\u516c\u62db\u8bc6\u522b");
            }
        } else {
            if (gui_.button("tb-rec-stop", { body.left + 14, ay, body.left + 124, ay + 30 }, L"\u23f9 \u505c\u6b62", 2)) {
                post_action([this, id] { hub_->request_stop_executor(id); }, "\u505c\u6b62");
            }
        }
        gui_.text(body.left + 228, ay + 7,
                  L"\u8bc6\u522b\u5f53\u524d\u516c\u62db\u8bcd\u6761\u7ec4\u5408\u4e0e\u53ef\u51fa\u5e72\u5458\uff08\u4e0d\u6d88\u8017\u62db\u8058\u8bb8\u53ef\uff09",
                  gui_.theme.dim, gui_.font_small);

        RECT res_r{ body.left + 14, ay + 42, body.right - 14, body.bottom - 14 };
        gui_.round_rect(res_r, gui_.theme.card_bg_soft, gui_.theme.border, 4);
        std::vector<std::wstring> lines;
        if (auto* rr = exec_data.find("recruit_results"); rr && rr->is_object()) {
            lines.push_back(L"\u6700\u8fd1\u516c\u62db\u8bc6\u522b\u7ed3\u679c\uff1a");
            lines.push_back(gui::widen(mj::Value::dump_pretty(*rr)));
        }
        if (auto* evs = snap.find("events"); evs && evs->is_array()) {
            for (auto it = evs->items().rbegin(); it != evs->items().rend() && lines.size() < 40; ++it) {
                if (it->get_str("exec_id", "") != id) continue;
                std::string t = it->get_str("task", "");
                std::string w = it->get_str("what", "");
                if (t.find("Recruit") == std::string::npos && w.find("Recruit") == std::string::npos) continue;
                lines.push_back(gui::widen("[" + w + "] " + it->get_str("raw", "")));
            }
        }
        if (lines.empty()) {
            lines.push_back(L"\u6682\u65e0\u516c\u62db\u8bc6\u522b\u8bb0\u5f55\u3002\u8bf7\u5728\u6e38\u620f\u516c\u5f00\u62db\u52df\u754c\u9762\u70b9\u51fb\u4e0a\u65b9\u6309\u94ae\u5f00\u59cb\u8bc6\u522b\u3002");
        }
        gui_.begin_scroll({ res_r.left + 8, res_r.top + 8, res_r.right - 8, res_r.bottom - 8 },
                          (int)lines.size() * 20 + 16, scroll_["tb-rec"]);
        int ly = res_r.top + 10 - (int)scroll_["tb-rec"];
        for (const auto& l : lines) {
            if (ly + 20 >= res_r.top && ly <= res_r.bottom) {
                gui_.text_clipped({ res_r.left + 12, ly, res_r.right - 18, ly + 18 }, l, gui_.theme.text, gui_.font_small);
            }
            ly += 20;
        }
        gui_.end_scroll();
    } else if (toolbox_tab_ == 1) {
        int ay = body.top + 14;
        if (gui_.button("tb-depot-run", { body.left + 14, ay, body.left + 144, ay + 28 },
                        L"\u25b6 \u8bc6\u522b\u4ed3\u5e93 (Depot)", 1, !id.empty() && !busy)) {
            dispatch_tool("Depot", mj::Value::object(), "\u4ed3\u5e93\u8bc6\u522b");
        }
        if (gui_.button("tb-oper-run", { body.left + 154, ay, body.left + 290, ay + 28 },
                        L"\u25b6 \u8bc6\u522b\u5e72\u5458 (OperBox)", 1, !id.empty() && !busy)) {
            dispatch_tool("OperBox", mj::Value::object(), "\u5e72\u5458\u8bc6\u522b");
        }
        if (gui_.button("tb-userdata-exp", { body.left + 300, ay, body.left + 404, ay + 28 },
                        L"\u5bfc\u51fa JSON", 0, !id.empty())) {
            std::string p = util::data_sub("state") + "\\export_" + id + "_userdata.json";
            if (util::write_file(p, mj::Value::dump_pretty(exec_data))) {
                set_notice("\u5df2\u5bfc\u51fa\u81f3 " + p);
            } else {
                set_notice("\u5bfc\u51fa\u5931\u8d25");
            }
        }
        int dhit = gui_.option_strip("tb-data-sub", { body.right - 168, ay, body.right - 14, ay + 28 },
                                     { L"\u4ed3\u5e93", L"\u5e72\u5458 Box" }, tb_depot_sub_);
        if (dhit >= 0) tb_depot_sub_ = dhit;

        RECT res_r{ body.left + 14, ay + 38, body.right - 14, body.bottom - 14 };
        gui_.round_rect(res_r, gui_.theme.card_bg_soft, gui_.theme.border, 4);
        const char* dk = (tb_depot_sub_ == 0) ? "depot" : "oper_box";
        std::vector<std::wstring> lines;
        if (auto* d = exec_data.find(dk); d && d->is_object()) {
            if (tb_depot_sub_ == 0) {
                if (auto* dd = d->find("details"); dd && dd->is_object()) {
                    for (auto& kv : dd->members()) {
                        std::string val = mj::Value::dump(kv.second);
                        if (val.size() > 512) val = val.substr(0, 512) + "...";
                        lines.push_back(gui::widen(kv.first + ": " + val));
                    }
                } else if (!d->members().empty() && d->find("details") == nullptr) {
                    // 兼容直接存内层 details 的旧数据形态。
                    for (auto& kv : d->members()) {
                        std::string val = mj::Value::dump(kv.second);
                        if (val.size() > 512) val = val.substr(0, 512) + "...";
                        lines.push_back(gui::widen(kv.first + ": " + val));
                    }
                }
            } else {
                // OperBoxInfo 回调把识别结果放在 details 里（all_opers 只有基础字段，
                // 拥有干员的精英/等级/潜能在 details.own_opers）；兼容旧的内层直存形态。
                const mj::Value* inner = d;
                if (auto* dd = d->find("details"); dd && dd->is_object()) inner = dd;
                const mj::Value* ops = inner->find("all_opers");
                if (!ops) ops = d->find("all_opers");
                if (ops && ops->is_array()) {
                    std::map<std::string, const mj::Value*> own_by_id;
                    if (auto* own = inner->find("own_opers"); own && own->is_array()) {
                        for (const auto& op : own->items()) {
                            std::string oid = op.get_str("id", "");
                            if (!oid.empty() && !own_by_id.count(oid)) own_by_id[oid] = &op;
                        }
                    }
                    lines.push_back(L"已识别干员总数：" + std::to_wstring(ops->items().size()));
                    for (const auto& op : ops->items()) {
                        std::string id = op.get_str("id", "");
                        std::string nm = op.get_str("name", id);
                        bool own = op.get_bool("own", false);
                        const mj::Value* detail = &op;
                        if (own) {
                            auto it = own_by_id.find(id);
                            if (it != own_by_id.end()) detail = it->second;
                        }
                        if (own && !nm.empty() && nm == id) nm = detail->get_str("name", nm);
                        if (own) {
                            int el = (int)detail->get_int("elite", op.get_int("elite", 0));
                            int lv = (int)detail->get_int("level", op.get_int("level", 1));
                            int pot = (int)detail->get_int("potential", op.get_int("potential", 0));
                            lines.push_back(gui::widen(nm + "  E" + std::to_string(el) + " Lv."
                                + std::to_string(lv) + " P" + std::to_string(pot)));
                        } else {
                            lines.push_back(gui::widen(nm + "  (未拥有)"));
                        }
                    }
                }
            }
            if (lines.empty()) {
                // 兜底只显示有界摘要，绝不把整段识别 JSON 塞进单行。
                std::string dump = mj::Value::dump_pretty(*d);
                if (dump.size() > 1024) dump = dump.substr(0, 1024) + "...";
                lines.push_back(gui::widen(dump));
            }
        }
        if (lines.empty()) {
            lines.push_back(L"\u6682\u65e0\u8bc6\u522b\u6570\u636e\u3002\u8bf7\u70b9\u51fb\u4e0a\u65b9\u6309\u94ae\u6267\u884c\u4ed3\u5e93\u6216\u5e72\u5458\u8bc6\u522b\u3002");
        }
        gui_.begin_scroll({ res_r.left + 8, res_r.top + 8, res_r.right - 8, res_r.bottom - 8 },
                          (int)lines.size() * 20 + 16, scroll_["tb-depot"]);
        int ly = res_r.top + 10 - (int)scroll_["tb-depot"];
        for (const auto& l : lines) {
            if (ly + 20 >= res_r.top && ly <= res_r.bottom) {
                gui_.text_clipped({ res_r.left + 12, ly, res_r.right - 18, ly + 18 }, l, gui_.theme.text, gui_.font_small);
            }
            ly += 20;
        }
        gui_.end_scroll();
    } else if (toolbox_tab_ == 2) {
        int y0 = body.top + 14;
        int lx = body.left + 18, rx2 = body.left + 130, rr = body.right - 18;
        gui_.text(lx, y0 + 4, L"\u6f14\u7b97\u4e3b\u9898", gui_.theme.dim, gui_.font_small);
        int th = gui_.option_strip("tb-ra-theme", { rx2, y0, rx2 + 260, y0 + 26 },
                                   { L"\u6c99\u6d32\u9057\u95fb (Tales)", L"\u6c99\u4e2d\u4e4b\u706b (Fire)" }, tb_ra_theme_);
        if (th >= 0) tb_ra_theme_ = th;
        y0 += 36;

        gui_.text(lx, y0 + 4, L"\u8fd0\u884c\u6a21\u5f0f", gui_.theme.dim, gui_.font_small);
        int md = gui_.option_strip("tb-ra-mode", { rx2, y0, rx2 + 260, y0 + 26 },
                                   { L"\u5237\u7e41\u8363(\u65e0\u5b58\u6863)", L"\u5237\u7e41\u8363(\u8bfb\u6863)" }, tb_ra_mode_);
        if (md >= 0) tb_ra_mode_ = md;
        y0 += 36;

        gui_.text(lx, y0 + 4, L"\u5236\u4f5c\u5de5\u5177", gui_.theme.dim, gui_.font_small);
        gui_.text_input("tb-ra-tools", { rx2, y0, rr, y0 + 26 }, tb_ra_tools_, L"\u5206\u53f7\u5206\u9694\uff0c\u7559\u7a7a\u4e0d\u5236\u4f5c");
        y0 += 36;

        gui_.text(lx, y0 + 4, L"\u5236\u4f5c\u8f6e\u6570", gui_.theme.dim, gui_.font_small);
        gui_.number_input("tb-ra-batch", { rx2, y0, rx2 + 120, y0 + 26 }, L"", tb_ra_batches_, 1, 1, 999);
        int ih = gui_.option_strip("tb-ra-inc", { rx2 + 132, y0, rr, y0 + 26 },
                                   { L"\u6309\u70b9\u51fb\u6b21\u6570", L"\u6309\u5929\u6570\u589e\u91cf" }, tb_ra_inc_);
        if (ih >= 0) tb_ra_inc_ = ih;
        y0 += 36;

        CheckState cs = tb_ra_clear_store_ ? CheckState::On : CheckState::Off;
        if (gui_.checkbox3("tb-ra-clr", { rx2, y0, rx2 + 220, y0 + 24 }, L"\u81ea\u52a8\u6e05\u7406\u5546\u5e97", cs)) {
            tb_ra_clear_store_ = (cs == CheckState::On);
        }
        y0 += 40;

        if (!busy) {
            if (gui_.button("tb-ra-start", { lx, y0, lx + 140, y0 + 32 }, L"\u25b6 \u5f00\u59cb\u751f\u606f\u6f14\u7b97", 1, !id.empty())) {
                mj::Value p = mj::Value::object();
                p.set("theme", (int64_t)tb_ra_theme_);
                p.set("mode", (int64_t)tb_ra_mode_);
                p.set("tools_to_craft", tb_ra_tools_);
                p.set("num_craft_batches", (int64_t)tb_ra_batches_);
                p.set("increment_mode", (int64_t)tb_ra_inc_);
                p.set("clear_store", tb_ra_clear_store_);
                dispatch_tool("Reclamation", p, "\u751f\u606f\u6f14\u7b97");
            }
        } else {
            if (gui_.button("tb-ra-stop", { lx, y0, lx + 110, y0 + 32 }, L"\u23f9 \u505c\u6b62", 2)) {
                post_action([this, id] { hub_->request_stop_executor(id); }, "\u505c\u6b62");
            }
        }
    } else if (toolbox_tab_ == 3) {
        // 牛杂（对齐 MAA GUI Toolbox → 牛杂 / MiniGame）
        ExecutorEntry mg_ee;
        CoreInfo mg_core;
        if (!id.empty() && hub_->get_executor(id, mg_ee) && hub_->cores().get(mg_ee.core_id, mg_core)) {}
        const std::string mg_core_ver = mg_core.version;
        const std::string mg_core_path = mg_core.path;
        const std::string mg_server = stage_server(id);
        bool mg_pc_connect = true;
        if (auto* cn = mg_ee.config.find("connect"); cn && cn->is_object()) {
            mg_pc_connect = cn->get_str("mode", "win32") == "win32";
        } else if (mg_ee.config.has("connect_mode")) {
            mg_pc_connect = mg_ee.config.get_str("connect_mode", "win32") == "win32";
        }
        std::vector<MiniGameItem> items = collect_minigame_items(mg_server, mg_core_ver);
        bool sel_ok = false;
        for (auto& it : items) if (it.value == tb_mg_selected_) { sel_ok = true; break; }
        if (!sel_ok && !items.empty()) tb_mg_selected_ = items[0].value;
        const MiniGameItem* sel = nullptr;
        for (auto& it : items) if (it.value == tb_mg_selected_) { sel = &it; break; }
        const std::string sel_val = sel ? sel->value : tb_mg_selected_;
        // 切换条目时中列内容高度/滚动位置都变了：清掉上一条目的缓存与滚动偏移
        if (tb_mg_mid_for_ != sel_val) {
            tb_mg_mid_for_ = sel_val;
            scroll_["tb-mg-mid"] = 0;
            content_h_["tb-mg-mid"] = 0;
        }
        const bool is_pixelpaint = (sel_val == "MiniGame@PixelPaint@Begin" || sel_val == "MiniGame@PixelPaint");

        auto mg_log = [&](const std::string& text, const char* cat = "info") {
            push_ui_log(id, text, cat);
            set_notice(text);
        };

        // ---- 像素画：转换/预览/加载 ----
        auto pp_reconvert = [&]() {
            if (!pp_has_source_) return;
            pp_result_ = pixel_paint::convert(pp_prepared_, pp_opts_);
            pp_has_result_ = pp_result_.ok && !pp_result_.groups.empty();
            if (pp_result_.ok) {
                auto bgra = pixel_paint::render_preview(pp_result_);
                if (pp_preview_bmp_) DeleteObject(pp_preview_bmp_);
                pp_preview_bmp_ = pixel_paint::create_hbitmap(bgra, pixel_paint::kPreviewPx, pixel_paint::kPreviewPx);
                pp_status_ = util::wide_to_utf8(mg_fmt(mg_l10n_get("Toolbox.MiniGame.PixelPaint.ReadyStatus"),
                    { std::to_wstring(pp_result_.painted_cells), std::to_wstring(pp_result_.groups.size()) }));
            } else {
                if (pp_preview_bmp_) { DeleteObject(pp_preview_bmp_); pp_preview_bmp_ = nullptr; }
                pp_status_ = util::wide_to_utf8(mg_l10n_get("Toolbox.MiniGame.PixelPaint.ConvertFailed"));
            }
        };
        auto pp_load_image = [&](const pixel_paint::Image& img) {
            pp_source_ = img;
            pp_prepared_ = pixel_paint::prepare(pp_source_, true);
            pp_has_source_ = pp_prepared_.valid;
            pp_opts_.view_x = 0; pp_opts_.view_y = 0; pp_opts_.view_w = 1; pp_opts_.view_h = 1;
            if (pp_has_source_) {
                pp_reconvert();
            } else {
                pp_has_result_ = false;
                if (pp_preview_bmp_) { DeleteObject(pp_preview_bmp_); pp_preview_bmp_ = nullptr; }
                pp_status_ = util::wide_to_utf8(mg_l10n_get("Toolbox.MiniGame.PixelPaint.LoadFailed"));
            }
        };
        if (is_pixelpaint && !busy && (GetKeyState(VK_CONTROL) & 0x8000) && gui_.input().vk == 'V') {
            pp_pending_clipboard_ = true;
        }
        if (pp_pending_clipboard_) {
            pp_pending_clipboard_ = false;
            pixel_paint::Image img;
            std::string file;
            std::wstring text;
            int kind = 0;
            if (read_clipboard_for_pixel_paint(hwnd_, img, file, text, kind)) {
                if (kind == 1 && img.valid()) {
                    pp_load_image(img);
                } else if (kind == 2 && !file.empty()) {
                    pp_pending_path_ = file;
                } else if (kind == 3 && !text.empty()) {
                    size_t a = text.find_first_not_of(L" \t\r\n");
                    if (a != std::wstring::npos) {
                        text = text.substr(a);
                        pp_load_image(pixel_paint::render_text_to_image(text));
                    }
                }
            } else {
                pp_status_ = util::wide_to_utf8(mg_l10n_get("Toolbox.MiniGame.PixelPaint.LoadFailed"));
            }
        }
        if (!pp_pending_path_.empty()) {
            std::string p = pp_pending_path_;
            pp_pending_path_.clear();
            pixel_paint::Image img;
            if (pixel_paint::load_image_file(p, img)) {
                pp_load_image(img);
            } else {
                pp_status_ = util::wide_to_utf8(mg_l10n_get("Toolbox.MiniGame.PixelPaint.LoadFailed"));
                mg_log("图片加载失败", "warning");
            }
        }

        // ---- 三列布局：左列分组列表 + 中列选项 + 右列官方共享日志 ----
        int body_w = body.right - body.left;
        int y0 = body.top + 10;
        int left_w = 210;
        if (left_w > body_w / 2) left_w = body_w / 2;
        RECT list_card{ body.left + 10, y0, body.left + 10 + left_w, body.bottom - 68 };
        gui_.round_rect(list_card, gui_.theme.card_bg_soft, gui_.theme.border, 4);
        RECT list_r{ list_card.left + 4, list_card.top + 4, list_card.right - 4, list_card.bottom - 4 };

        struct MgRow { bool header; std::wstring text; int idx; };
        std::vector<MgRow> rows;
        std::vector<std::wstring> cats;
        for (auto& it : items)
            if (std::find(cats.begin(), cats.end(), it.category) == cats.end()) cats.push_back(it.category);
        auto cat_rank = [](const std::wstring& c) {
            return c == L"当期活动" ? 0 : c == L"常驻活动" ? 1 : c == L"常驻功能" ? 2 : 3;
        };
        std::stable_sort(cats.begin(), cats.end(), [&](const std::wstring& a, const std::wstring& b) {
            return cat_rank(a) < cat_rank(b);
        });
        for (auto& c : cats) {
            rows.push_back({ true, c, -1 });
            for (size_t i = 0; i < items.size(); ++i)
                if (items[i].category == c) rows.push_back({ false, items[i].display, (int)i });
        }
        const int rh = 26, hh = 24;
        int total_h = 8;
        for (auto& r : rows) total_h += r.header ? hh : rh;
        gui_.begin_scroll(list_r, total_h, scroll_["tb-mg-list"]);
        int ry = list_r.top - (int)scroll_["tb-mg-list"];
        for (auto& r : rows) {
            int h = r.header ? hh : rh;
            if (ry + h < list_r.top) { ry += h; continue; }
            if (ry > list_r.bottom) break;
            if (r.header) {
                gui_.fill({ list_r.left + 2, ry + 3, list_r.right - 10, ry + hh - 4 }, gui_.theme.row_alt);
                gui_.text_clipped({ list_r.left + 10, ry + 4, list_r.right - 14, ry + hh - 4 }, r.text,
                                  gui_.theme.dim, gui_.font_bold);
            } else {
                RECT ir{ list_r.left + 2, ry, list_r.right - 10, ry + rh - 2 };
                bool is_sel = items[(size_t)r.idx].value == tb_mg_selected_;
                bool hov = gui_.hovered(ir);
                if (is_sel) gui_.round_rect(ir, gui_.theme.primary_light, gui_.theme.primary, 3);
                else if (hov) gui_.round_rect(ir, gui_.theme.hover, gui_.theme.hover, 3);
                gui_.text_clipped({ ir.left + 8, ir.top + 4, ir.right - 6, ir.bottom - 2 }, r.text,
                                  is_sel ? gui_.theme.accent_text : gui_.theme.text, gui_.font_small);
                if (hov && gui_.input().pressed) tb_mg_selected_ = items[(size_t)r.idx].value;
            }
            ry += h;
        }
        gui_.end_scroll();

        // 左下：Link Start! / 停止
        {
            int bw = (std::min)(100, left_w - 16);
            RECT sb{ list_card.left + (left_w - bw) / 2, body.bottom - 58, list_card.left + (left_w + bw) / 2, body.bottom - 8 };
            if (busy) {
                if (gui_.button("tb-mg-stop", sb, L"停止", 2)) {
                    mg_log("正在停止……");
                    post_action([this, id] { hub_->request_stop_executor(id); }, "停止");
                }
            } else if (gui_.button("tb-mg-run", sb, L"Link Start!", 0, !id.empty())) {
                {
                    std::lock_guard<std::mutex> lk(log_mtx_);
                    log_history_[id].clear();
                    maa_log_cleared_ts_[id] = (int64_t)time(nullptr) - 1;
                    log_follow_tail_.insert(id);
                }
                const std::string val = sel_val;
                if (is_pixelpaint) {
                    if (!pp_has_result_ || pp_result_.groups.empty()) {
                        mg_log(util::wide_to_utf8(mg_l10n_get("Toolbox.MiniGame.PixelPaint.NeedImage")), "warning");
                    } else {
                        std::string js = pixel_paint::build_task_payload_json(pp_result_, pp_swipe_, pp_grid_delay_);
                        mj::Value p;
                        if (mj::try_parse(js, p)) {
                            int cells = 0;
                            for (auto& g : pp_result_.groups) cells += (int)g.points.size();
                            push_ui_log(id, util::wide_to_utf8(mg_fmt(
                                mg_l10n_get("Toolbox.MiniGame.PixelPaint.StartLog"),
                                { std::to_wstring(cells), std::to_wstring(pp_result_.groups.size()) })), "info");
                            dispatch_tool("Custom", p, "像素画");
                        }
                    }
                } else if (val == "Reclamation") {
                    mj::Value p = mj::Value::object();
                    const char* th = tb_mg_ra_theme_ == 0 ? "Fire" : tb_mg_ra_theme_ == 2 ? "RelaunchAnchor" : "Tales";
                    p.set("theme", std::string(th));
                    p.set("mode", (int64_t)tb_mg_ra_mode_);
                    p.set("increment_mode", (int64_t)tb_mg_ra_inc_);
                    p.set("num_craft_batches", (int64_t)tb_mg_ra_batches_);
                    auto terms = mg_split_semicolon(tb_mg_ra_tools_, false);
                    if (terms.empty()) {
                        terms.push_back(util::wide_to_utf8(
                            mg_l10n_get("Toolbox.MiniGame.Reclamation.ToolToCraft.Placeholder", L"荧光棒")));
                    }
                    mj::Value tools = mj::Value::array();
                    for (auto& t : terms) tools.push(t);
                    p.set("tools_to_craft", std::move(tools));
                    bool clear_store = tb_mg_ra_clear_store_ && tb_mg_ra_theme_ != 2;
                    p.set("clear_store", clear_store);
                    dispatch_tool("Reclamation", p, "生息演算");
                } else if (val == "StrongholdProtocol@Farm@Begin") {
                    mj::Value p = mj::Value::object();
                    if (tb_mg_sp_mode_ == 1) {
                        p.set("mode", std::string("score"));
                    } else {
                        p.set("mode", std::string("badge"));
                        p.set("theme", std::string(tb_mg_sp_season_ == 0 ? "Alliance" : "Regulation"));
                        p.set("target", (int64_t)(tb_mg_sp_target_ == 0 ? 3 : 6));
                        p.set("runs", (int64_t)tb_mg_sp_runs_);
                        p.set("attempts", (int64_t)0);
                    }
                    dispatch_tool("StrongholdProtocol", p, "卫戍协议");
                } else if (val == "MiniGame@SecretFront") {
                    static const char* kEnd[] = { "A", "B", "C", "D", "E" };
                    static const char* kEv[] = { "", "\xE6\x94\xAF\xE6\x8F\xB4\xE4\xBD\x9C\xE6\x88\x98\xE5\xB9\xB3\xE5\x8F\xB0",
                                                 "\xE6\xB8\xB8\xE4\xBE\xA0", "\xE8\xAF\xA1\xE5\xBD\xB1\xE8\xBF\xB7\xE8\xB8\xAA" };
                    int cur_ev = 0;
                    for (int i = 0; i < 4; ++i) if (tb_mg_secret_event_ == kEv[i]) cur_ev = i;
                    std::string tn = "MiniGame@SecretFront@Begin@Ending";
                    tn += kEnd[std::clamp(tb_mg_secret_ending_, 0, 4)];
                    if (cur_ev > 0) tn += "@" + std::string(kEv[cur_ev]);
                    mj::Value p = mj::Value::object();
                    mj::Value names = mj::Value::array();
                    names.push(tn);
                    p.set("task_names", std::move(names));
                    dispatch_tool("Custom", p, "隐秘战线");
                } else if (val == "MiniGame@AutoRaisePotential@Begin") {
                    mj::Value p = mj::Value::object();
                    mj::Value names = mj::Value::array();
                    names.push(val);
                    p.set("task_names", std::move(names));
                    if (tb_mg_use_normal_token_) {
                        mj::Value params = mj::Value::object();
                        mj::Value arp = mj::Value::object();
                        arp.set("use_normal_token", true);
                        params.set("auto_raise_potential", std::move(arp));
                        p.set("params", std::move(params));
                    }
                    dispatch_tool("Custom", p, "自动提升潜能");
                } else if (val == "SS@Store@Begin") {
                    std::vector<std::string> terms;
                    auto push_term = [&](const std::string& w) {
                        if (!w.empty() && std::find(terms.begin(), terms.end(), w) == terms.end())
                            terms.push_back(w);
                    };
                    if (tb_mg_shop_other_) {
                        for (auto& t : mg_split_semicolon(tb_mg_shop_blacklist_, true)) push_term(t);
                    }
                    const std::string srv = stage_catalog::normalize_server(mg_server);
                    std::vector<const wchar_t*> kw;
                    if (srv == "YoStarEN") kw = { L"Data Supplement Instrument", L"Data Supplement Stick", L"LMD", L"Furniture Part" };
                    else if (srv == "YoStarJP") kw = { L"データ補完マシン", L"データ補完チップ", L"龍門幣", L"家具" };
                    else if (srv == "YoStarKR") kw = { L"데이터 리더기", L"데이터 메모리", L"용문폐", L"가구 부품" };
                    else if (srv == "txwy") kw = { L"數據增補儀", L"數據增補條", L"龍門幣", L"傢俱" };
                    else kw = { L"数据增补仪", L"数据增补条", L"龙门币", L"家具" };
                    bool sel_flags[4] = { tb_mg_shop_instrument_, tb_mg_shop_stick_, tb_mg_shop_lmd_, tb_mg_shop_furniture_ };
                    for (int i = 0; i < 4; ++i)
                        if (sel_flags[i]) push_term(util::wide_to_utf8(kw[(size_t)i]));
                    mj::Value p = mj::Value::object();
                    mj::Value names = mj::Value::array();
                    names.push(val);
                    p.set("task_names", std::move(names));
                    if (!terms.empty()) {
                        mj::Value params = mj::Value::object();
                        mj::Value es = mj::Value::object();
                        mj::Value arr = mj::Value::array();
                        for (auto& t : terms) arr.push(t);
                        es.set("blacklist", std::move(arr));
                        params.set("event_shop", std::move(es));
                        p.set("params", std::move(params));
                    }
                    dispatch_tool("Custom", p, "活动商店");
                } else {
                    mj::Value p = mj::Value::object();
                    mj::Value names = mj::Value::array();
                    names.push(val);
                    p.set("task_names", std::move(names));
                    dispatch_tool("Custom", p, "小游戏");
                }
            }
        }

        // ---- 中列选项 ----
        int log_w = (body_w >= 700) ? 200 : 0;
        int mx = list_card.right + 14;
        int mid_w = body.right - mx - 12 - (log_w > 0 ? log_w + 12 : 0);
        if (mid_w < 190) mid_w = 190;
        RECT mid_r{ mx, y0, mx + mid_w, body.bottom - 10 };
        RECT log_r{ mid_r.right + 12, y0, body.right - 8, body.bottom - 10 };
        int& mh = content_h_["tb-mg-mid"];
        int mv = mid_r.bottom - mid_r.top;
        float& msy = scroll_["tb-mg-mid"];
        gui_.begin_scroll(mid_r, (std::max)(mh, mv), msy);
        int my0 = mid_r.top - (int)msy;
        int my = my0;
        int lx = mx;
        int rr = mx + mid_w - 10;

        auto draw_wrapped = [&](const std::wstring& text, COLORREF col, int max_lines = 60) {
            int used = 0;
            std::wstring cur;
            int lines = 0;
            const int maxw = (std::max)(60, rr - lx);
            // 超出可视区底边的行不画（避免只露半行字），但仍继续累计 my 让滚动高度保持完整
            auto emit = [&](const std::wstring& s) {
                if (s.empty()) return;
                if (my + 18 <= mid_r.bottom)
                    gui_.text_clipped({ lx, my, rr, my + 18 }, s, col, gui_.font_small);
            };
            for (wchar_t ch : text) {
                if (ch == L'\n') {
                    emit(cur);
                    cur.clear(); used = 0; my += 20;
                    if (++lines >= max_lines) return;
                    continue;
                }
                int cw = gui_.text_size(std::wstring(1, ch), gui_.font_small).cx;
                if (used + cw > maxw && !cur.empty()) {
                    emit(cur);
                    cur.clear(); used = 0; my += 20;
                    if (++lines >= max_lines) return;
                }
                cur += ch;
                used += cw;
            }
            if (!cur.empty()) {
                emit(cur);
                my += 20;
            }
        };
        auto label_row = [&](const std::wstring& t) {
            if (my + 18 <= mid_r.bottom)
                gui_.text_clipped({ lx, my, rr, my + 18 }, t, gui_.theme.dim, gui_.font_small);
            my += 20;
        };
        auto chk_row = [&](const char* cid, const std::wstring& label, bool& val) {
            CheckState st = val ? CheckState::On : CheckState::Off;
            bool changed = gui_.checkbox3(cid, { lx, my, rr, my + 22 }, label, st);
            if (changed && !busy) val = (st == CheckState::On);
            my += 26;
        };

        std::wstring tip_text;
        if (sel) {
            gui_.text_clipped({ lx, my, rr, my + 22 }, sel->display, gui_.theme.text, gui_.font_bold);
            my += 30;

            if (sel_val == "MiniGame@SecretFront") {
                label_row(mg_l10n_get("Toolbox.MiniGame.SecretFront.Ending"));
                int en = gui_.option_strip("tb-mg-sf-end", { lx, my, rr, my + 26 },
                                           { L"A", L"B", L"C", L"D", L"E" }, tb_mg_secret_ending_);
                if (en >= 0 && !busy) tb_mg_secret_ending_ = en;
                my += 34;
                label_row(mg_l10n_get("Toolbox.MiniGame.SecretFront.Event"));
                std::wstring none = L"不选";
                std::wstring e1 = mg_l10n_get("Toolbox.MiniGame.SecretFront.Event1");
                std::wstring e2 = mg_l10n_get("Toolbox.MiniGame.SecretFront.Event2");
                std::wstring e3 = mg_l10n_get("Toolbox.MiniGame.SecretFront.Event3");
                static const char* kEvNames[] = { "",
                    "\xE6\x94\xAF\xE6\x8F\xB4\xE4\xBD\x9C\xE6\x88\x98\xE5\xB9\xB3\xE5\x8F\xB0",
                    "\xE6\xB8\xB8\xE4\xBE\xA0", "\xE8\xAF\xA1\xE5\xBD\xB1\xE8\xBF\xB7\xE8\xB8\xAA" };
                std::wstring cur_w = gui::widen(tb_mg_secret_event_);
                int cur = 0;
                if (!cur_w.empty() && cur_w == e1) cur = 1;
                else if (!cur_w.empty() && cur_w == e2) cur = 2;
                else if (!cur_w.empty() && cur_w == e3) cur = 3;
                else if (tb_mg_secret_event_ == kEvNames[1]) cur = 1;
                else if (tb_mg_secret_event_ == kEvNames[2]) cur = 2;
                else if (tb_mg_secret_event_ == kEvNames[3]) cur = 3;
                int ev = gui_.option_strip("tb-mg-sf-ev", { lx, my, rr, my + 26 }, { none, e1, e2, e3 }, cur);
                if (ev >= 0 && !busy) tb_mg_secret_event_ = kEvNames[ev];
                my += 34;
            } else if (sel_val == "Reclamation") {
                label_row(mg_l10n_get("Toolbox.MiniGame.Reclamation.Theme"));
                std::vector<std::wstring> themes = {
                    mg_l10n_get("Toolbox.MiniGame.Reclamation.Theme.Fire") + L" (" + mg_l10n_get("Toolbox.MiniGame.Reclamation.ClosedStage") + L")",
                    mg_l10n_get("Toolbox.MiniGame.Reclamation.Theme.Tales"),
                    mg_l10n_get("Toolbox.MiniGame.Reclamation.Theme.RelaunchAnchor")
                };
                static const std::vector<int> closed_theme{0};   // 沙中之火（活动未开放）不可选
                int th = gui_.option_strip("tb-mg-ra-theme", { lx, my, rr, my + 3 * 26 }, themes,
                                           tb_mg_ra_theme_, true, false, &closed_theme);
                if (th >= 0 && !busy && th != tb_mg_ra_theme_) {
                    tb_mg_ra_theme_ = th;
                    if (th == 2) {
                        if (tb_mg_ra_mode_ != 16 && tb_mg_ra_mode_ != 32 && tb_mg_ra_mode_ != 48)
                            tb_mg_ra_mode_ = 16;
                        tb_mg_ra_clear_store_ = false;
                    } else if (th == 1) {
                        if (tb_mg_ra_mode_ != 0 && tb_mg_ra_mode_ != 1) tb_mg_ra_mode_ = 0;
                    }
                }
                my += 3 * 26 + 8;
                if (tb_mg_ra_theme_ != 0) {
                    label_row(mg_l10n_get("Toolbox.MiniGame.Reclamation.Mode"));
                    std::vector<std::wstring> modes;
                    std::vector<int> mode_vals;
                    if (tb_mg_ra_theme_ == 1) {
                        modes = { mg_l10n_get("Toolbox.MiniGame.Reclamation.Mode.ProsperityNoSave"),
                                  mg_l10n_get("Toolbox.MiniGame.Reclamation.Mode.ProsperityInSave") };
                        mode_vals = { 0, 1 };
                    } else {
                        modes = { mg_l10n_get("Toolbox.MiniGame.Reclamation.Mode.RA1"),
                                  mg_l10n_get("Toolbox.MiniGame.Reclamation.Mode.RA4"),
                                  mg_l10n_get("Toolbox.MiniGame.Reclamation.Mode.RA15") };
                        mode_vals = { 16, 48, 32 };
                    }
                    int cur_mi = 0;
                    for (size_t i = 0; i < mode_vals.size(); ++i)
                        if (mode_vals[i] == tb_mg_ra_mode_) cur_mi = (int)i;
                    int ht = (int)modes.size() * 26;
                    int md = gui_.option_strip("tb-mg-ra-mode", { lx, my, rr, my + ht }, modes, cur_mi, true);
                    if (md >= 0 && md < (int)mode_vals.size() && !busy) tb_mg_ra_mode_ = mode_vals[(size_t)md];
                    my += ht + 8;
                }
                if (tb_mg_ra_theme_ == 1 && tb_mg_ra_mode_ == 1) {
                    label_row(mg_l10n_get("Toolbox.MiniGame.Reclamation.ToolToCraft.Tip"));
                    std::wstring ph = mg_l10n_get("Toolbox.MiniGame.Reclamation.ToolToCraft.Placeholder");
                    std::string before = tb_mg_ra_tools_;
                    gui_.text_input("tb-mg-ra-tools", { lx, my, rr, my + 26 }, tb_mg_ra_tools_, ph.c_str());
                    if (tb_mg_ra_tools_ != before && !busy) {
                        std::string s = tb_mg_ra_tools_;
                        const std::string fw = "\xEF\xBC\x9B";
                        size_t p = 0;
                        while ((p = s.find(fw, p)) != std::string::npos) { s.replace(p, fw.size(), ";"); ++p; }
                        while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
                        tb_mg_ra_tools_ = s;
                    }
                    my += 34;
                    label_row(mg_l10n_get("Toolbox.MiniGame.Reclamation.IncrementMode"));
                    int ih = gui_.option_strip("tb-mg-ra-inc", { lx, my, rr, my + 26 },
                                               { mg_l10n_get("Toolbox.MiniGame.Reclamation.IncrementMode.Click"),
                                                 mg_l10n_get("Toolbox.MiniGame.Reclamation.IncrementMode.Hold") },
                                               tb_mg_ra_inc_);
                    if (ih >= 0 && !busy) tb_mg_ra_inc_ = ih;
                    my += 34;
                    gui_.number_input("tb-mg-ra-batch", { lx, my, rr, my + 26 },
                                      mg_l10n_get("Toolbox.MiniGame.Reclamation.MaxCraftCountPerRound"),
                                      tb_mg_ra_batches_, 1, 0, 999999);
                    my += 34;
                } else if (tb_mg_ra_theme_ == 1 && tb_mg_ra_mode_ == 0) {
                    chk_row("tb-mg-ra-clr", mg_l10n_get("Toolbox.MiniGame.Reclamation.ClearStore"),
                            tb_mg_ra_clear_store_);
                }
                if (tb_mg_ra_theme_ == 0) {
                    tip_text = mg_l10n_get("Toolbox.MiniGame.Reclamation.Fire.Tip");
                } else if (tb_mg_ra_theme_ == 2) {
                    if (tb_mg_ra_mode_ == 16) tip_text = mg_l10n_get("Toolbox.MiniGame.Reclamation.RelaunchAnchor.RA1");
                    else if (tb_mg_ra_mode_ == 48) tip_text = mg_l10n_get("Toolbox.MiniGame.Reclamation.RelaunchAnchor.RA4");
                    else tip_text = mg_l10n_get("Toolbox.MiniGame.Reclamation.RelaunchAnchor.RA15");
                } else {
                    tip_text = mg_l10n_get(tb_mg_ra_mode_ == 1 ? "Toolbox.MiniGame.Reclamation.TalesInSave.Tip"
                                                              : "Toolbox.MiniGame.Reclamation.TalesNoSave.Tip");
                }
            } else if (sel_val == "StrongholdProtocol@Farm@Begin") {
                bool badge = tb_mg_sp_mode_ == 0;
                if (badge) {
                    label_row(mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.Theme"));
                    std::wstring al = mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.Theme.Alliance")
                                    + L" (" + mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.ClosedTheme") + L")";
                    std::wstring rg = mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.Theme.Regulation");
                    static const std::vector<int> closed_season{0};   // 盟约（活动未开放）不可选
                    int se = gui_.option_strip("tb-mg-sp-season", { lx, my, rr, my + 26 }, { al, rg },
                                               tb_mg_sp_season_, false, false, &closed_season);
                    if (se >= 0 && !busy) tb_mg_sp_season_ = se;
                    my += 34;
                }
                if (tb_mg_sp_season_ != 0) {
                    label_row(mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.Mode"));
                    int mo = gui_.option_strip("tb-mg-sp-mode", { lx, my, rr, my + 26 },
                                               { mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.Mode.Badge"),
                                                 mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.Mode.Score") },
                                               tb_mg_sp_mode_);
                    if (mo >= 0 && !busy) tb_mg_sp_mode_ = mo;
                    my += 34;
                }
                if (badge && tb_mg_sp_season_ == 1) {
                    label_row(mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.Target"));
                    int tg = gui_.option_strip("tb-mg-sp-target", { lx, my, rr, my + 26 },
                                               { mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.Target.Gold"),
                                                 mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.Target.Color") },
                                               tb_mg_sp_target_);
                    if (tg >= 0 && !busy) tb_mg_sp_target_ = tg;
                    my += 34;
                    gui_.number_input("tb-mg-sp-runs", { lx, my, rr, my + 26 },
                                      mg_l10n_get("Toolbox.MiniGame.StrongholdProtocol.Runs"),
                                      tb_mg_sp_runs_, 1, 1, 999);
                    my += 34;
                }
                tip_text = mg_stronghold_tip(mg_core_path, tb_mg_sp_season_, tb_mg_sp_mode_, mg_pc_connect);
            } else if (sel_val == "MiniGame@AutoRaisePotential@Begin") {
                chk_row("tb-mg-tok", mg_l10n_get("Toolbox.MiniGame.AutoRaisePotential.UseNormalToken"),
                        tb_mg_use_normal_token_);
            } else if (sel_val == "SS@Store@Begin") {
                draw_wrapped(mg_l10n_get("Toolbox.MiniGame.EventShop.Blacklist.Tip"), gui_.theme.dim, 4);
                auto shop_chk = [&](const char* cid, const char* key, const wchar_t* label, bool& flag, int col) {
                    RECT cr{ lx + col * (mid_w / 2), my, lx + col * (mid_w / 2) + mid_w / 2 - 6, my + 22 };
                    CheckState st = flag ? CheckState::On : CheckState::Off;
                    bool changed = gui_.checkbox3(cid, cr, label, st);
                    if (changed && !busy) flag = (st == CheckState::On);
                    (void)key;
                };
                shop_chk("tb-mg-sh-1", "inst", mg_l10n_get("Toolbox.MiniGame.EventShop.DataSupplementInstrument").c_str(), tb_mg_shop_instrument_, 0);
                shop_chk("tb-mg-sh-2", "stick", mg_l10n_get("Toolbox.MiniGame.EventShop.DataSupplementStick").c_str(), tb_mg_shop_stick_, 1);
                my += 26;
                shop_chk("tb-mg-sh-3", "lmd", mg_l10n_get("Toolbox.MiniGame.EventShop.Lmd").c_str(), tb_mg_shop_lmd_, 0);
                shop_chk("tb-mg-sh-4", "furn", mg_l10n_get("Toolbox.MiniGame.EventShop.FurniturePart").c_str(), tb_mg_shop_furniture_, 1);
                my += 26;
                chk_row("tb-mg-sh-5", mg_l10n_get("Toolbox.MiniGame.EventShop.Other"), tb_mg_shop_other_);
                if (tb_mg_shop_other_) {
                    gui_.text(lx, my + 4, L"黑名单", gui_.theme.dim, gui_.font_small);
                    std::string before = tb_mg_shop_blacklist_;
                    gui_.text_input("tb-mg-bl", { lx + 52, my, rr, my + 24 }, tb_mg_shop_blacklist_,
                                    L"子串即可 分号分隔");
                    if (tb_mg_shop_blacklist_ != before && !busy) {
                        std::string s = tb_mg_shop_blacklist_;
                        const std::string fw = "\xEF\xBC\x9B";
                        size_t p = 0;
                        while ((p = s.find(fw, p)) != std::string::npos) { s.replace(p, fw.size(), ";"); ++p; }
                        while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
                        tb_mg_shop_blacklist_ = s;
                    }
                    my += 30;
                }
            } else if (sel_val == "MiniGame@MaterialSynthesis@Begin") {
                std::wstring dv = mg_l10n_get("Toolbox.MiniGame.MaterialSynthesis.DemoVideo");
                SIZE sz = gui_.text_size(dv, gui_.font_small);
                RECT lr{ lx, my, lx + sz.cx + 4, my + 20 };
                bool hov = gui_.hovered(lr);
                gui_.text(lx, my + 2, dv, hov ? gui_.theme.primary : gui_.theme.accent_text, gui_.font_small);
                if (hov && gui_.input().pressed && !busy) {
                    HMODULE hm = GetModuleHandleW(nullptr);
                    HRSRC rs = FindResourceW(hm, MAKEINTRESOURCEW(1001), MAKEINTRESOURCEW(10));
                    bool opened = false;
                    if (rs) {
                        DWORD sz2 = SizeofResource(hm, rs);
                        HGLOBAL hg = LoadResource(hm, rs);
                        const void* ptr = hg ? LockResource(hg) : nullptr;
                        std::string dst = util::runtime_dir() + "\\MaterialSynthesis.mp4";
                        bool ok = false;
                        if (ptr && sz2 > 0) {
                            WIN32_FILE_ATTRIBUTE_DATA fad{};
                            if (GetFileAttributesExW(util::utf8_to_wide(dst).c_str(), GetFileExInfoStandard, &fad)
                                && (DWORD)fad.nFileSizeLow == sz2) ok = true;
                            else ok = util::write_file(dst, std::string((const char*)ptr, sz2));
                        }
                        if (ok) { open_external_url(dst); opened = true; }
                    }
                    if (!opened) mg_log("演示视频不可用", "error");
                }
                my += 28;
            } else if (is_pixelpaint) {
                const int PP = pixel_paint::kPreviewPx;
                int pbox_x = lx + (rr - lx - (PP + 2)) / 2;
                RECT pbox{ pbox_x, my, pbox_x + PP + 2, my + PP + 2 };
                gui_.round_rect(pbox, gui_.theme.card_bg_soft, gui_.theme.border, 2);
                RECT pimg{ pbox.left + 1, pbox.top + 1, pbox.left + 1 + PP, pbox.top + 1 + PP };
                if (pp_has_result_ && pp_preview_bmp_) {
                    gui_.image(pimg, pp_preview_bmp_, PP, PP);
                } else {
                    gui_.push_clip(pimg);
                    std::wstring dh = mg_l10n_get("Toolbox.MiniGame.PixelPaint.DropHint");
                    std::wstring l1, l2;
                    size_t cut = dh.find(L'、');
                    if (cut != std::wstring::npos && cut + 1 < dh.size()) {
                        l1 = dh.substr(0, cut + 1);
                        l2 = dh.substr(cut + 1);
                    } else {
                        l1 = dh;
                    }
                    int tyy = pimg.top + (PP - (l2.empty() ? 16 : 36)) / 2;
                    if (!l1.empty()) {
                        SIZE s1 = gui_.text_size(l1, gui_.font_small);
                        gui_.text(pimg.left + (PP - s1.cx) / 2, tyy, l1, gui_.theme.faint, gui_.font_small);
                        tyy += 18;
                    }
                    if (!l2.empty()) {
                        SIZE s2 = gui_.text_size(l2, gui_.font_small);
                        gui_.text(pimg.left + (PP - s2.cx) / 2, tyy, l2, gui_.theme.faint, gui_.font_small);
                    }
                    gui_.pop_clip();
                }
                // 预览交互：滚轮缩放、左键拖动取景（对应官方 PixelPaintPreviewMouseWheel / MouseMove）
                if (pp_has_source_ && !busy) {
                    bool view_changed = false;
                    if (gui_.hovered(pimg) && gui_.input().wheel != 0) {
                        float factor = gui_.input().wheel > 0 ? 0.9f : 1.0f / 0.9f;
                        float cx = pp_opts_.view_x + pp_opts_.view_w * 0.5f;
                        float cy = pp_opts_.view_y + pp_opts_.view_h * 0.5f;
                        float nw = std::clamp(pp_opts_.view_w * factor, 0.05f, 1.0f);
                        float nh = std::clamp(pp_opts_.view_h * factor, 0.05f, 1.0f);
                        pp_opts_.view_x = std::clamp(cx - nw * 0.5f, 0.0f, 1.0f - nw);
                        pp_opts_.view_y = std::clamp(cy - nh * 0.5f, 0.0f, 1.0f - nh);
                        pp_opts_.view_w = nw;
                        pp_opts_.view_h = nh;
                        view_changed = true;
                    }
                    if (gui_.hovered(pimg) && gui_.input().pressed) {
                        pp_drag_active_ = true;
                        pp_drag_start_ = gui_.input().mouse;
                        pp_drag_orig_x_ = pp_opts_.view_x;
                        pp_drag_orig_y_ = pp_opts_.view_y;
                        pp_drag_orig_w_ = pp_opts_.view_w;
                        pp_drag_orig_h_ = pp_opts_.view_h;
                    }
                    if (pp_drag_active_) {
                        if (!gui_.input().down) {
                            pp_drag_active_ = false;
                        } else {
                            float dx = (float)(gui_.input().mouse.x - pp_drag_start_.x) / (float)PP;
                            float dy = (float)(gui_.input().mouse.y - pp_drag_start_.y) / (float)PP;
                            float nx = std::clamp(pp_drag_orig_x_ - dx * pp_drag_orig_w_, 0.0f, 1.0f - pp_drag_orig_w_);
                            float ny = std::clamp(pp_drag_orig_y_ - dy * pp_drag_orig_h_, 0.0f, 1.0f - pp_drag_orig_h_);
                            if (nx != pp_opts_.view_x || ny != pp_opts_.view_y) {
                                pp_opts_.view_x = nx;
                                pp_opts_.view_y = ny;
                                view_changed = true;
                            }
                        }
                    }
                    if (view_changed) pp_reconvert();
                }
                my += PP + 10;
                if (!pp_status_.empty()) {
                    std::wstring stw = gui::widen(pp_status_);
                    SIZE ss = gui_.text_size(stw, gui_.font_small);
                    gui_.text(lx + (rr - lx - ss.cx) / 2, my, stw, gui_.theme.dim, gui_.font_small);
                    my += 20;
                }
                int bw3 = (mid_w - 8) / 3;
                if (gui_.button("tb-mg-pp-pick", { lx, my, lx + bw3, my + 26 },
                                mg_l10n_get("Toolbox.MiniGame.PixelPaint.PickImage"), 0, !busy)) {
                    defer_ui([this] {
                        std::string p = browse_file_dialog(L"选择图片",
                            L"Image\0*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.gif\0All\0*.*\0");
                        if (!p.empty()) pp_pending_path_ = p;
                    });
                }
                if (gui_.button("tb-mg-pp-resetview", { lx + bw3 + 4, my, lx + 2 * bw3 + 4, my + 26 },
                                mg_l10n_get("Toolbox.MiniGame.PixelPaint.ResetView"), 0, !busy && pp_has_source_)) {
                    pp_opts_.view_x = 0; pp_opts_.view_y = 0; pp_opts_.view_w = 1; pp_opts_.view_h = 1;
                    pp_reconvert();
                }
                if (gui_.button("tb-mg-pp-resetparams", { lx + 2 * bw3 + 8, my, rr, my + 26 },
                                mg_l10n_get("Toolbox.MiniGame.PixelPaint.ResetParams"), 0, !busy)) {
                    pp_opts_ = pixel_paint::Options{};
                    pp_drag_active_ = false;
                    if (pp_has_source_) pp_reconvert();
                }
                my += 34;
                // 适配
                {
                    gui_.text(lx, my + 5, mg_l10n_get("Toolbox.MiniGame.PixelPaint.Fit"), gui_.theme.dim, gui_.font_small);
                    int fx = lx + 42;
                    int cur = pp_opts_.fit == "Contain" ? 1 : pp_opts_.fit == "Stretch" ? 2 : 0;
                    int fit = gui_.option_strip("tb-mg-pp-fit", { fx, my, rr, my + 26 },
                        { mg_l10n_get("Toolbox.MiniGame.PixelPaint.FitCrop"),
                          mg_l10n_get("Toolbox.MiniGame.PixelPaint.FitContain"),
                          mg_l10n_get("Toolbox.MiniGame.PixelPaint.FitStretch") }, cur);
                    if (fit >= 0 && !busy) {
                        const char* names[3] = { "Crop", "Contain", "Stretch" };
                        if (pp_opts_.fit != names[fit]) {
                            pp_opts_.fit = names[fit];
                            if (pp_has_source_) pp_reconvert();
                        }
                    }
                    my += 32;
                }
                // 抖动
                {
                    label_row(mg_l10n_get("Toolbox.MiniGame.PixelPaint.Dither"));
                    int cur = pp_opts_.dither == "None" ? 1
                            : pp_opts_.dither == "FloydSteinberg" ? 2
                            : pp_opts_.dither == "Atkinson" ? 3 : 0;
                    int dt = gui_.option_strip("tb-mg-pp-dither", { lx, my, rr, my + 26 },
                        { mg_l10n_get("Toolbox.MiniGame.PixelPaint.DitherIllustration"),
                          mg_l10n_get("Toolbox.MiniGame.PixelPaint.DitherNone"),
                          mg_l10n_get("Toolbox.MiniGame.PixelPaint.DitherFS"),
                          mg_l10n_get("Toolbox.MiniGame.PixelPaint.DitherAtkinson") }, cur);
                    if (dt >= 0 && !busy) {
                        static const char* names[4] = { "Illustration", "None", "FloydSteinberg", "Atkinson" };
                        if (pp_opts_.dither != names[dt]) {
                            pp_opts_.dither = names[dt];
                            if (pp_has_source_) pp_reconvert();
                        }
                    }
                    my += 32;
                }
                // 对比度 / 亮度 / 饱和度（官方为滑块，此处用数字输入等价控制）
                {
                    static std::string active_slider;
                    auto slider_row = [&](const char* sid, const std::wstring& label, int& val, int minv, int maxv) {
                        int lw = gui_.text_size(label, gui_.font_small).cx + 8;
                        gui_.text(lx, my + 4, label, gui_.theme.dim, gui_.font_small);
                        int tx1 = lx + lw, tx2 = rr - 40;
                        RECT track{ tx1, my + 10, tx2, my + 16 };
                        if (track.right > track.left + 10) {
                            gui_.round_rect(track, gui_.theme.border, gui_.theme.border, 3);
                            float frac = (float)(val - minv) / (float)(maxv - minv);
                            frac = std::clamp(frac, 0.0f, 1.0f);
                            int kx = track.left + (int)(frac * (float)(track.right - track.left));
                            RECT fillr{ track.left, track.top, kx, track.bottom };
                            if (kx > track.left + 1) gui_.round_rect(fillr, gui_.theme.primary, gui_.theme.primary, 3);
                            RECT knob{ kx - 6, my + 4, kx + 6, my + 22 };
                            gui_.round_rect(knob, gui_.theme.card_bg, gui_.theme.primary, 6);
                            if (!busy) {
                                RECT hit{ track.left - 6, my, track.right + 6, my + 26 };
                                if (gui_.hovered(hit) && gui_.input().pressed) active_slider = sid;
                                if (!gui_.input().down) active_slider.clear();
                                if (gui_.input().down && active_slider == sid) {
                                    int mxp = std::clamp((int)gui_.input().mouse.x, (int)track.left, (int)track.right);
                                    int nv = minv + (int)((float)(mxp - track.left) / (float)(track.right - track.left) * (float)(maxv - minv) + 0.5f);
                                    nv = std::clamp(nv, minv, maxv);
                                    if (nv != val) val = nv;
                                }
                            }
                            gui_.text(rr - 34, my + 4, std::to_wstring(val), gui_.theme.text, gui_.font_small);
                        }
                        my += 28;
                    };
                    int before_c = pp_opts_.contrast, before_b = pp_opts_.brightness, before_s = pp_opts_.saturation;
                    slider_row("contrast", mg_l10n_get("Toolbox.MiniGame.PixelPaint.Contrast"), pp_opts_.contrast, 50, 200);
                    slider_row("brightness", mg_l10n_get("Toolbox.MiniGame.PixelPaint.Brightness"), pp_opts_.brightness, 50, 200);
                    slider_row("saturation", mg_l10n_get("Toolbox.MiniGame.PixelPaint.Saturation"), pp_opts_.saturation, 0, 200);
                    if (!busy && pp_has_source_
                        && (pp_opts_.contrast != before_c || pp_opts_.brightness != before_b
                            || pp_opts_.saturation != before_s)) {
                        pp_reconvert();
                    }
                }
                {
                    bool before_white = pp_opts_.paint_white;
                    chk_row("tb-mg-pp-white", mg_l10n_get("Toolbox.MiniGame.PixelPaint.PaintWhite"), pp_opts_.paint_white);
                    if (!busy && pp_has_source_ && pp_opts_.paint_white != before_white) pp_reconvert();
                }
                {
                    CheckState st = pp_swipe_ ? CheckState::On : CheckState::Off;
                    bool changed = gui_.checkbox3("tb-mg-pp-swipe", { lx, my, rr, my + 22 },
                                                  mg_l10n_get("Toolbox.MiniGame.PixelPaint.Swipe"), st);
                    if (changed && !busy) pp_swipe_ = (st == CheckState::On);
                    my += 26;
                }
                gui_.number_input("tb-mg-pp-delay", { lx, my, rr, my + 24 },
                                  mg_l10n_get("Toolbox.MiniGame.PixelPaint.GridDelay"), pp_grid_delay_, 50, 0, 500);
                my += 32;
                tip_text = mg_l10n_get("Toolbox.MiniGame.PixelPaint.Tip");
            }

            if (tip_text.empty() && !sel->tip.empty() && sel_val != "Reclamation"
                && sel_val != "StrongholdProtocol@Farm@Begin") {
                tip_text = sel->tip;
            }
            if (!tip_text.empty()) {
                my += 6;
                draw_wrapped(tip_text, gui_.theme.dim);
            }
        }
        mh = my - my0 + 12;
        gui_.end_scroll();

        // 右列：官方共享日志
        if (log_w > 0) {
            draw_log_column(log_r, id, "maa");
        }
    } else {
        // 视频识别（原「小游戏 & 视频识别」中的视频识别，单独成页）
        int y0 = body.top + 14;
        int lx = body.left + 18, rr = body.right - 18;
        gui_.text(lx, y0 + 4, L"\u5f55\u5c4f\u89c6\u9891", gui_.theme.dim, gui_.font_small);
        gui_.text_input("tb-vid-path", { lx + 86, y0, rr - 72, y0 + 26 }, tb_video_path_,
                        L"\u9009\u62e9 .mp4 / .mkv \u6218\u6597\u89c6\u9891\u8fdb\u884c\u8bc6\u522b");
        if (gui_.button("tb-vid-pick", { rr - 66, y0, rr, y0 + 26 }, L"\u6d4f\u89c8", 0)) {
            defer_ui([this] {
                std::string p = browse_file_dialog(L"\u9009\u62e9\u6218\u6597\u89c6\u9891",
                                                   L"Video\0*.mp4;*.mkv;*.avi\0All Files\0*.*\0");
                if (!p.empty()) tb_video_path_ = p;
            });
        }
        y0 += 36;
        if (!busy) {
            if (gui_.button("tb-mg-run", { lx, y0, lx + 130, y0 + 32 }, L"\u25b6 \u5f00\u59cb\u6267\u884c", 1, !id.empty())) {
                if (tb_video_path_.empty()) {
                    set_notice("\u8bf7\u5148\u9009\u62e9\u89c6\u9891\u6587\u4ef6");
                } else {
                    mj::Value p = mj::Value::object();
                    p.set("filename", tb_video_path_);
                    dispatch_tool("VideoRecognition", p, "\u89c6\u9891\u8bc6\u522b");
                }
            }
        } else {
            if (gui_.button("tb-mg-stop", { lx, y0, lx + 110, y0 + 32 }, L"\u23f9 \u505c\u6b62", 2)) {
                post_action([this, id] { hub_->request_stop_executor(id); }, "\u505c\u6b62");
            }
        }
    }
}

// ================================================================ 定时计划（AutoHub 统一调度）
void AutoHubWindow::open_edit_schedule(const mj::Value* entry, const std::string& default_exec) {
    edit_sched_exec_ids_.clear();
    auto execs = hub_->executors();
    for (const auto& e : execs) edit_sched_exec_ids_.push_back(e.id);
    edit_sched_exec_idx_ = 0;

    edit_sched_exec_orphan_ = false;
    edit_sched_exec_touched_ = false;
    if (entry && entry->is_object()) {
        edit_sched_id_ = entry->get_str("id", "");
        std::string eid = entry->get_str("exec_id", "");
        bool exec_found = false;
        for (size_t i = 0; i < edit_sched_exec_ids_.size(); ++i) {
            if (edit_sched_exec_ids_[i] == eid) {
                edit_sched_exec_idx_ = (int)i;
                exec_found = true;
                break;
            }
        }
        edit_sched_exec_orphan_ = !eid.empty() && !exec_found;
        // 孤儿条目初始不指向任何执行器：否则下拉框默认停在第一项（本机为 MaaEnd），
        // 用户直接选这项时 ep == idx 被判成「没动过」，保存仍会被孤儿校验拦住。
        if (edit_sched_exec_orphan_) edit_sched_exec_idx_ = -1;
        edit_sched_enabled_ = entry->get_bool("enabled", true);
        edit_sched_agent_ = entry->get_bool("smart_agent", false);
        edit_sched_force_ = entry->get_bool("force_start", false);
        if (edit_sched_agent_) edit_sched_force_ = false;
        edit_sched_close_ = entry->get_bool("close_game_after", false);
        edit_sched_config_ = entry->get_str("config", "Default");
        edit_sched_source_ = entry->get_str("source", "");
        edit_sched_times_.clear();
        if (auto* ts = entry->find("times"); ts && ts->is_array()) {
            for (const auto& t : ts->items()) {
                if (!edit_sched_times_.empty()) edit_sched_times_ += ", ";
                edit_sched_times_ += t.as_string();
            }
        }
        if (edit_sched_times_.empty()) {
            int h = (int)entry->get_int("hour", 4), m = (int)entry->get_int("min", 0);
            char buf[8];
            snprintf(buf, sizeof(buf), "%02d:%02d", h < 0 ? 4 : h, m < 0 ? 0 : m);
            edit_sched_times_ = buf;
        }
        for (int i = 0; i < 7; ++i) edit_sched_wd_[i] = false;
        if (auto* wd = entry->find("weekdays"); wd && wd->is_array() && !wd->items().empty()) {
            for (const auto& d : wd->items()) {
                int v = (int)d.as_int(-1);
                if (v >= 0 && v < 7) edit_sched_wd_[v] = true;
            }
        } else {
            for (int i = 0; i < 7; ++i) edit_sched_wd_[i] = true;
        }
    } else {
        edit_sched_id_.clear();
        for (size_t i = 0; i < edit_sched_exec_ids_.size(); ++i) {
            if (edit_sched_exec_ids_[i] == default_exec) { edit_sched_exec_idx_ = (int)i; break; }
        }
        edit_sched_enabled_ = true;
        edit_sched_agent_ = false;
        edit_sched_times_ = "04:00";
        for (int i = 0; i < 7; ++i) edit_sched_wd_[i] = true;
        edit_sched_force_ = false;
        edit_sched_close_ = false;
        edit_sched_config_ = "Default";
        // 新建条目的 source 留空：保存时生成唯一的 AutoHub:<hex>（原先填常量 "AutoHub"，
        // 使唯一后缀分支永远走不到，多条新计划会共用同一 source）。
        edit_sched_source_.clear();
    }
    show_edit_sched_ = true;
}

void AutoHubWindow::draw_edit_schedule_overlay() {
    if (!show_edit_sched_) return;
    RECT cl = logical_client_rect();
    gui_.scrim(cl);

    const int W = 420, H = 392;
    RECT card{ (cl.right - W) / 2, (cl.bottom - H) / 2, (cl.right + W) / 2, (cl.bottom + H) / 2 };
    gui_.round_rect(card, gui_.theme.panel, gui_.theme.border, 6);
    gui_.text(card.left + 16, card.top + 14,
              edit_sched_id_.empty() ? L"新建定时计划" : L"编辑定时计划",
              gui_.theme.text, gui_.font_title);

    int y = card.top + 46;
    const int lx = card.left + 16, rx = card.left + 96, rw = card.right - 16;

    std::vector<std::wstring> exec_labels;
    std::vector<std::string> exec_keys;
    auto execs = hub_->executors();
    edit_sched_exec_ids_.clear();
    for (const auto& e : execs) {
        edit_sched_exec_ids_.push_back(e.id);
        exec_keys.push_back("exec:" + e.id);
        exec_labels.push_back(gui::widen((e.kind == "maa" ? "[MAA] " :
                                          (e.kind == "maaend" ? "[End] " : "[SRC] ")) + e.label));
    }
    if (exec_labels.empty()) {
        exec_labels.push_back(L"（无可用执行器）");
        exec_keys.push_back("none");
    }
    if (edit_sched_exec_idx_ >= (int)exec_labels.size()) edit_sched_exec_idx_ = 0;

    gui_.text(lx, y + 4, L"\u6267\u884c\u5668", gui_.theme.dim, gui_.font_small);
    int ep = gui_.combo("edsch-exec", { rx, y, rw, y + 24 }, exec_labels, edit_sched_exec_idx_,
                        L"请选择执行器", false, false, &exec_keys);
    if (ep >= 0 && ep < (int)edit_sched_exec_ids_.size() && ep != edit_sched_exec_idx_) {
        edit_sched_exec_idx_ = ep;
        edit_sched_exec_touched_ = true;
    }
    y += 32;

    CheckState es = edit_sched_enabled_ ? CheckState::On : CheckState::Off;
    if (gui_.checkbox3("edsch-en", { rx, y, rw, y + 24 }, L"启用此定时计划", es)) {
        edit_sched_enabled_ = (es == CheckState::On);
    }
    y += 30;

    CheckState as = edit_sched_agent_ ? CheckState::On : CheckState::Off;
    if (gui_.checkbox3("edsch-smart", { rx, y, rw, y + 24 },
                       L"智能代理（按游戏数值自动安排执行）", as)) {
        edit_sched_agent_ = (as == CheckState::On);
        if (edit_sched_agent_) edit_sched_force_ = false;
    }
    y += 28;
    {
        std::string kind;
        if (edit_sched_exec_idx_ >= 0 && edit_sched_exec_idx_ < (int)edit_sched_exec_ids_.size()) {
            for (const auto& e : execs) {
                if (e.id == edit_sched_exec_ids_[edit_sched_exec_idx_]) { kind = e.kind; break; }
            }
        }
        hub::smart::Profile prof = hub::smart::profile_for(kind);
        if (edit_sched_agent_) {
            gui_.text_clipped({ rx, y, rw, y + 16 },
                              L"已启用智能代理：手动时间、星期与强制触发不可用。",
                              gui_.theme.primary, gui_.font_small);
            gui_.text_clipped({ rx, y + 15, rw, y + 30 },
                              L"自动关注：" + gui::widen(prof.watch_label),
                              gui_.theme.dim, gui_.font_small);
        } else {
            gui_.text_clipped({ rx, y, rw, y + 16 },
                              L"未启用：按手动时间、星期与强制触发执行。",
                              gui_.theme.dim, gui_.font_small);
        }
    }
    // 智能代理提示有两行，多留一行间距，避免第二行贴住下方「触发时间」框
    y += edit_sched_agent_ ? 42 : 34;
    const bool manual_enabled = !edit_sched_agent_;
    const COLORREF label_c = manual_enabled ? gui_.theme.dim : gui_.theme.disabled_text;

    gui_.text(lx, y + 4, L"触发时间", label_c, gui_.font_small);
    if (manual_enabled) {
        gui_.text_input("edsch-times", { rx, y, rw, y + 24 }, edit_sched_times_,
                        L"HH:MM，多时段逗号分隔，如 04:00, 16:00");
    } else {
        RECT tr{ rx, y, rw, y + 24 };
        gui_.round_rect(tr, gui_.theme.disabled_bg, gui_.theme.disabled_border, 4);
        gui_.text_clipped({ tr.left + 8, tr.top, tr.right - 8, tr.bottom },
                          L"由智能代理自动决定", gui_.theme.disabled_text, gui_.font_small);
    }
    y += 32;

    gui_.text(lx, y + 4, L"重复星期", label_c, gui_.font_small);
    {
        const wchar_t* wnames[] = { L"日", L"一", L"二", L"三", L"四", L"五", L"六" };
        // 把整除余数分给前 rem 格，末格与输入框/保存按钮右缘对齐（原丢 4px）
        const int gap = 4;
        const int total = rw - rx;
        const int base = (total - 6 * gap) / 7;
        const int rem = (total - 6 * gap) % 7;
        int bx = rx;
        for (int d = 0; d < 7; ++d) {
            int bw = base + (d < rem ? 1 : 0);
            RECT wr{ bx, y, bx + bw, y + 24 };
            if (gui_.button(("edsch-wd-" + std::to_string(d)).c_str(), wr, wnames[d],
                            edit_sched_wd_[d] ? 1 : 0, manual_enabled)) {
                edit_sched_wd_[d] = !edit_sched_wd_[d];
            }
            bx += bw + gap;
        }
    }
    y += 34;

    CheckState fs = edit_sched_force_ ? CheckState::On : CheckState::Off;
    if (gui_.checkbox3("edsch-force", { rx, y, rw, y + 24 },
                       L"到点强制执行（若正在运行则停止当前任务）", fs,
                       nullptr, false, manual_enabled)) {
        edit_sched_force_ = (fs == CheckState::On);
    }
    y += 28;

    CheckState cg = edit_sched_close_ ? CheckState::On : CheckState::Off;
    if (gui_.checkbox3("edsch-close", { rx, y, rw, y + 24 },
                       L"完成后自动关闭游戏", cg)) {
        edit_sched_close_ = (cg == CheckState::On);
    }
    y += 30;

    gui_.text(lx, y + 4, L"配置备注", gui_.theme.dim, gui_.font_small);
    gui_.text_input("edsch-cfg", { rx, y, rw, y + 24 }, edit_sched_config_, L"Default");

    RECT ok_b{ card.right - 96, card.bottom - 40, card.right - 16, card.bottom - 14 };
    RECT cancel_b{ card.right - 184, card.bottom - 40, card.right - 104, card.bottom - 14 };
    gui_.flush_combo_popup();
    if (gui_.button("edsch-cancel", cancel_b, L"取消", 0)) show_edit_sched_ = false;
    if (gui_.button("edsch-ok", ok_b, L"保存", 1, !edit_sched_exec_ids_.empty())) {
        mj::Value times_arr = mj::Value::array();
        std::string tok;
        for (size_t i = 0; i <= edit_sched_times_.size(); ++i) {
            char ch = (i < edit_sched_times_.size()) ? edit_sched_times_[i] : ',';
            if (ch == ',' || ch == ';' || ch == ' ') {
                if (!tok.empty()) {
                    size_t col = tok.find(':');
                    if (col != std::string::npos && col > 0 && col + 1 < tok.size()) {
                        try {
                            int h = std::stoi(tok.substr(0, col));
                            int m = std::stoi(tok.substr(col + 1));
                            if (h >= 0 && h <= 23 && m >= 0 && m <= 59) {
                                char buf[8];
                                snprintf(buf, sizeof(buf), "%02d:%02d", h, m);
                                times_arr.push(std::string(buf));
                            }
                        } catch (...) {}
                    }
                    tok.clear();
                }
            } else {
                tok += ch;
            }
        }
        // 智能代理不使用手动时刻：编辑期残留的无效时间不阻塞保存
        if (times_arr.items().empty() && edit_sched_agent_) {
            times_arr.push(std::string("04:00"));
        }
        if (times_arr.items().empty()) {
            set_notice("时间格式无效，请输入如 04:00");
        } else if (edit_sched_exec_orphan_ && !edit_sched_exec_touched_) {
            set_notice("原执行器已失效，请重新选择执行器后再保存");
        } else {
            mj::Value entry = mj::Value::object();
            if (!edit_sched_id_.empty()) entry.set("id", edit_sched_id_);
            entry.set("exec_id", edit_sched_exec_ids_[edit_sched_exec_idx_]);
            entry.set("enabled", edit_sched_enabled_);
            entry.set("smart_agent", edit_sched_agent_);
            entry.set("times", std::move(times_arr));
            mj::Value wd = mj::Value::array();
            for (int d = 0; d < 7; ++d) if (edit_sched_wd_[d]) wd.push((int64_t)d);
            if (wd.items().empty()) for (int d = 0; d < 7; ++d) wd.push((int64_t)d);
            entry.set("weekdays", std::move(wd));
            entry.set("force_start", edit_sched_agent_ ? false : edit_sched_force_);
            entry.set("close_game_after", edit_sched_close_);
            entry.set("config", edit_sched_config_.empty() ? "Default" : edit_sched_config_);
            entry.set("source", edit_sched_source_.empty() ? ("AutoHub:" + util::random_hex(3)) : edit_sched_source_);
            show_edit_sched_ = false;
            post_action([this, entry] {
                hub_->upsert_schedule(entry);
                refresh_snapshot();
                set_notice("定时计划已保存");
            }, "保存定时计划");
        }
    }
}

// ---------------------------------------------------------------- 定时计划页：分组与排序
// 展示口径（不改调度语义）：按执行器分组，组顺序沿用执行器列表；组内按「下一次执行
// 时间」升序，未启用的计划排在组内末尾。时间算法与 hub::Hub::schedule_due_slot 对齐
// （精确到分钟、weekdays 为空=每天），只用于显示，不参与触发判定。
static bool sched_parse_hhmm(const std::string& s, int& h, int& m) {
    size_t col = s.find(':');
    if (col == std::string::npos || col == 0 || col + 1 >= s.size()) return false;
    try {
        h = std::stoi(s.substr(0, col));
        m = std::stoi(s.substr(col + 1));
    } catch (...) {
        return false;
    }
    return h >= 0 && h <= 23 && m >= 0 && m <= 59;
}

static std::vector<int> sched_slot_minutes(const mj::Value& e) {
    std::vector<int> out;
    if (auto* ts = e.find("times"); ts && ts->is_array()) {
        for (const auto& t : ts->items()) {
            int h = -1, m = -1;
            if (sched_parse_hhmm(t.as_string(), h, m)) out.push_back(h * 60 + m);
        }
    }
    if (out.empty()) {
        int h = (int)e.get_int("hour", -1), m = (int)e.get_int("min", -1);
        if (h >= 0 && h <= 23 && m >= 0 && m <= 59) out.push_back(h * 60 + m);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

static bool sched_day_allowed(const mj::Value& e, int wday) {
    if (auto* wd = e.find("weekdays"); wd && wd->is_array() && !wd->items().empty()) {
        for (const auto& d : wd->items())
            if ((int)d.as_int(-1) == wday) return true;
        return false;
    }
    return true;
}

static bool sched_epoch_to_local(double ts, SYSTEMTIME& out) {
    if (ts <= 0) return false;
    time_t t = (time_t)ts;
    tm lt{};
    if (localtime_s(&lt, &t) != 0) return false;
    out = {};
    out.wYear = (WORD)(lt.tm_year + 1900);
    out.wMonth = (WORD)(lt.tm_mon + 1);
    out.wDay = (WORD)lt.tm_mday;
    out.wHour = (WORD)lt.tm_hour;
    out.wMinute = (WORD)lt.tm_min;
    out.wSecond = (WORD)lt.tm_sec;
    out.wDayOfWeek = (WORD)lt.tm_wday;
    return true;
}

// now 之后最近的一次触发时刻（含跨天）。未启用或无有效时段返回 false。
static bool sched_next_run(const mj::Value& e, const SYSTEMTIME& now, SYSTEMTIME& out) {
    if (!e.get_bool("enabled", false)) return false;
    if (e.get_bool("smart_agent", false)) {
        if (e.get_bool("smart_due", false)) { out = now; return true; }
        double na = 0;
        if (auto* p = e.find("smart_next_at"); p && p->is_number()) na = p->as_double(0);
        return sched_epoch_to_local(na, out);
    }
    const std::vector<int> slots = sched_slot_minutes(e);
    if (slots.empty()) return false;
    const int cur = (int)now.wHour * 60 + (int)now.wMinute;
    FILETIME ft;
    if (!SystemTimeToFileTime(&now, &ft)) return false;
    ULARGE_INTEGER base;
    base.LowPart = ft.dwLowDateTime;
    base.HighPart = ft.dwHighDateTime;
    for (int off = 0; off <= 7; ++off) {
        if (!sched_day_allowed(e, ((int)now.wDayOfWeek + off) % 7)) continue;
        for (int slot : slots) {
            if (off == 0 && slot <= cur) continue;   // 今天该时刻已过（含当前这一分钟）
            ULARGE_INTEGER cand;
            cand.QuadPart = base.QuadPart + (ULONGLONG)off * 864000000000ULL;
            FILETIME cf;
            cf.dwLowDateTime = cand.LowPart;
            cf.dwHighDateTime = cand.HighPart;
            SYSTEMTIME day;
            if (!FileTimeToSystemTime(&cf, &day)) continue;
            day.wHour = (WORD)(slot / 60);
            day.wMinute = (WORD)(slot % 60);
            day.wSecond = 0;
            day.wMilliseconds = 0;
            out = day;
            return true;
        }
    }
    return false;
}

static bool sched_same_day(const SYSTEMTIME& a, const SYSTEMTIME& b) {
    return a.wYear == b.wYear && a.wMonth == b.wMonth && a.wDay == b.wDay;
}

static bool sched_is_day_after(const SYSTEMTIME& t, const SYSTEMTIME& now) {
    FILETIME ft;
    if (!SystemTimeToFileTime(&now, &ft)) return false;
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    u.QuadPart += 864000000000ULL;
    FILETIME cf;
    cf.dwLowDateTime = u.LowPart;
    cf.dwHighDateTime = u.HighPart;
    SYSTEMTIME nd;
    if (!FileTimeToSystemTime(&cf, &nd)) return false;
    return sched_same_day(t, nd);
}

static std::wstring sched_hhmm(int minutes) {
    wchar_t buf[8];
    swprintf(buf, 8, L"%02d:%02d", minutes / 60, minutes % 60);
    return buf;
}

static std::wstring sched_when_label(const SYSTEMTIME& t, const SYSTEMTIME& now) {
    const std::wstring hhmm = sched_hhmm((int)t.wHour * 60 + (int)t.wMinute);
    if (sched_same_day(t, now)) return L"今天 " + hhmm;
    if (sched_is_day_after(t, now)) return L"明天 " + hhmm;
    wchar_t buf[24];
    swprintf(buf, 24, L"%d/%d ", (int)t.wMonth, (int)t.wDay);
    return std::wstring(buf) + hhmm;
}

// 定时列表排序口径：已启用在前，其次按最近下一次执行时间，未启用按设定时段。
static bool sched_entry_sort_less(const mj::Value& a, const mj::Value& b, const SYSTEMTIME& now) {
    const bool ae = a.get_bool("enabled", false), be = b.get_bool("enabled", false);
    if (ae != be) return ae;   // 已启用的排在前面，暂停的排在组内末尾
    SYSTEMTIME ta{}, tb{};
    const bool va = sched_next_run(a, now, ta), vb = sched_next_run(b, now, tb);
    if (va != vb) return va;
    int cmp = 0;
    if (va) {
        if (ta.wYear != tb.wYear) cmp = ta.wYear < tb.wYear ? -1 : 1;
        else if (ta.wMonth != tb.wMonth) cmp = ta.wMonth < tb.wMonth ? -1 : 1;
        else if (ta.wDay != tb.wDay) cmp = ta.wDay < tb.wDay ? -1 : 1;
        else if (ta.wHour != tb.wHour) cmp = ta.wHour < tb.wHour ? -1 : 1;
        else if (ta.wMinute != tb.wMinute) cmp = ta.wMinute < tb.wMinute ? -1 : 1;
    }
    if (cmp != 0) return cmp < 0;
    if (!va) {   // 暂停的计划没有「下次执行」，退回按设定时刻排序
        const std::vector<int> sa = sched_slot_minutes(a), sb = sched_slot_minutes(b);
        if (sa != sb) return sa < sb;
    }
    const std::string na = a.get_str("label", a.get_str("id", ""));
    const std::string nb = b.get_str("label", b.get_str("id", ""));
    if (na != nb) return na < nb;
    return a.get_str("id", "") < b.get_str("id", "");
}

static std::string sched_times_text(const mj::Value& e) {
    std::string s;
    if (auto* ts = e.find("times"); ts && ts->is_array()) {
        for (const auto& t : ts->items()) {
            if (!s.empty()) s += ", ";
            s += t.as_string();
        }
    }
    if (s.empty()) {
        char buf[8];
        snprintf(buf, sizeof(buf), "%02d:%02d", (int)e.get_int("hour", 4), (int)e.get_int("min", 0));
        s = buf;
    }
    return s;
}

static bool sched_parse_times_text(const std::string& text, mj::Value& times_arr) {
    times_arr = mj::Value::array();
    std::string tok;
    auto flush = [&]() {
        if (tok.empty()) return;
        size_t col = tok.find(':');
        if (col != std::string::npos && col > 0 && col + 1 < tok.size()) {
            try {
                int h = std::stoi(tok.substr(0, col));
                int m = std::stoi(tok.substr(col + 1));
                if (h >= 0 && h <= 23 && m >= 0 && m <= 59) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "%02d:%02d", h, m);
                    times_arr.push(std::string(buf));
                }
            } catch (...) {}
        }
        tok.clear();
    };
    for (char ch : text) {
        if (ch == ',' || ch == ';' || ch == ' ') flush();
        else tok += ch;
    }
    flush();
    return !times_arr.items().empty();
}

void AutoHubWindow::page_schedules(RECT content) {
    mj::Value snap = snapshot_fields({ "executors", "schedules" });
    if (sched_detail_open_) {
        page_schedule_detail(content, snap);
        return;
    }
    // 定时页布局样式：默认双列；用户切换后持久化在 settings.json 的 ui.sched_layout。
    const std::string sched_layout = hub_->settings().get().sched_layout;

    RECT bar{ content.left, content.top, content.right, content.top + 42 };
    gui_.panel(bar);
    int bx = bar.left + 10;
    if (gui_.button("sched-new", { bx, bar.top + 7, bx + 104, bar.top + 34 }, L"＋ 新建定时", 1)) {
        open_edit_schedule(nullptr, selected_exec_);
    }
    bx += 112;
    // 右侧样式选择：选双列就必然双列（不看窗口宽度与组数），修改立即落盘。
    const int layout_idx = sched_layout == "single" ? 1 : 0;
    const int style_w = 104;
    const int style_x = (int)bar.right - 10 - style_w;
    const int style_label_w = gui_.text_size(L"布局", gui_.font_small).cx;
    const int style_label_x = style_x - style_label_w - 8;
    const bool show_style = style_label_x - 8 > bx;
    int filter_right = (std::min)((int)bar.right - 10, bx + 240);
    if (show_style) filter_right = (std::min)(filter_right, style_label_x - 8);
    int fh = gui_.option_strip("sched-filter", { bx, bar.top + 7, filter_right, bar.top + 34 },
                               { L"全部", L"已启用", L"MAA", L"End", L"SRC" }, sched_filter_);
    if (fh >= 0) sched_filter_ = fh;
    if (show_style) {
        gui_.text(style_label_x, bar.top + 13, L"布局", gui_.theme.dim, gui_.font_small);
        int lh = gui_.option_strip("sched-layout",
                                   { style_x, bar.top + 7, style_x + style_w, bar.top + 34 },
                                   { L"双列", L"单列" }, layout_idx);
        if (lh >= 0 && lh != layout_idx) {
            const std::string val = lh == 1 ? "single" : "double";
            hub_->settings().update([&](AppSettings& s) { s.sched_layout = val; });
        }
    }

    int y = bar.bottom + 6;
    // 列表只做执行器定时预览：只显示已启用的定时时间点（一行三个），点击卡片进入全部定时。
    gui_.text_clipped({ content.left + 4, y, content.right - 4, y + 18 },
                      L"⏰ 按执行器分组，仅预览已启用时间点（一行三个）；点击卡片进入全部定时与批量编辑",
                      gui_.theme.dim, gui_.font_small);
    y += 22;
    {
        std::string notice;
        { std::lock_guard<std::mutex> lk(msg_mtx_); notice = core_msg_; }
        if (!notice.empty()) {
            gui_.text_clipped({ content.left + 4, y, content.right - 4, y + 18 },
                              gui::widen(notice),
                              notice.find("失败") != std::string::npos ? gui_.theme.err : gui_.theme.ok,
                              gui_.font_small);
            y += 22;
        }
    }

    SYSTEMTIME now;
    GetLocalTime(&now);

    auto pass_filter = [&](const mj::Value& e) -> bool {
        if (sched_filter_ == 1 && !e.get_bool("enabled", false)) return false;
        if (sched_filter_ == 2 && e.get_str("kind", "") != "maa") return false;
        if (sched_filter_ == 3 && e.get_str("kind", "") != "maaend") return false;
        if (sched_filter_ == 4 && e.get_str("kind", "") != "src") return false;
        return true;
    };

    struct SchedGroup {
        std::string id;
        std::string kind;
        std::string label;
        std::vector<mj::Value> rows;
        bool has_next = false;
        bool orphan = false;   // 执行器已不存在
        bool smart_due = false;
        SYSTEMTIME next{};
    };
    std::vector<SchedGroup> groups;
    std::map<std::string, size_t> group_of;
    if (auto* exs = snap.find("executors"); exs && exs->is_array()) {
        for (const auto& e : exs->items()) {
            const std::string eid = e.get_str("id", "");
            if (eid.empty() || group_of.count(eid)) continue;
            SchedGroup g;
            g.id = eid;
            g.kind = e.get_str("kind", "");
            g.label = e.get_str("label", eid);
            group_of[eid] = groups.size();
            groups.push_back(std::move(g));
        }
    }
    std::vector<SchedGroup> orphans;   // 执行器已不存在但计划还在
    if (auto* sc = snap.find("schedules"); sc && sc->is_object()) {
        if (auto* ent = sc->find("entries"); ent && ent->is_array()) {
            for (const auto& e : ent->items()) {
                if (!pass_filter(e)) continue;
                const std::string eid = e.get_str("exec_id", "");
                auto it = group_of.find(eid);
                if (it != group_of.end()) {
                    groups[it->second].rows.push_back(e);
                    continue;
                }
                SchedGroup* hit = nullptr;
                for (auto& g : orphans)
                    if (g.id == eid) { hit = &g; break; }
                if (!hit) {
                    orphans.push_back(SchedGroup{});
                    hit = &orphans.back();
                    hit->id = eid;
                    hit->kind = e.get_str("kind", "");
                    hit->label = e.get_str("label", eid);
                    hit->orphan = true;
                }
                hit->rows.push_back(e);
            }
        }
    }
    for (auto& g : orphans) groups.push_back(std::move(g));

    std::vector<SchedGroup> shown;
    shown.reserve(groups.size());
    for (auto& g : groups) {
        if (g.rows.empty()) continue;
        std::sort(g.rows.begin(), g.rows.end(), [&](const mj::Value& a, const mj::Value& b) {
            return sched_entry_sort_less(a, b, now);
        });
        for (const auto& r : g.rows) {
            if (r.get_bool("smart_agent", false) && r.get_bool("enabled", false)
                && r.get_bool("smart_due", false)) {
                g.smart_due = true;
            }
            SYSTEMTIME t{};
            if (sched_next_run(r, now, t)) {
                g.next = t;
                g.has_next = true;
                break;
            }
        }
        shown.push_back(std::move(g));
    }

    // 预览只收集已启用条目的定时时间点；智能代理没有固定时间点，以「智能」占位显示。
    auto preview_chips = [&](const SchedGroup& g) -> std::vector<std::wstring> {
        std::vector<int> mins;
        bool has_smart = false;
        for (const auto& r : g.rows) {
            if (!r.get_bool("enabled", false)) continue;
            if (r.get_bool("smart_agent", false)) { has_smart = true; continue; }
            for (int slot : sched_slot_minutes(r)) mins.push_back(slot);
        }
        std::sort(mins.begin(), mins.end());
        mins.erase(std::unique(mins.begin(), mins.end()), mins.end());
        std::vector<std::wstring> out;
        out.reserve(mins.size() + (has_smart ? 1 : 0));
        for (int m : mins) out.push_back(sched_hhmm(m));
        if (has_smart) out.push_back(L"智能");
        return out;
    };

    const int gap = 10;
    const int head_h = 44;
    const int chip_h = 28;
    const int chip_gap = 6;
    const int card_pad_b = 10;

    // 右侧预留滚动条宽度：滚动条占 content.right-11..-6，卡片止于 -14，不再压住卡片右缘
    const int scroll_right = (int)content.right - 4;
    const int view_right = scroll_right - 10;
    const int avail = view_right - (int)content.left;
    // 布局样式由页面右上角「布局 双列/单列」决定（默认双列，持久化）：
    // 双列必然两列（不受窗口宽度/组数影响，单组时卡片占左列半宽）；单列恒为一列。
    const int cols_n = (sched_layout == "single") ? 1 : 2;
    const int card_w = (avail - gap * (cols_n - 1)) / cols_n;

    std::vector<std::vector<std::wstring>> previews;
    previews.reserve(shown.size());
    std::vector<int> heights;
    heights.reserve(shown.size());
    for (const auto& g : shown) {
        previews.push_back(preview_chips(g));
        const size_t n = previews.back().size();
        const int rows_n = n == 0 ? 1 : (int)((n + 2) / 3);
        heights.push_back(head_h + rows_n * chip_h + (rows_n - 1) * chip_gap + card_pad_b);
    }

    int total = 4;
    for (size_t i = 0; i < shown.size(); i += (size_t)cols_n) {
        int band = 0;
        for (int k = 0; k < cols_n && i + (size_t)k < shown.size(); ++k)
            band = (std::max)(band, heights[i + (size_t)k]);
        total += band + gap;
    }
    if (shown.empty()) total = 60;

    RECT view{ content.left, y, scroll_right, content.bottom };
    gui_.begin_scroll(view, total, scroll_["sched-list"]);
    int gy = view.top + 4 - (int)scroll_["sched-list"];

    if (shown.empty()) {
        gui_.text(content.left + 16, gy + 8,
                  L"暂无定时计划 — 可点「＋ 新建定时」或在核心页导入配置",
                  gui_.theme.dim, gui_.font_small);
    }

    for (size_t i = 0; i < shown.size(); i += (size_t)cols_n) {
        int band = 0;
        for (int k = 0; k < cols_n && i + (size_t)k < shown.size(); ++k)
            band = (std::max)(band, heights[i + (size_t)k]);
        for (int k = 0; k < cols_n && i + (size_t)k < shown.size(); ++k) {
            const SchedGroup& g = shown[i + (size_t)k];
            const std::vector<std::wstring>& chips = previews[i + (size_t)k];
            const int cx0 = content.left + k * (card_w + gap);
            RECT card{ cx0, gy, cx0 + card_w, gy + heights[i + (size_t)k] };
            if (card.bottom < view.top || card.top > view.bottom) continue;
            const bool hov = gui_.hovered(card);
            gui_.round_rect(card, hov ? gui_.theme.hover : gui_.theme.card_bg,
                            hov ? gui_.theme.primary : gui_.theme.border, 4);

            const int cpad = card_w < 430 ? 10 : 12;
            const int cx = card.left + cpad;
            const int cr = card.right - cpad;
            std::wstring sched_title = gui::widen((g.kind == "maa" ? "[MAA] " :
                                                     (g.kind == "maaend" ? "[End] " : "[SRC] ")) + g.label);
            if (g.orphan) sched_title += L" · 执行器已失效";
            gui_.text_clipped({ cx, card.top + 8, cr - 64, card.top + 27 }, sched_title,
                              gui_.theme.text, gui_.font_bold);
            gui_.text_clipped({ cr - 56, card.top + 8, cr, card.top + 27 }, L"进入 ›",
                              hov ? gui_.theme.primary : gui_.theme.dim, gui_.font_small);
            int en_count = 0;
            for (const auto& r : g.rows)
                if (r.get_bool("enabled", false)) ++en_count;
            std::wstring meta = std::to_wstring(en_count) + L" 个启用";
            if (g.smart_due) meta += L" · 智能代理即将执行";
            else if (g.has_next) meta += L" · 下次 " + sched_when_label(g.next, now);
            gui_.text_clipped({ cx, card.top + 23, cr, card.top + 39 }, meta, gui_.theme.dim,
                              gui_.font_small);

            const int py = card.top + head_h;
            if (chips.empty()) {
                gui_.text_clipped({ cx, py, cr, py + chip_h },
                                  L"暂无启用的定时点 · 点击进入查看全部",
                                  gui_.theme.dim, gui_.font_small);
            } else {
                const int inner = cr - cx;
                const int chip_w = (inner - chip_gap * 2) / 3;
                for (size_t ci = 0; ci < chips.size(); ++ci) {
                    const int row = (int)(ci / 3), col = (int)(ci % 3);
                    RECT chip{ cx + col * (chip_w + chip_gap), py + row * (chip_h + chip_gap),
                               cx + col * (chip_w + chip_gap) + chip_w,
                               py + row * (chip_h + chip_gap) + chip_h };
                    const bool smart_chip = chips[ci] == L"智能";
                    gui_.round_rect(chip, smart_chip ? gui_.theme.row_alt : gui_.theme.primary_light,
                                    gui_.theme.border, 4);
                    gui_.text_centered_clipped(chip, chips[ci],
                                               smart_chip ? gui_.theme.dim : gui_.theme.primary,
                                               gui_.font_small);
                }
            }
            if (gui_.click_in(card)) {
                sched_detail_open_ = true;
                sched_detail_exec_ = g.id;
                sched_selected_.clear();
                sched_batch_del_armed_ = false;
                show_batch_sched_ = false;
                scroll_["sched-detail"] = 0;
                continue;
            }
        }
        gy += band + gap;
    }
    gui_.end_scroll();
}

void AutoHubWindow::page_schedule_detail(RECT content, const mj::Value& snap) {
    const std::string exec_id = sched_detail_exec_;
    std::vector<mj::Value> rows;
    std::string kind, label;
    bool exec_found = false;
    if (auto* exs = snap.find("executors"); exs && exs->is_array()) {
        for (const auto& e : exs->items()) {
            if (e.get_str("id", "") != exec_id) continue;
            kind = e.get_str("kind", "");
            label = e.get_str("label", exec_id);
            exec_found = true;
            break;
        }
    }
    if (auto* sc = snap.find("schedules"); sc && sc->is_object()) {
        if (auto* ent = sc->find("entries"); ent && ent->is_array()) {
            for (const auto& e : ent->items()) {
                if (e.get_str("exec_id", "") != exec_id) continue;
                if (label.empty()) {
                    kind = e.get_str("kind", "");
                    label = e.get_str("label", exec_id);
                }
                rows.push_back(e);
            }
        }
    }
    if (label.empty()) label = exec_id.empty() ? std::string("未知执行器") : exec_id;
    SYSTEMTIME now;
    GetLocalTime(&now);
    auto fmt_weekdays = [](const mj::Value* wd) -> std::wstring {
        if (!wd || !wd->is_array() || wd->items().size() >= 7 || wd->items().empty()) return L"每天";
        bool has[7] = {};
        for (const auto& d : wd->items()) {
            int v = (int)d.as_int(-1);
            if (v >= 0 && v < 7) has[v] = true;
        }
        if (has[1] && has[2] && has[3] && has[4] && has[5] && !has[0] && !has[6]) return L"工作日";
        static const wchar_t* kW[] = { L"日", L"一", L"二", L"三", L"四", L"五", L"六" };
        std::wstring out;
        for (int i = 0; i < 7; ++i) {
            if (!has[i]) continue;
            if (!out.empty()) out += L" ";
            out += kW[i];
        }
        return out.empty() ? L"每天" : out;
    };
    std::sort(rows.begin(), rows.end(), [&](const mj::Value& a, const mj::Value& b) {
        return sched_entry_sort_less(a, b, now);
    });
    // 清理已不存在的选中项
    for (auto it = sched_selected_.begin(); it != sched_selected_.end();) {
        bool found = false;
        for (const auto& r : rows) if (r.get_str("id", "") == *it) { found = true; break; }
        if (!found) it = sched_selected_.erase(it);
        else ++it;
    }
    if (sched_selected_.empty()) sched_batch_del_armed_ = false;

    RECT bar{ content.left, content.top, content.right, content.top + 42 };
    gui_.panel(bar);
    int bx = bar.left + 10;
    if (gui_.button("sched-detail-back", { bx, bar.top + 7, bx + 84, bar.top + 34 }, L"‹ 返回", 0)) {
        sched_detail_open_ = false;
        sched_selected_.clear();
        sched_batch_del_armed_ = false;
        show_batch_sched_ = false;
        return;
    }
    bx += 94;
    const int new_w = 104;
    RECT new_b{ bar.right - 10 - new_w, bar.top + 7, bar.right - 10, bar.top + 34 };
    if (gui_.button("sched-detail-new", new_b, L"＋ 新建定时", 1)) {
        open_edit_schedule(nullptr, exec_id);
    }
    std::wstring title = gui::widen((kind == "maa" ? "[MAA] " :
                                     (kind == "maaend" ? "[End] " : "[SRC] ")) + label)
                       + L" · 全部定时";
    if (!exec_found) title += L"（执行器已失效）";
    title += L" (" + std::to_wstring(rows.size()) + L")";
    gui_.text_clipped({ bx, bar.top + 4, new_b.left - 8, bar.top + 38 }, title,
                      gui_.theme.text, gui_.font_bold);

    RECT tbar{ content.left, bar.bottom + 8, content.right, bar.bottom + 44 };
    gui_.panel(tbar);
    bool all_sel = !rows.empty();
    int sel_n = 0;
    for (const auto& r : rows) {
        if (sched_selected_.count(r.get_str("id", ""))) ++sel_n;
        else all_sel = false;
    }
    int tx = tbar.left + 10;
    if (gui_.button("sched-sel-all", { tx, tbar.top + 5, tx + 84, tbar.top + 31 },
                    all_sel ? L"取消全选" : L"全选", 0)) {
        if (all_sel) {
            sched_selected_.clear();
        } else {
            for (const auto& r : rows) {
                const std::string sid = r.get_str("id", "");
                if (!sid.empty()) sched_selected_.insert(sid);
            }
        }
        sched_batch_del_armed_ = false;
        sel_n = 0;
        all_sel = !rows.empty();
        for (const auto& r : rows) {
            if (sched_selected_.count(r.get_str("id", ""))) ++sel_n;
            else all_sel = false;
        }
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
    tx += 94;
    std::wstring sel_lbl = L"已选 " + std::to_wstring(sel_n) + L" / "
                         + std::to_wstring(rows.size()) + L" 项";
    gui_.text_clipped({ tx, tbar.top + 10, tx + 96, tbar.top + 26 }, sel_lbl,
                      gui_.theme.dim, gui_.font_small);
    tx += 104;
    auto sel_rect = [&](int x, int w) -> RECT {
        return RECT{ x, tbar.top + 5, x + w, tbar.top + 31 };
    };
    auto collect_selected = [&]() {
        std::vector<std::string> ids;
        for (const auto& r : rows) {
            const std::string sid = r.get_str("id", "");
            if (!sid.empty() && sched_selected_.count(sid)) ids.push_back(sid);
        }
        return ids;
    };
    const bool has_sel = sel_n > 0;
    if (gui_.button("sched-batch-en", sel_rect(tx, 72), L"批量启用", 0, has_sel)) {
        sched_batch_del_armed_ = false;
        auto ids = collect_selected();
        post_action([this, ids] {
            int n = 0;
            for (const auto& id : ids) if (hub_->toggle_schedule(id, true)) ++n;
            refresh_snapshot();
            set_notice("已批量启用 " + std::to_string(n) + " 条定时");
        }, "批量启用定时");
    }
    tx += 78;
    if (gui_.button("sched-batch-dis", sel_rect(tx, 72), L"批量停用", 0, has_sel)) {
        sched_batch_del_armed_ = false;
        auto ids = collect_selected();
        post_action([this, ids] {
            int n = 0;
            for (const auto& id : ids) if (hub_->toggle_schedule(id, false)) ++n;
            refresh_snapshot();
            set_notice("已批量停用 " + std::to_string(n) + " 条定时");
        }, "批量停用定时");
    }
    tx += 78;
    if (gui_.button("sched-batch-ed", sel_rect(tx, 88), L"批量编辑", 1, has_sel)) {
        sched_batch_del_armed_ = false;
        const mj::Value* first = nullptr;
        for (const auto& r : rows) {
            if (sched_selected_.count(r.get_str("id", ""))) { first = &r; break; }
        }
        batch_sched_enabled_apply_ = false;
        batch_sched_times_apply_ = false;
        batch_sched_wd_apply_ = false;
        batch_sched_force_apply_ = false;
        batch_sched_close_apply_ = false;
        batch_sched_config_apply_ = false;
        batch_sched_error_.clear();
        if (first) {
            batch_sched_enabled_ = first->get_bool("enabled", true);
            batch_sched_times_ = sched_times_text(*first);
            for (int d = 0; d < 7; ++d) batch_sched_wd_[d] = sched_day_allowed(*first, d);
            batch_sched_force_ = first->get_bool("force_start", false);
            batch_sched_close_ = first->get_bool("close_game_after", false);
            batch_sched_config_ = first->get_str("config", "Default");
        }
        show_batch_sched_ = true;
    }
    tx += 94;
    if (gui_.button("sched-batch-del", sel_rect(tx, 88),
                    sched_batch_del_armed_ ? L"确认删除" : L"批量删除", 2, has_sel)) {
        if (!sched_batch_del_armed_) {
            sched_batch_del_armed_ = true;
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        } else {
            auto ids = collect_selected();
            sched_batch_del_armed_ = false;
            sched_selected_.clear();
            post_action([this, ids] {
                int n = 0;
                for (const auto& id : ids) if (hub_->remove_schedule(id)) ++n;
                refresh_snapshot();
                set_notice("已批量删除 " + std::to_string(n) + " 条定时");
            }, "批量删除定时");
        }
    }

    int y = tbar.bottom + 8;
    {
        std::string notice;
        { std::lock_guard<std::mutex> lk(msg_mtx_); notice = core_msg_; }
        if (!notice.empty()) {
            gui_.text_clipped({ content.left + 4, y, content.right - 4, y + 18 },
                              gui::widen(notice),
                              notice.find("失败") != std::string::npos ? gui_.theme.err : gui_.theme.ok,
                              gui_.font_small);
            y += 22;
        }
    }

    RECT card{ content.left, y, content.right, content.bottom };
    gui_.round_rect(card, gui_.theme.card_bg, gui_.theme.border, 4);
    const int row_h = 38;
    const int colhead_h = 24;
    const int cpad = 12;
    const int cx = card.left + cpad;
    const int cr = card.right - cpad;
    const int x_sel = cx;
    const int x_en = cx + 26;
    const int x_time = x_en + 30;
    const int inner = cr - x_time;
    const int w_time = inner * 24 / 100;
    const int w_wd = inner * 16 / 100;
    const int w_last = inner * 26 / 100;
    const int x_wd = x_time + w_time;
    const int x_last = x_wd + w_wd;
    const int x_act = x_last + w_last;

    std::vector<std::vector<std::wstring>> previews;
    const int preview_line_h = 17;
    auto preview_height = [&](const auto& lines) {
        return lines.empty() ? 0 : static_cast<int>(lines.size()) * preview_line_h + 10;
    };
    int total = 6 + colhead_h + 2 + (int)rows.size() * row_h + 10;
    for (const auto& r : rows) {
        auto& lines = previews.emplace_back();
        const auto* preview = r.find("sanity_preview");
        if (!preview || !r.get_bool("smart_agent", false)) continue;
        auto add = [&](const std::wstring& text) {
            auto wrapped = gui_.wrap_text(text, cr - cx - 20, gui_.font_small);
            lines.insert(lines.end(), wrapped.begin(), wrapped.end());
        };
        auto rule_line = [&](const mj::Value& rule, const std::wstring& name) {
            std::wstring text = name + (rule.get_bool("due", false) ? L" · 到点：" : L" · 不触发：") +
                gui::widen(rule.get_str("reason", ""));
            if (const auto* queue = rule.find("queue"); queue && !queue->items().empty()) {
                text += L"  ｜  候选队列：";
                bool first = true;
                for (const auto& item : queue->items()) {
                    const auto& key = item.as_string();
                    auto base = hub::smart::base_task(key);
                    if (!first) text += L" → ";
                    text += display_name(r.get_str("kind", kind), base) + gui::widen(key.substr(base.size()));
                    first = false;
                }
            }
            add(text);
        };
        std::wstring title = L"理智预演 · 仅对照，不派发";
        const auto blocker = preview->get_str("blocked_by", "");
        if (!blocker.empty()) title += L"  ｜  " + gui::widen(blocker);
        add(title);
        if (const auto* old = preview->find("legacy")) rule_line(*old, L"现行规则");
        if (const auto* proposed = preview->find("proposed")) {
            rule_line(*proposed, L"只看理智");
            const auto* reading = proposed->find("reading");
            if (reading && reading->has("observed_current")) {
                std::wstring text = L"最近实测 " + std::to_wstring(reading->get_int("observed_current"));
                if (reading->has("observed_max")) {
                    text += L"/" + std::to_wstring(reading->get_int("observed_max"));
                    text += L"  ｜  当前估算 " + std::to_wstring(reading->get_int("projected_current"));
                }
                const double full_at = hub::smart::num_of(*reading, "estimated_full_at");
                if (full_at > 0) text += L"  ｜  预计回满 " + gui::widen(util::fmt_time(full_at));
                add(text);
            }
        }
        total += preview_height(lines);
    }
    if (rows.empty()) total = 68;
    RECT view{ card.left, card.top, card.right, card.bottom };
    gui_.begin_scroll(view, total, scroll_["sched-detail"]);
    int gy = view.top + 6 - (int)scroll_["sched-detail"];
    if (rows.empty()) {
        gui_.text_clipped({ cx, view.top + 14, cr, view.top + 34 },
                          L"暂无定时 — 可点「＋ 新建定时」新增",
                          gui_.theme.dim, gui_.font_small);
    } else {
        const int hy = gy;
        gui_.text(x_sel, hy, L"选", gui_.theme.dim, gui_.font_small);
        gui_.text(x_en, hy, L"启用", gui_.theme.dim, gui_.font_small);
        gui_.text(x_time, hy, L"时段", gui_.theme.dim, gui_.font_small);
        gui_.text(x_wd, hy, L"星期", gui_.theme.dim, gui_.font_small);
        gui_.text_clipped({ x_last, hy, x_act - 4, hy + 16 }, L"上次", gui_.theme.dim,
                          gui_.font_small);
        gui_.text_clipped({ x_act, hy, cr, hy + 16 }, L"操作", gui_.theme.dim, gui_.font_small);
        gui_.fill({ cx, hy + 17, cr, hy + 18 }, gui_.theme.border);

        int ry = hy + colhead_h + 2;
        size_t index = 0;
        for (const auto& r : rows) {
            const auto& lines = previews[index++];
            const int extra = preview_height(lines);
            const int h = row_h + extra;
            if (ry + h < view.top || ry > view.bottom) { ry += h; continue; }
            const std::string sid = r.get_str("id", "");
            const bool selected = sched_selected_.count(sid) > 0;
            CheckState sst = selected ? CheckState::On : CheckState::Off;
            if (gui_.checkbox3(("sch-sel-" + sid).c_str(),
                               { x_sel, ry + 6, x_sel + 22, ry + 28 }, L"", sst)) {
                if (sst == CheckState::On) sched_selected_.insert(sid);
                else sched_selected_.erase(sid);
                sched_batch_del_armed_ = false;
                if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
            }
            const bool en = r.get_bool("enabled", false);
            CheckState st = en ? CheckState::On : CheckState::Off;
            if (gui_.checkbox3(("sch-en-" + sid).c_str(),
                               { x_en, ry + 6, x_en + 26, ry + 28 }, L"", st)) {
                bool nv = (st == CheckState::On);
                post_action([this, sid, nv] {
                    hub_->toggle_schedule(sid, nv);
                    refresh_snapshot();
                }, "切换定时");
            }

            SYSTEMTIME nxt{};
            const bool has_next = sched_next_run(r, now, nxt);
            const bool smart = r.get_bool("smart_agent", false);
            const bool smart_due = smart && en && r.get_bool("smart_due", false);
            std::string meta_row;
            if (smart) {
                gui_.text_clipped({ x_time, ry + 4, x_wd - 6, ry + 22 }, L"智能代理",
                                  en ? gui_.theme.primary : gui_.theme.dim, gui_.font_small);
                std::wstring next_txt;
                if (!en) next_txt = L"暂停";
                else if (smart_due) next_txt = L"即将执行";
                else if (has_next) next_txt = L"下次 " + sched_when_label(nxt, now);
                else next_txt = L"等待触发";
                gui_.text_clipped({ x_time, ry + 20, x_wd - 6, ry + 36 }, next_txt,
                                  smart_due ? gui_.theme.primary : gui_.theme.dim,
                                  gui_.font_small);
                gui_.text_clipped({ x_wd, ry + 4, x_last - 6, ry + 28 }, L"自动",
                                  gui_.theme.dim, gui_.font_small);
                if (smart_due) {
                    meta_row = "待执行：" + r.get_str("smart_reason", "");
                } else {
                    meta_row = r.get_str("last_smart_reason", "");
                }
                std::string lr = r.get_str("last_run_date", "");
                if (!lr.empty() && !smart_due) {
                    std::string lrt = r.get_str("last_run_time", "");
                    if (!meta_row.empty()) meta_row += " ";
                    meta_row += lr.substr(lr.size() > 5 ? 5 : 0) + (lrt.empty() ? "" : (" " + lrt));
                }
                if (meta_row.empty()) meta_row = "—";
            } else {
                const std::string tstr = sched_times_text(r);
                gui_.text_clipped({ x_time, ry + 4, x_wd - 6, ry + 22 }, gui::widen(tstr),
                                  en ? gui_.theme.primary : gui_.theme.dim, gui_.font_small);
                const std::wstring next_txt = has_next ? sched_when_label(nxt, now) : std::wstring(L"暂停");
                gui_.text_clipped({ x_time, ry + 20, x_wd - 6, ry + 36 }, next_txt,
                                  gui_.theme.dim, gui_.font_small);
                gui_.text_clipped({ x_wd, ry + 4, x_last - 6, ry + 28 },
                                  fmt_weekdays(r.find("weekdays")), gui_.theme.dim, gui_.font_small);
                if (r.get_bool("force_start", false)) meta_row += "强制 ";
                if (r.get_bool("close_game_after", false)) meta_row += "关游 ";
                const std::string last_st = r.get_str("last_run_status", "");
                if (last_st == "skipped_busy") meta_row += "跳过 ";
                else if (last_st == "partial") meta_row += "部分 ";
                else if (last_st == "failed" || last_st == "connect-failed" ||
                         last_st == "dispatch_failed") meta_row += "失败 ";
                else if (last_st == "stopped") meta_row += "中止 ";
                std::string lr = r.get_str("last_run_date", "");
                if (!lr.empty()) {
                    std::string lrt = r.get_str("last_run_time", "");
                    meta_row += lr.substr(lr.size() > 5 ? 5 : 0) + (lrt.empty() ? "" : (" " + lrt));
                }
                if (meta_row.empty()) meta_row = "—";
            }
            gui_.text_clipped({ x_last, ry + 4, x_act - 6, ry + 28 }, gui::widen(meta_row),
                              gui_.theme.dim, gui_.font_small);

            int bw = ((cr - x_act) - 8) / 3;
            if (bw < 26) bw = 26;
            if (x_act + bw * 3 + 8 > cr) bw = (cr - x_act - 8) / 3;
            if (bw < 20) bw = 20;
            if (gui_.button(("sch-run-" + sid).c_str(), { x_act, ry + 4, x_act + bw, ry + 28 }, L"跑", 0)) {
                post_action([this, sid] {
                    bool ok = hub_->run_schedule_now(sid);
                    set_notice(ok ? "已触发定时任务序列" : "无法触发（执行器忙或任务列表为空）");
                }, "执行定时");
            }
            if (gui_.button(("sch-ed-" + sid).c_str(), { x_act + bw + 4, ry + 4, x_act + bw * 2 + 4, ry + 28 }, L"编", 0)) {
                open_edit_schedule(&r);
            }
            if (gui_.button(("sch-del-" + sid).c_str(), { x_act + bw * 2 + 8, ry + 4, x_act + bw * 3 + 8, ry + 28 }, L"删", 2)) {
                sched_selected_.erase(sid);
                sched_batch_del_armed_ = false;
                post_action([this, sid] {
                    hub_->remove_schedule(sid);
                    refresh_snapshot();
                    set_notice("已删除定时计划");
                }, "删除定时");
            }

            if (!lines.empty()) {
                gui_.round_rect({ cx, ry + row_h - 2, cr, ry + h - 4 },
                                gui_.theme.row_alt, gui_.theme.border, 4);
                int py = ry + row_h + 2;
                for (size_t i = 0; i < lines.size(); ++i) {
                    gui_.text_clipped({ cx + 10, py, cr - 10, py + preview_line_h }, lines[i],
                                      i == 0 ? gui_.theme.primary : gui_.theme.text, gui_.font_small);
                    py += preview_line_h;
                }
            }
            gui_.fill({ cx, ry + h - 2, cr, ry + h - 1 }, gui_.theme.row_alt);
            ry += h;
        }
    }
    gui_.end_scroll();
}

void AutoHubWindow::draw_batch_edit_schedule_overlay() {
    if (!show_batch_sched_) return;
    RECT cl = logical_client_rect();
    gui_.scrim(cl);

    const int W = 460, H = 338;
    RECT card{ (cl.right - W) / 2, (cl.bottom - H) / 2, (cl.right + W) / 2, (cl.bottom + H) / 2 };
    gui_.round_rect(card, gui_.theme.panel, gui_.theme.border, 6);
    gui_.text(card.left + 16, card.top + 14,
              L"批量编辑定时（已选 " + std::to_wstring(sched_selected_.size()) + L" 条）",
              gui_.theme.text, gui_.font_title);
    gui_.text_clipped({ card.left + 16, card.top + 38, card.right - 16, card.top + 56 },
                      L"勾选需要统一修改的字段；未勾选的字段保持各定时原值。",
                      gui_.theme.dim, gui_.font_small);

    int y = card.top + 62;
    const int lx = card.left + 18;
    const int rx = card.left + 174;
    const int rw = card.right - 18;
    auto apply_chk = [&](const char* id, const wchar_t* label, bool& flag) {
        CheckState cs = flag ? CheckState::On : CheckState::Off;
        if (gui_.checkbox3(id, { lx, y + 4, rx - 8, y + 28 }, label, cs))
            flag = (cs == CheckState::On);
    };

    apply_chk("bsch-en-apply", L"启用状态", batch_sched_enabled_apply_);
    {
        CheckState cs = batch_sched_enabled_ ? CheckState::On : CheckState::Off;
        if (gui_.checkbox3("bsch-enabled", { rx, y + 4, rw, y + 28 }, L"启用", cs,
                           nullptr, false, batch_sched_enabled_apply_))
            batch_sched_enabled_ = (cs == CheckState::On);
    }
    y += 30;

    apply_chk("bsch-times-apply", L"触发时间", batch_sched_times_apply_);
    gui_.text_input("bsch-times", { rx, y, rw, y + 24 }, batch_sched_times_,
                    L"HH:MM，逗号分隔，如 04:00, 16:00");
    y += 32;

    apply_chk("bsch-wd-apply", L"重复星期", batch_sched_wd_apply_);
    {
        const wchar_t* wnames[] = { L"日", L"一", L"二", L"三", L"四", L"五", L"六" };
        const int day_gap = 4;
        const int total = rw - rx;
        const int base = (total - 6 * day_gap) / 7;
        const int rem = (total - 6 * day_gap) % 7;
        int bx = rx;
        for (int d = 0; d < 7; ++d) {
            const int bw2 = base + (d < rem ? 1 : 0);
            if (gui_.button(("bsch-wd-" + std::to_string(d)).c_str(),
                            { bx, y, bx + bw2, y + 24 }, wnames[d],
                            batch_sched_wd_[d] ? 1 : 0, batch_sched_wd_apply_)) {
                batch_sched_wd_[d] = !batch_sched_wd_[d];
            }
            bx += bw2 + day_gap;
        }
    }
    y += 32;

    apply_chk("bsch-force-apply", L"到点强制执行", batch_sched_force_apply_);
    {
        CheckState cs = batch_sched_force_ ? CheckState::On : CheckState::Off;
        if (gui_.checkbox3("bsch-force", { rx, y + 4, rw, y + 28 }, L"强制", cs,
                           nullptr, false, batch_sched_force_apply_))
            batch_sched_force_ = (cs == CheckState::On);
    }
    y += 30;

    apply_chk("bsch-close-apply", L"完成后自动关闭游戏", batch_sched_close_apply_);
    {
        CheckState cs = batch_sched_close_ ? CheckState::On : CheckState::Off;
        if (gui_.checkbox3("bsch-close", { rx, y + 4, rw, y + 28 }, L"关闭游戏", cs,
                           nullptr, false, batch_sched_close_apply_))
            batch_sched_close_ = (cs == CheckState::On);
    }
    y += 30;

    apply_chk("bsch-config-apply", L"配置备注", batch_sched_config_apply_);
    gui_.text_input("bsch-config", { rx, y, rw, y + 24 }, batch_sched_config_, L"Default");
    y += 32;

    if (!batch_sched_error_.empty()) {
        gui_.text_clipped({ lx, y, rw, y + 18 }, gui::widen(batch_sched_error_),
                          gui_.theme.err, gui_.font_small);
    }

    const bool any_apply = batch_sched_enabled_apply_ || batch_sched_times_apply_
                        || batch_sched_wd_apply_ || batch_sched_force_apply_
                        || batch_sched_close_apply_ || batch_sched_config_apply_;
    RECT ok_b{ card.right - 118, card.bottom - 40, card.right - 18, card.bottom - 14 };
    RECT cancel_b{ card.right - 206, card.bottom - 40, card.right - 126, card.bottom - 14 };
    if (gui_.button("bsch-cancel", cancel_b, L"取消", 0)) {
        show_batch_sched_ = false;
        batch_sched_error_.clear();
    }
    if (gui_.button("bsch-ok", ok_b, L"应用到已选", 1, !sched_selected_.empty() && any_apply)) {
        batch_sched_error_.clear();
        mj::Value new_times;
        if (batch_sched_times_apply_ && !sched_parse_times_text(batch_sched_times_, new_times)) {
            batch_sched_error_ = "时间格式无效，请输入如 04:00";
        } else {
            mj::Value live = snapshot_fields({ "schedules" });
            std::vector<mj::Value> updates;
            if (auto* sc = live.find("schedules"); sc && sc->is_object()) {
                if (auto* ent = sc->find("entries"); ent && ent->is_array()) {
                    for (const auto& orig : ent->items()) {
                        const std::string sid = orig.get_str("id", "");
                        if (sid.empty() || !sched_selected_.count(sid)) continue;
                        mj::Value e = orig;
                        bool changed = false;
                        if (batch_sched_enabled_apply_) {
                            e.set("enabled", batch_sched_enabled_);
                            changed = true;
                        }
                        if (batch_sched_times_apply_) {
                            e.set("times", new_times);
                            if (!new_times.items().empty()) {
                                int h = 4, m = 0;
                                if (sched_parse_hhmm(new_times.items()[0].as_string(), h, m)) {
                                    e.set("hour", (int64_t)h);
                                    e.set("min", (int64_t)m);
                                }
                            }
                            changed = true;
                        }
                        if (batch_sched_wd_apply_) {
                            mj::Value wd = mj::Value::array();
                            bool any = false;
                            for (int d = 0; d < 7; ++d) {
                                if (batch_sched_wd_[d]) { wd.push((int64_t)d); any = true; }
                            }
                            if (!any) for (int d = 0; d < 7; ++d) wd.push((int64_t)d);
                            e.set("weekdays", std::move(wd));
                            changed = true;
                        }
                        if (batch_sched_force_apply_) {
                            e.set("force_start", batch_sched_force_);
                            changed = true;
                        }
                        if (batch_sched_close_apply_) {
                            e.set("close_game_after", batch_sched_close_);
                            changed = true;
                        }
                        if (batch_sched_config_apply_) {
                            e.set("config", batch_sched_config_.empty() ? "Default" : batch_sched_config_);
                            changed = true;
                        }
                        if (changed) updates.push_back(std::move(e));
                    }
                }
            }
            if (updates.empty()) {
                batch_sched_error_ = "未找到可编辑的定时计划";
            } else {
                show_batch_sched_ = false;
                post_action([this, updates] {
                    int n = 0;
                    for (const auto& e : updates) if (hub_->upsert_schedule(e)) ++n;
                    refresh_snapshot();
                    set_notice("已批量更新 " + std::to_string(n) + " 条定时");
                }, "批量编辑定时");
            }
        }
    }
}

void AutoHubWindow::draw_core_download_overlay() {
    if (!show_core_download_) return;
    RECT cl = logical_client_rect();
    gui_.scrim(cl);

    const int W = 760, H = 520;
    const int cx = (cl.left + cl.right) / 2;
    const int cy = (cl.top + cl.bottom) / 2;
    RECT card{ cx - W / 2, cy - H / 2, cx + W / 2, cy + H / 2 };
    gui_.round_rect(card, gui_.theme.panel, gui_.theme.border, 10);

    gui_.text(card.left + 24, card.top + 14, L"下载核心", gui_.theme.text, gui_.font_hero);
    gui_.text(card.left + 24, card.top + 50, L"选择需要的游戏核心，下载完成后自动安装。",
              gui_.theme.dim, gui_.font_small);
    {
        const std::wstring tip = L"来源：GitHub 官方发行版";
        SIZE ts = gui_.text_size(tip, gui_.font_small);
        gui_.text(card.right - 24 - ts.cx, card.top + 52, tip, gui_.theme.faint, gui_.font_small);
    }
    if (gui_.button("cdl-close", { card.right - 88, card.top + 16, card.right - 16, card.top + 42 },
                    L"关闭", 0)) {
        show_core_download_ = false;
        return;
    }
    if (input_.vk == VK_ESCAPE) {
        show_core_download_ = false;
        return;
    }

    mj::Value snap = snapshot_fields({ "cores" });
    std::vector<mj::Value> cores;
    if (auto* c = snap.find("cores"); c && c->is_array()) cores = c->items();
    auto find_core = [&](const char* kind) {
        mj::Value empty;
        for (auto& c : cores) {
            if (c.get_str("kind", "") == kind) return c;
        }
        return empty;
    };
    std::map<std::string, UpdateInfo> upds;
    {
        std::lock_guard<std::mutex> lk(upd_mtx_);
        upds = update_infos_;
    }

    const int in_left = card.left + 24;
    const int in_right = card.right - 24;
    int cards_y = card.top + 78;
    const int dp = dl_progress_.load();
    if (dp >= 0) {
        RECT prog{ in_left, card.top + 68, in_right, card.top + 102 };
        gui_.round_rect(prog, gui_.theme.card_bg, gui_.theme.border, 4);
        std::string stage;
        { std::lock_guard<std::mutex> lk(msg_mtx_); stage = dl_stage_; }
        const bool measured = dp > 0 && dp < 100;
        std::wstring line = gui::widen(stage) + (measured ? L"  " + std::to_wstring(dp) + L"%" : L"…");
        gui_.text_clipped({ prog.left + 12, prog.top + 4, prog.right - 12, prog.top + 27 },
                          line, gui_.theme.primary, gui_.font_small);
        const int width = prog.right - prog.left - 24;
        if (width > 8) {
            const int span = measured ? width * dp / 100 + 1 : width / 4;
            const int x = prog.left + 12 + (measured ? 0 : int(GetTickCount64() / 4 % (width - span)));
            gui_.round_rect({ x, prog.top + 27, x + span, prog.top + 31 },
                            gui_.theme.primary, gui_.theme.primary, 1);
        }
        cards_y = prog.bottom + 10;
    } else {
        std::string notice;
        { std::lock_guard<std::mutex> lk(msg_mtx_); notice = core_msg_; }
        if (!notice.empty()) {
            gui_.text_clipped({ in_left, card.top + 70, in_right, card.top + 88 },
                              gui::widen(notice),
                              notice.find("失败") != std::string::npos ? gui_.theme.err : gui_.theme.ok,
                              gui_.font_small);
            cards_y = card.top + 96;
        }
    }

    struct CoreDef {
        const char* kind;
        const wchar_t* title;
        const wchar_t* desc;
    };
    const CoreDef defs[3] = {
        { "maa", L"MAA Core · 明日方舟", L"明日方舟自动化核心，支持日常、基建与肉鸽任务。" },
        { "maaend", L"MaaEnd Core · 终末地", L"终末地自动化核心，支持全套日常与活动任务。" },
        { "src", L"StarRailCopilot · 星穹铁道", L"星穹铁道自动化核心，支持每日、周常与模拟宇宙。" },
    };
    const int card_h = 116;
    const int gap = 10;
    const bool busy = dl_progress_.load() >= 0;
    for (int i = 0; i < 3; ++i) {
        RECT r{ in_left, cards_y + i * (card_h + gap), in_right, cards_y + i * (card_h + gap) + card_h };
        gui_.round_rect(r, gui_.theme.card_bg, gui_.theme.border, 8);
        const int mid = (r.top + r.bottom) / 2;

        mj::Value c = find_core(defs[i].kind);
        const bool has_core = c.is_object() && !c.get_str("id", "").empty();
        std::string ver = has_core ? c.get_str("version", "") : "";
        if (ver.empty() && has_core) ver = c.get_str("core_ver", "");
        const int tx = r.left + 24;
        gui_.text_clipped({ tx, r.top + 16, r.right - 170, r.top + 38 },
                          defs[i].title, gui_.theme.text, gui_.font_title);
        gui_.text_clipped({ tx, r.top + 40, r.right - 170, r.top + 58 },
                          defs[i].desc, gui_.theme.dim, gui_.font_small);

        std::wstring pill = has_core
            ? (ver.empty() ? std::wstring(L"已安装") : (L"已安装 " + gui::widen(ver)))
            : std::wstring(L"未安装");
        SIZE ps = gui_.text_size(pill, gui_.font_small);
        int pw = ps.cx + 18;
        RECT pill_r{ tx, r.top + 70, tx + pw, r.top + 92 };
        gui_.round_rect(pill_r, has_core ? gui_.theme.status_done : gui_.theme.warn_bg,
                        CLR_INVALID, 11);
        gui_.text_centered_clipped(pill_r, pill,
                                   has_core ? gui_.theme.ok : gui_.theme.warn_text,
                                   gui_.font_small);

        UpdateInfo ui = upds.count(defs[i].kind) ? upds[defs[i].kind] : UpdateInfo{};
        std::wstring meta;
        COLORREF meta_col = gui_.theme.dim;
        if (!ui.error.empty()) {
            meta = L"检查失败：" + gui::widen(ui.error);
            meta_col = gui_.theme.err;
        } else if (ui.ok) {
            if (ui.has_update) {
                meta = L"发现新版本 " + gui::widen(ui.latest);
                meta_col = gui_.theme.ok;
            } else if (has_core) {
                meta = L"已是最新版本";
            } else {
                meta = L"最新版本 " + gui::widen(ui.latest);
            }
        } else {
            meta = has_core ? L"点击右侧按钮检查更新" : L"点击右侧按钮下载并安装";
        }
        gui_.text_clipped({ pill_r.right + 10, r.top + 72, r.right - 168, r.top + 90 },
                          meta, meta_col, gui_.font_small);

        RECT btn{ r.right - 152, mid - 16, r.right - 16, mid + 16 };
        if (gui_.button((std::string("cdl-dl-") + defs[i].kind).c_str(), btn,
                        has_core ? L"检查并更新" : L"下载核心", has_core ? 0 : 1, !busy)) {
            std::string k = defs[i].kind;
            post_action([this, k] { action_auto_update(k); }, has_core ? "更新核心" : "下载核心");
        }
    }

    gui_.text(in_left, card.bottom - 28,
              L"下载完成后会自动安装并设为默认核心，已创建的执行器会同步使用。",
              gui_.theme.faint, gui_.font_small);
}


void AutoHubWindow::page_cores(RECT content) {
    mj::Value snap = snapshot_fields({ "cores", "executors" });
    std::vector<mj::Value> cores;
    if (auto* c = snap.find("cores"); c && c->is_array()) cores = c->items();
    mj::Value maa_core, end_core, src_core;
    for (auto& c : cores) {
        std::string k = c.get_str("kind", "");
        if (k == "maa") maa_core = c;
        else if (k == "maaend") end_core = c;
        else if (k == "src") src_core = c;
    }
    RECT bar{ content.left, content.top, content.right, content.top + 84 };
    gui_.panel(bar);
    int bx = bar.left + 14;
    if (gui_.button("core-check", { bx, bar.top + 8, bx + 116, bar.top + 32 }, L"🔄 检查更新", 1)) {
        post_action([this] { action_check_update(""); }, "检查更新");
    }
    bx += 126;
    if (gui_.button("core-pull-maa", { bx, bar.top + 8, bx + 168, bar.top + 32 },
                    (maa_core.get_str("id", "").empty() ? L"⬇ 下载核心 · MAA" : L"⬇ 更新核心 · MAA"), 1, dl_progress_.load() < 0)) {
        post_action([this] { action_auto_update("maa"); }, maa_core.get_str("id", "").empty() ? "下载核心" : "更新核心");
    }
    bx += 178;
    if (gui_.button("core-pull-end", { bx, bar.top + 8, bx + 178, bar.top + 32 },
                    (end_core.get_str("id", "").empty() ? L"⬇ 下载核心 · MaaEnd" : L"⬇ 更新核心 · MaaEnd"), 1, dl_progress_.load() < 0)) {
        post_action([this] { action_auto_update("maaend"); }, end_core.get_str("id", "").empty() ? "下载核心" : "更新核心");
    }
    bx += 188;
    if (gui_.button("core-pull-src", { bx, bar.top + 8, bx + 168, bar.top + 32 },
                    (src_core.get_str("id", "").empty() ? L"⬇ 下载核心 · SRC" : L"⬇ 更新核心 · SRC"), 1, dl_progress_.load() < 0)) {
        post_action([this] { action_auto_update("src"); }, src_core.get_str("id", "").empty() ? "下载核心" : "更新核心");
    }
    std::string notice;
    { std::lock_guard<std::mutex> lk(msg_mtx_); notice = core_msg_; }
    if (!notice.empty()) {
        gui_.text_clipped({ bar.left + 14, bar.top + 40, bar.right - 14, bar.top + 58 },
                          gui::widen(notice),
                          notice.find("失败") != std::string::npos ? gui_.theme.err : gui_.theme.ok,
                          gui_.font_small);
    }
    {
        std::wstring root_path = gui::widen(hub_->cores().cores_root());
        // 路径过长时保留尾部目录，把右侧策略说明完整留下（原先整行在括号中间被省略）
        std::wstring suffix = L"（核心随时更新，执行器自动复制最新核心；"
                              L"「自动更新」开启后按设置页策略自动处理）";
        int avail = (bar.right - 14) - (bar.left + 14);
        if (gui_.text_size(L"核心目录：" + root_path + suffix, gui_.font_small).cx > avail) {
            size_t p1 = root_path.find_last_of(L'\\');
            if (p1 != std::wstring::npos && p1 > 0) {
                size_t p2 = root_path.find_last_of(L'\\', p1 - 1);
                root_path = L"…" + root_path.substr(p2 == std::wstring::npos ? 0 : p2);
            }
        }
        std::wstring root = L"核心目录：" + root_path + suffix;
        gui_.text_clipped({ bar.left + 14, bar.top + 60, bar.right - 14, bar.top + 78 },
                          root, gui_.theme.dim, gui_.font_small);
    }

    int y = bar.bottom + 12;
    int dp = dl_progress_.load();
    if (dp >= 0) {
        RECT prog{ content.left, y, content.right, y + 32 };
        gui_.round_rect(prog, gui_.theme.card_bg, gui_.theme.border, 4);
        std::string stage;
        { std::lock_guard<std::mutex> lk(msg_mtx_); stage = dl_stage_; }
        const bool measured = dp > 0 && dp < 100;
        std::wstring line = gui::widen(stage) + (measured ? L"  " + std::to_wstring(dp) + L"%" : L"…");
        gui_.text_clipped({prog.left+14,y+4,prog.right-14,y+27},line,gui_.theme.primary,gui_.font_small);
        int width = prog.right - prog.left - 28;
        if (width > 8) {
            int span = measured ? width * dp / 100 + 1 : width / 4;
            int x = prog.left + 14 + (measured ? 0 : int(GetTickCount64() / 4 % (width - span)));
            gui_.round_rect({x,y+27,x+span,y+31},gui_.theme.primary,gui_.theme.primary,1);
        }
        y = prog.bottom + 10;
    }

    std::map<std::string, UpdateInfo> upds;
    {
        std::lock_guard<std::mutex> lk(upd_mtx_);
        upds = update_infos_;
    }

    int maa_exec_cnt = 0, end_exec_cnt = 0, src_exec_cnt = 0;
    std::string end_runtime_ver;
    std::string maa_runtime_ver;
    std::string src_runtime_ver;
    if (auto* exs = snap.find("executors"); exs && exs->is_array()) {
        for (auto& ex : exs->items()) {
            std::string k = ex.get_str("kind", "");
            std::string ev = ex.get_str("version", "");
            if (k == "maa") {
                ++maa_exec_cnt;
                if (maa_runtime_ver.empty() && !ev.empty()) maa_runtime_ver = ev;
            } else if (k == "maaend") {
                ++end_exec_cnt;
                if (end_runtime_ver.empty() && !ev.empty()) end_runtime_ver = ev;
            } else if (k == "src") {
                ++src_exec_cnt;
                if (src_runtime_ver.empty() && !ev.empty()) src_runtime_ver = ev;
            }
        }
    }

    RECT panel{ content.left, y, content.right, content.bottom };
    gui_.panel(panel, L"📦 当前核心版本");

    auto draw_core_card = [&](const char* kind_str, const wchar_t* title, const mj::Value& c,
                              int sync_cnt, const std::string& rt_ver, int cy, int ch) {
        RECT card{ panel.left + 14, cy, panel.right - 14, cy + ch };
        gui_.round_rect(card, gui_.theme.card_bg_soft, gui_.theme.border, 4);
        gui_.text(card.left + 14, card.top + 12, title, gui_.theme.primary, gui_.font_bold);

        std::string ck_btn = std::string("core-ck-") + kind_str;
        RECT ckb{ card.right - 104, card.top + 10, card.right - 14, card.top + 34 };
        if (gui_.button(ck_btn.c_str(), ckb, L"检查更新", 0)) {
            std::string k = kind_str;
            post_action([this, k] { action_check_update(k); }, "检查更新");
        }

        AppSettings live = hub_->app_settings();
        const std::string kind_key = kind_str;
        const std::vector<std::string> chans = kind_key == "maa"
            ? std::vector<std::string>{ "stable", "beta", "nightly" }
            : std::vector<std::string>{ "stable", "beta" };
        const std::vector<std::wstring> ch_labels = kind_key == "maa"
            ? std::vector<std::wstring>{ L"正式版", L"测试版", L"Nightly" }
            : std::vector<std::wstring>{ L"正式版", L"测试版" };
        const std::string cur_ch = live.update_channel_for(kind_key);
        int cur_ch_idx = 0;
        for (size_t i = 0; i < chans.size(); ++i) {
            if (chans[i] == cur_ch) { cur_ch_idx = (int)i; break; }
        }
        gui_.text(card.right - 542, card.top + 15, L"更新通道", gui_.theme.dim, gui_.font_small);
        int ch_hit = gui_.option_strip((std::string("core-channel-") + kind_str).c_str(),
                                       { card.right - 484, card.top + 10, card.right - 278, card.top + 34 },
                                       ch_labels, cur_ch_idx);
        if (ch_hit >= 0 && ch_hit != cur_ch_idx && ch_hit < (int)chans.size()) {
            const std::string nv = chans[(size_t)ch_hit];
            const bool ok = hub_->settings().update([&](AppSettings& s) {
                if (kind_key == "maa") s.update_channel_maa = nv;
                else s.update_channel_maaend = nv;
            });
            if (ok) {
                {
                    std::lock_guard<std::mutex> lk(upd_mtx_);
                    update_infos_.erase(kind_key);
                    update_info_ = UpdateInfo{};
                }
                startup_checked_ = false;
            }
            const std::wstring ch_label = ch_hit == 0 ? L"正式版"
                                       : ch_hit == 1 ? L"测试版" : L"Nightly";
            set_notice(ok ? ((kind_key == "maa" ? std::string("MAA") : std::string("MaaEnd"))
                             + " 更新通道已切换为 " + util::wide_to_utf8(ch_label))
                          : "设置保存失败：无法写入 settings.json");
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }

        // r28：「自动更新」开关 —— 读 live 设置渲染，变更当帧即落盘（线程安全 store.update）
        bool auto_on = (kind_key == "maa") ? live.update_auto_maa
                                           : live.update_auto_maaend;
        CheckState acs = auto_on ? CheckState::On : CheckState::Off;
        RECT aub{ card.right - 268, card.top + 10, card.right - 114, card.top + 34 };
        gui_.checkbox3((std::string("core-auto-") + kind_str).c_str(), aub, L"自动更新", acs);
        if ((acs == CheckState::On) != auto_on) {
            // 同步落盘：post_action 会让勾选状态在下一帧回到旧值（写盘回来才变），
            // 看起来就是「勾上→自己取消→过一会儿又勾上」。
            const bool now_on = (acs == CheckState::On);
            const std::string kk = kind_str;
            bool also_enabled = false;
            const bool ok = hub_->settings().update([&](AppSettings& s) {
                if (kk == "maa") s.update_auto_maa = now_on;
                else s.update_auto_maaend = now_on;
                // 只勾「自动更新」时代码路径还要求「自动下载」，用户看到的就是"开了也不动"。
                // 打开自动更新时顺手把下载/安装打开，才是「自动更新」该有的行为。
                if (now_on && (!s.update_auto_download || !s.update_auto_install)) {
                    s.update_auto_download = true;
                    s.update_auto_install = true;
                    also_enabled = true;
                }
            });
            set_notice(ok ? ((kk == "maa" ? std::string("MAA") : std::string("MaaEnd"))
                             + " 核心自动更新已" + (now_on ? "开启" : "关闭")
                             + (also_enabled ? "（已同时开启自动下载/自动安装）" : ""))
                           : "设置保存失败：无法写入 settings.json");
            if (now_on) startup_checked_ = false;   // 立刻安排一轮检查，不用等重启/6 小时
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }

        const bool has_core = c.is_object() && !c.get_str("id", "").empty();
        std::string ver = has_core ? c.get_str("version", "") : "";
        std::string core_ver = has_core ? c.get_str("core_ver", "") : "";
        if (core_ver.empty()) core_ver = rt_ver;
        std::string tag = has_core ? c.get_str("release_tag", "") : "";
        std::string path = has_core ? c.get_str("path", "") : "";

        int ly = card.top + 42;
        if (!has_core) {
            gui_.text(card.left + 14, ly, L"尚未安装此核心 — 请点击上方「下载核心」或导入", gui_.theme.warn, gui_.font);
        } else {
            if (std::string(kind_str) == "maaend") {
                std::wstring vline = L"发行包版本: " + gui::widen(ver.empty() ? "-" : ver);
                if (!tag.empty() && tag != ver) vline += L" (tag " + gui::widen(tag) + L")";
                gui_.text(card.left + 14, ly, vline, gui_.theme.text, gui_.font);
                gui_.text(card.left + 290, ly,
                          L"MaaEnd Core Ver: " + gui::widen(core_ver.empty() ? "-" : core_ver),
                          gui_.theme.primary, gui_.font_bold);
            } else {
                std::string mv = !core_ver.empty() ? core_ver : ver;
                gui_.text(card.left + 14, ly,
                          L"MaaCore Ver: " + gui::widen(mv.empty() ? "-" : mv),
                          gui_.theme.primary, gui_.font_bold);
            }
            ly += 26;

            UpdateInfo ui = upds.count(kind_str) ? upds[kind_str] : UpdateInfo{};
            std::wstring uline;
            COLORREF ucol = gui_.theme.dim;
            if (!ui.latest.empty() || !ui.error.empty()) {
                if (ui.ok) {
                    uline = L"上游最新: " + gui::widen(ui.latest);
                    if (!ui.source_name.empty()) uline += L"  (" + gui::widen(ui.source_name) + L")";
                    if (ui.asset_size > 0) {
                        wchar_t sz[32];
                        swprintf_s(sz, L"  %.1f MB", (double)ui.asset_size / (1024.0 * 1024.0));
                        uline += sz;
                    }
                    uline += ui.has_update ? L"  [发现新版本]" : L"  [已是最新]";
                    ucol = ui.has_update ? gui_.theme.ok : gui_.theme.dim;
                } else {
                    uline = L"更新检查失败: " + gui::widen(ui.error);
                    ucol = gui_.theme.err;
                }
            } else {
                uline = L"上游最新: 点击「检查更新」获取";
            }
            int umax_r = (ui.ok && ui.has_update && !ui.download_url.empty()) ? (card.right - 134) : (card.right - 14);
            gui_.text_clipped({ card.left + 14, ly, umax_r, ly + 20 }, uline, ucol, gui_.font_small);
            if (ui.ok && ui.has_update && !ui.download_url.empty()) {
                std::string pb_id = std::string("core-pull-one-") + kind_str;
                RECT pb{ card.right - 124, ly - 3, card.right - 14, ly + 21 };
                if (gui_.button(pb_id.c_str(), pb, has_core ? L"⬇ 更新核心" : L"⬇ 下载核心", 1, dl_progress_.load() < 0)) {
                    std::string k = kind_str;
                    post_action([this, k] { action_auto_update(k); }, has_core ? "更新核心" : "下载核心");
                }
            }
            ly += 24;

            gui_.text_clipped({ card.left + 14, ly, card.right - 14, ly + 18 },
                              L"核心路径: " + gui::widen(path), gui_.theme.dim, gui_.font_small);
            ly += 22;

            std::wstring sline = L"已同步执行器: " + std::to_wstring(sync_cnt)
                               + L" 个（核心更新后自动复制并重启同步）";
            gui_.text(card.left + 14, ly, sline, gui_.theme.ok, gui_.font_small);
        }
    };

    auto draw_src_core_card = [&](const mj::Value& c, int sync_cnt, const std::string& rt_ver, int cy, int ch) {
        RECT card{ panel.left + 14, cy, panel.right - 14, cy + ch };
        gui_.round_rect(card, gui_.theme.card_bg_soft, gui_.theme.border, 4);
        gui_.text(card.left + 14, card.top + 12, L"StarRailCopilot（崩坏：星穹铁道）",
                  gui_.theme.primary, gui_.font_bold);
        RECT ib{ card.right - 144, card.top + 10, card.right - 14, card.top + 34 };
        if (gui_.button("core-import-src", ib, L"导入/更换目录", 0, dl_progress_.load() < 0)) {
            std::string picked = browse_folder_or_config_dialog();
            if (!picked.empty()) {
                post_action([this, picked] {
                    if (dl_progress_.load() >= 0) return;
                    dl_progress_ = 0;
                    { std::lock_guard<std::mutex> lk(msg_mtx_); dl_stage_ = "导入 StarRailCopilot"; }
                    std::string id = hub_->cores().import_core("src", picked);
                    dl_progress_ = -1;
                    if (id.empty()) {
                        set_notice("导入失败：不是有效的 StarRailCopilot 目录（需包含 src.py、module/alas.py 与 toolkit/python.exe）");
                    } else {
                        hub_->cores().reload();
                        hub_->ensure_default_executors();
                        hub_->sync_executors_to_latest_core("src");
                        for (const auto& ex : hub_->executors())
                            if (ex.kind == "src") hub_->ensure_worker(ex.id);
                        set_notice("已导入 StarRailCopilot 核心：" + picked);
                    }
                    refresh_snapshot();
                }, "导入 StarRailCopilot");
            }
        }
        RECT ckb{ card.right - 252, card.top + 10, card.right - 152, card.top + 34 };
        if (gui_.button("core-ck-src", ckb, L"检查更新", 0)) {
            post_action([this] { action_check_update("src"); }, "检查更新");
        }
        AppSettings live = hub_->app_settings();
        const bool auto_on = live.update_auto_src;
        CheckState acs = auto_on ? CheckState::On : CheckState::Off;
        RECT aub{ card.right - 408, card.top + 10, card.right - 258, card.top + 34 };
        gui_.checkbox3("core-auto-src", aub, L"自动更新", acs);
        if ((acs == CheckState::On) != auto_on) {
            const bool now_on = (acs == CheckState::On);
            bool also_enabled = false;
            const bool ok = hub_->settings().update([&](AppSettings& s) {
                s.update_auto_src = now_on;
                if (now_on && (!s.update_auto_download || !s.update_auto_install)) {
                    s.update_auto_download = true;
                    s.update_auto_install = true;
                    also_enabled = true;
                }
            });
            set_notice(ok ? (std::string("SRC 核心自动更新已") + (now_on ? "开启" : "关闭")
                             + (also_enabled ? "（已同时开启自动下载/自动安装）" : ""))
                          : "设置保存失败：无法写入 settings.json");
            if (now_on) startup_checked_ = false;
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }
        const bool has_core = c.is_object() && !c.get_str("id", "").empty();
        std::string ver = has_core ? c.get_str("version", "") : "";
        if (ver.empty()) ver = rt_ver;
        std::string path = has_core ? c.get_str("path", "") : "";
        int ly = card.top + 42;
        if (!has_core) {
            gui_.text_clipped({ card.left + 14, ly, card.right - 14, ly + 20 },
                              L"尚未导入 StarRailCopilot 完整包（可直接在线下载，或导入含 toolkit/python.exe 的目录）",
                              gui_.theme.warn, gui_.font_small);
        } else {
            gui_.text(card.left + 14, ly, L"StarRailCopilot 版本: " + gui::widen(ver.empty() ? "-" : ver),
                      gui_.theme.text, gui_.font);
        }
        ly += 26;

        UpdateInfo ui = upds.count("src") ? upds["src"] : UpdateInfo{};
        std::wstring uline;
        COLORREF ucol = gui_.theme.dim;
        if (!ui.latest.empty() || !ui.error.empty()) {
            if (ui.ok) {
                uline = L"上游最新: " + gui::widen(ui.latest);
                if (!ui.source_name.empty()) uline += L"  (" + gui::widen(ui.source_name) + L")";
                if (ui.asset_size > 0) {
                    wchar_t sz[32];
                    swprintf_s(sz, L"  %.1f MB", (double)ui.asset_size / (1024.0 * 1024.0));
                    uline += sz;
                }
                uline += ui.has_update ? L"  [发现新版本]" : L"  [已是最新]";
                ucol = ui.has_update ? gui_.theme.ok : gui_.theme.dim;
            } else {
                uline = L"更新检查失败: " + gui::widen(ui.error);
                ucol = gui_.theme.err;
            }
        } else {
            uline = L"上游最新: 点击「检查更新」获取";
        }
        int umax_r = (ui.ok && ui.has_update && !ui.download_url.empty()) ? (card.right - 134) : (card.right - 14);
        gui_.text_clipped({ card.left + 14, ly, umax_r, ly + 20 }, uline, ucol, gui_.font_small);
        if (ui.ok && ui.has_update && !ui.download_url.empty()) {
            RECT pb{ card.right - 124, ly - 3, card.right - 14, ly + 21 };
            if (gui_.button("core-pull-one-src", pb, has_core ? L"⬇ 更新核心" : L"⬇ 下载核心", 1, dl_progress_.load() < 0)) {
                post_action([this] { action_auto_update("src"); }, has_core ? "更新核心" : "下载核心");
            }
        }
        ly += 24;
        if (has_core) {
            gui_.text_clipped({ card.left + 14, ly, card.right - 14, ly + 18 },
                              L"核心路径: " + gui::widen(path), gui_.theme.dim, gui_.font_small);
            ly += 22;
            gui_.text(card.left + 14, ly,
                      L"已同步执行器: " + std::to_wstring(sync_cnt) + L" 个（Python 桥接执行；核心更新后自动重启同步）",
                      gui_.theme.ok, gui_.font_small);
        }
    };

    int cy = panel.top + 38;
    const int card_h = 148;
    if (panel.bottom - cy >= card_h * 3 + 20) {
        draw_core_card("maa", L"MAA Core（明日方舟）", maa_core, maa_exec_cnt, maa_runtime_ver, cy, card_h);
        cy += card_h + 12;
        draw_core_card("maaend", L"MaaEnd Core（终末地）", end_core, end_exec_cnt, end_runtime_ver, cy, card_h);
        cy += card_h + 12;
        draw_src_core_card(src_core, src_exec_cnt, src_runtime_ver, cy, card_h);
    } else {
        int fit_h = (panel.bottom - cy - 22) / 3;
        if (fit_h < 96) fit_h = 96;
        int gap = 8;
        draw_core_card("maa", L"MAA Core（明日方舟）", maa_core, maa_exec_cnt, maa_runtime_ver, cy, fit_h);
        cy += fit_h + gap;
        draw_core_card("maaend", L"MaaEnd Core（终末地）", end_core, end_exec_cnt, end_runtime_ver, cy, fit_h);
        cy += fit_h + gap;
        draw_src_core_card(src_core, src_exec_cnt, src_runtime_ver, cy, fit_h);
    }
}

// ================================================================ 模拟器工厂页
static const char* emu_config_game_key(int index) {
    return index == 1 ? "arknights" : (index == 2 ? "starrail" : "endfield");
}
static int emu_config_game_index(const std::string& key) {
    return key == "arknights" ? 1 : (key == "starrail" ? 2 : (key == "endfield" ? 0 : -1));
}

void AutoHubWindow::draw_emulator_config_overlay() {
    if (!show_emulator_config_) return;
    // 新建/删除确认弹窗在配置窗口之上：让出画面，返回后继续显示配置窗口。
    if (show_new_emu_ || !emu_confirm_del_.empty()) return;
    RECT cl = logical_client_rect();
    gui_.scrim(cl);

    mj::Value snap = snapshot_fields({ "emulator_runtime", "emulators" });
    bool runtime_ready = false, template_ready = false;
    if (const auto* rt = snap.find("emulator_runtime"); rt && rt->is_object()) {
        runtime_ready = rt->get_bool("adb_ready", false) && rt->get_bool("core_ready", false);
        template_ready = rt->get_bool("template_ready", false);
    }
    if (debug_emu_config_ready_) { runtime_ready = true; template_ready = true; }
    const bool runtime_prepared = runtime_ready && template_ready;

    const int W = 880, H = 560;
    const int cx = (cl.left + cl.right) / 2;
    const int cy = (cl.top + cl.bottom) / 2;
    RECT card{ cx - W / 2, cy - H / 2, cx + W / 2, cy + H / 2 };
    gui_.round_rect(card, gui_.theme.panel, gui_.theme.border, 10);

    gui_.text(card.left + 24, card.top + 14, L"配置模拟器", gui_.theme.text, gui_.font_hero);
    gui_.text(card.left + 24, card.top + 48, L"先选择游戏，随后自动拉取游戏包并构建基础镜像。",
              gui_.theme.dim, gui_.font_small);
    if (gui_.button("emucfg-close", { card.right - 88, card.top + 16, card.right - 16, card.top + 42 },
                    L"关闭", 0) || input_.vk == VK_ESCAPE) {
        show_emulator_config_ = false;
        gui_.clear_focus();
        return;
    }

    std::string notice, pending, running_now, base_stage, base_error, base_game;
    {
        std::lock_guard<std::mutex> lk(msg_mtx_);
        notice = emu_msg_;
        pending = emu_management_pending_;
        running_now = action_now_;
        base_stage = emu_base_stage_;
        base_error = emu_base_error_;
        base_game = emu_base_game_;
    }
    bool base_busy = emu_base_busy_.load() || debug_emu_base_busy_;
    int base_prog = emu_base_busy_.load() ? emu_base_progress_.load()
                  : (debug_emu_base_busy_ ? debug_emu_base_progress_ : -1);
    if (debug_emu_base_busy_) { base_stage = debug_emu_base_stage_; base_game = "starrail"; }
    const bool management_idle = pending.empty() && !base_busy;
    const bool create_busy = pending.find("新实例") != std::string::npos
                          || running_now == "新建模拟器";

    int emu_n = 0;
    if (auto* arr = snap.find("emulators"); arr && arr->is_array()) {
        for (auto& em : arr->items()) {
            if (em.get_bool("is_base", false) || em.get_bool("frozen", false)) continue;
            ++emu_n;
        }
    }

    auto pill_width = [&](const std::wstring& t) {
        return (int)gui_.text_size(t, gui_.font_small).cx + 18;
    };
    auto draw_pill = [&](int x, int y, const std::wstring& t, COLORREF bg, COLORREF fg) {
        int pw = pill_width(t);
        RECT p{ x, y, x + pw, y + 22 };
        gui_.round_rect(p, bg, CLR_INVALID, 11);
        gui_.text_centered_clipped(p, t, fg, gui_.font_small);
    };

    const int inner_l = card.left + 24;
    const int inner_r = card.right - 24;

    // 第 1 步：选择游戏。选定即触发后续拉取与基础镜像构建。
    RECT s1{ inner_l, card.top + 72, inner_r, card.top + 72 + 78 };
    bool game_selected = emu_game_chosen_ && new_emu_game_ >= 0;
    gui_.round_rect(s1, gui_.theme.card_bg, game_selected ? gui_.theme.primary : gui_.theme.border, 8);
    RECT c1{ s1.left + 18, s1.top + 14, s1.left + 46, s1.top + 42 };
    gui_.round_rect(c1, game_selected ? gui_.theme.status_done : gui_.theme.primary_light,
                    game_selected ? gui_.theme.ok : gui_.theme.primary, 14);
    gui_.text_centered_clipped(c1, L"1", game_selected ? gui_.theme.ok : gui_.theme.accent_text,
                               gui_.font_bold);
    gui_.text(s1.left + 56, s1.top + 12, L"选择游戏", gui_.theme.text, gui_.font_title);
    std::vector<int> locked_games{ 0, 1, 2 };
    const int game = gui_.option_strip("emucfg-game",
                                       { s1.left + 150, s1.top + 8, s1.left + 500, s1.top + 34 },
                                       { L"终末地", L"明日方舟", L"星穹铁道" }, new_emu_game_,
                                       false, false, base_busy ? &locked_games : nullptr);
    if (game >= 0 && !base_busy) {
        const bool changed = game != new_emu_game_;
        const bool retry = !base_error.empty();
        new_emu_game_ = game;
        emu_game_chosen_ = true;
        game_selected = true;
        if (changed || !base_error.empty()) {
            std::lock_guard<std::mutex> lk(msg_mtx_);
            emu_base_error_.clear();
            if (!emu_base_busy_.load()) emu_base_stage_.clear();
            base_error.clear();
            if (!base_busy) base_stage.clear();
        }
        if (changed || retry) {
            const char* key = emu_config_game_key(game);
            if (!debug_emu_base_ready_ && hub_->emulators().default_base_id(key).empty()) {
                if (start_emu_base_build(key)) {
                    base_busy = true;
                    base_stage = "准备运行环境";
                    base_prog = -1;
                    base_game = key;
                    base_error.clear();
                }
            }
        }
    }
    const bool has_selection = emu_game_chosen_ && new_emu_game_ >= 0;
    const char* selected_key = has_selection ? emu_config_game_key(new_emu_game_) : "";
    const auto* selected_preset = has_selection ? EmulatorManager::find_game_preset(selected_key) : nullptr;
    if (has_selection) {
        int pw = pill_width(L"已选择");
        draw_pill(s1.right - 18 - pw, s1.top + 16, L"已选择", gui_.theme.status_done, gui_.theme.ok);
        std::wstring info = selected_preset
            ? (gui::widen(selected_preset->label) + L" · " + gui::widen(selected_preset->package) +
               L" · " + std::to_wstring(selected_preset->width) + L" × " +
               std::to_wstring(selected_preset->height))
            : std::wstring(L"已选择游戏");
        gui_.text_clipped({ s1.left + 150, s1.top + 42, s1.right - 110, s1.top + 62 },
                          info, gui_.theme.dim, gui_.font_small);
    } else {
        int pw = pill_width(L"未选择");
        draw_pill(s1.right - 18 - pw, s1.top + 16, L"未选择", gui_.theme.warn_bg, gui_.theme.warn_text);
        gui_.text_clipped({ s1.left + 150, s1.top + 42, s1.right - 110, s1.top + 62 },
                          L"点选一个游戏后自动下载游戏包，并构建可克隆的基础镜像。",
                          gui_.theme.dim, gui_.font_small);
    }

    bool has_base = false;
    if (has_selection) {
        if (auto* arr = snap.find("emulators"); arr && arr->is_array()) {
            for (auto& em : arr->items()) {
                const auto row = EmulatorInstance::from_json(em);
                if (row.game == selected_key && row.cloneable()) { has_base = true; break; }
            }
        }
        if (debug_emu_base_ready_) has_base = true;
    }
    base_busy = emu_base_busy_.load() || debug_emu_base_busy_;
    const bool building_this = has_selection && base_busy &&
        (debug_emu_base_busy_ || base_game.empty() || base_game == selected_key);
    const bool base_ready = has_selection && has_base && !base_busy;
    const bool base_failed = has_selection && !has_base && !base_busy && !base_error.empty();
    base_prog = emu_base_busy_.load() ? emu_base_progress_.load()
              : (debug_emu_base_busy_ ? debug_emu_base_progress_ : -1);

    // 第 2 步：拉取游戏并构建基础镜像
    RECT s2{ inner_l, s1.bottom + 10, inner_r, s1.bottom + 10 + 104 };
    const COLORREF s2border = base_failed ? gui_.theme.err
                              : (building_this ? gui_.theme.primary : gui_.theme.border);
    gui_.round_rect(s2, gui_.theme.card_bg, s2border, 8);
    RECT c2{ s2.left + 18, s2.top + 14, s2.left + 46, s2.top + 42 };
    const COLORREF c2bg = base_ready ? gui_.theme.status_done
                        : (base_failed ? gui_.theme.status_error
                        : (building_this ? gui_.theme.primary_light : gui_.theme.row_alt));
    const COLORREF c2fg = base_ready ? gui_.theme.ok
                        : (base_failed ? gui_.theme.err
                        : (building_this ? gui_.theme.accent_text : gui_.theme.faint));
    const COLORREF c2bd = base_ready ? gui_.theme.ok
                        : (base_failed ? gui_.theme.err
                        : (building_this ? gui_.theme.primary : gui_.theme.border));
    gui_.round_rect(c2, c2bg, c2bd, 14);
    gui_.text_centered_clipped(c2, L"2", c2fg, gui_.font_bold);
    gui_.text(s2.left + 56, s2.top + 12, L"拉取游戏并构建基础镜像", gui_.theme.text, gui_.font_title);
    {
        const wchar_t* st = L"等待选择";
        COLORREF bg = gui_.theme.warn_bg, fg = gui_.theme.warn_text;
        if (base_ready) { st = L"已完成"; bg = gui_.theme.status_done; fg = gui_.theme.ok; }
        else if (building_this) { st = L"构建中"; bg = gui_.theme.status_running; fg = gui_.theme.primary; }
        else if (base_failed) { st = L"失败"; bg = gui_.theme.status_error; fg = gui_.theme.err; }
        else if (has_selection) { st = L"准备中"; bg = gui_.theme.status_running; fg = gui_.theme.primary; }
        int pw = pill_width(st);
        draw_pill(s2.right - 18 - pw, s2.top + 14, st, bg, fg);
    }

    std::wstring d2;
    COLORREF d2col = gui_.theme.dim;
    if (!has_selection) {
        d2 = L"选择游戏后会自动拉取游戏包并构建基础镜像，无需手动放置安装包。";
    } else if (base_ready) {
        d2 = L"基础镜像已就绪；后续创建的实例直接共享其中的游戏本体。";
    } else if (building_this) {
        d2 = gui::widen(base_stage.empty() ? "准备中" : base_stage);
        if (base_prog > 0 && base_prog < 100) d2 += L"  " + std::to_wstring(base_prog) + L"%";
        else d2 += L"…";
        d2col = gui_.theme.primary;
    } else if (base_failed) {
        d2 = L"失败：" + gui::widen(base_error);
        d2col = gui_.theme.err;
    } else {
        d2 = L"正在准备拉取游戏包…";
        d2col = gui_.theme.primary;
    }
    gui_.text_clipped({ s2.left + 56, s2.top + 40, s2.right - (base_failed ? 136 : 24), s2.top + 62 },
                      d2, d2col, gui_.font_small);
    if (building_this) {
        const int bl = s2.left + 56, br = s2.right - 24;
        const int by = s2.top + 74;
        RECT track{ bl, by, br, by + 8 };
        gui_.round_rect(track, gui_.theme.row_alt, gui_.theme.border, 4);
        const int width = (br - bl) - 4;
        if (width > 8) {
            int span = 0, x = bl + 2;
            if (base_prog > 0 && base_prog < 100) {
                span = width * base_prog / 100 + 1;
            } else if (base_prog >= 100) {
                span = width;
            } else {
                span = width / 4;
                x += int(GetTickCount64() / 4 % (width - span));
            }
            gui_.round_rect({ x, by + 2, x + span, by + 6 },
                            gui_.theme.primary, gui_.theme.primary, 2);
        }
    } else if (base_failed) {
        if (gui_.button("emucfg-base-retry",
                        { s2.right - 110, s2.top + 48, s2.right - 18, s2.top + 78 },
                        L"重试", 0, !base_busy)) {
            start_emu_base_build(selected_key);
        }
    }

    // 第 3 步：创建模拟器实例（基础镜像就绪后展开）
    RECT s3{ inner_l, s2.bottom + 10, inner_r, card.bottom - 52 };
    const bool create_ready = has_selection && has_base && !base_busy;
    gui_.round_rect(s3, gui_.theme.card_bg, create_ready ? gui_.theme.primary : gui_.theme.border, 8);
    RECT c3{ s3.left + 18, s3.top + 14, s3.left + 46, s3.top + 42 };
    gui_.round_rect(c3, create_ready ? gui_.theme.primary_light : gui_.theme.row_alt,
                    create_ready ? gui_.theme.primary : gui_.theme.border, 14);
    gui_.text_centered_clipped(c3, L"3", create_ready ? gui_.theme.accent_text : gui_.theme.faint,
                               gui_.font_bold);
    gui_.text(s3.left + 56, s3.top + 12, L"创建模拟器实例", gui_.theme.text, gui_.font_title);
    {
        std::wstring st = create_ready ? L"可创建"
                        : (base_failed ? L"等待重试" : (has_selection ? L"等待构建" : L"等待上一步"));
        int pw = pill_width(st);
        draw_pill(s3.right - 18 - pw, s3.top + 14, st,
                  create_ready ? gui_.theme.status_done : gui_.theme.warn_bg,
                  create_ready ? gui_.theme.ok : gui_.theme.warn_text);
    }

    if (!create_ready) {
        gui_.text(s3.left + 56, s3.top + 54,
                  has_selection ? L"基础镜像就绪后，将在这里展开模拟器创建表单。"
                                : L"完成前两步后，即可在这里创建模拟器实例。",
                  gui_.theme.dim, gui_.font);
        gui_.text_clipped({ s3.left + 56, s3.top + 82, s3.right - 24, s3.top + 100 },
                          L"新实例共享基础镜像中的游戏本体，仅保存自己的账号与数据。",
                          gui_.theme.faint, gui_.font_small);
    } else {
        const int lx = s3.left + 56;
        const int fx = s3.left + 136;
        std::set<std::string> names;
        if (auto* arr = snap.find("emulators"); arr && arr->is_array()) {
            for (auto& entry : arr->items()) names.insert(entry.get_str("name", ""));
        }
        const std::string prefix = selected_preset ? selected_preset->label : std::string("Emulator");
        int suffix = 1;
        while (names.count(prefix + "-" + std::to_string(suffix))) ++suffix;
        const std::string suggested = prefix + "-" + std::to_string(suffix);
        const std::wstring hint = L"留空使用 " + gui::widen(suggested);

        const int name_top = s3.top + 42;
        gui_.text(lx, name_top + 6, L"实例名称", gui_.theme.dim, gui_.font_small);
        gui_.text_input("emucfg-name", { fx, name_top, fx + 300, name_top + 26 },
                        new_emu_name_, hint.c_str());
        if (selected_preset) {
            gui_.text(fx + 316, name_top + 6,
                      L"分辨率 " + std::to_wstring(selected_preset->width) + L" × " +
                      std::to_wstring(selected_preset->height),
                      gui_.theme.dim, gui_.font_small);
        }

        std::vector<int> cpu_vals{ 2, 4, 6, 8, 12, 16 };
        int cpu_idx = -1;
        for (size_t i = 0; i < cpu_vals.size(); ++i) if (cpu_vals[i] == new_emu_cpu_) cpu_idx = (int)i;
        if (cpu_idx < 0) { cpu_idx = (int)cpu_vals.size(); cpu_vals.push_back(new_emu_cpu_); }
        std::vector<std::wstring> cpu_opts;
        for (int v : cpu_vals) cpu_opts.push_back(std::to_wstring(v) + L" 核");
        std::vector<int> ram_vals{ 2048, 4096, 5120, 6144, 8192, 12288, 16384 };
        int ram_idx = -1;
        for (size_t i = 0; i < ram_vals.size(); ++i) if (ram_vals[i] == new_emu_ram_mb_) ram_idx = (int)i;
        if (ram_idx < 0) { ram_idx = (int)ram_vals.size(); ram_vals.push_back(new_emu_ram_mb_); }
        auto fmt_ram = [](int mb) -> std::wstring {
            return mb % 1024 == 0 ? (std::to_wstring(mb / 1024) + L" GB")
                                  : (std::to_wstring(mb) + L" MB");
        };
        std::vector<std::wstring> ram_opts;
        for (int v : ram_vals) ram_opts.push_back(fmt_ram(v));

        const int perf_top = s3.top + 76;
        gui_.text(lx, perf_top + 6, L"性能分配", gui_.theme.dim, gui_.font_small);
        const int csel = gui_.combo("emucfg-cpu",
                                    { fx, perf_top, fx + 104, perf_top + 24 },
                                    cpu_opts, cpu_idx);
        if (csel >= 0 && csel < (int)cpu_vals.size()) new_emu_cpu_ = cpu_vals[(size_t)csel];
        gui_.text(fx + 116, perf_top + 6, L"内存", gui_.theme.dim, gui_.font_small);
        const int rsel = gui_.combo("emucfg-ram",
                                    { fx + 160, perf_top, fx + 264, perf_top + 24 },
                                    ram_opts, ram_idx);
        if (rsel >= 0 && rsel < (int)ram_vals.size()) new_emu_ram_mb_ = ram_vals[(size_t)rsel];
        gui_.text_clipped({ fx + 280, perf_top + 6, s3.right - 24, perf_top + 20 },
                          L"创建时写入配置，启动后生效", gui_.theme.faint, gui_.font_small);

        gui_.text_clipped({ lx, s3.top + 108, s3.right - 24, s3.top + 126 },
                          gui::widen(prefix) + L" 基础镜像已包含游戏本体，新实例仅保存账号与数据。",
                          gui_.theme.text, gui_.font_small);
        gui_.text_clipped({ lx, s3.top + 128, s3.right - 24, s3.top + 146 },
                          L"创建后不自动绑定执行器，可在模拟器页继续配置 GPU、性能与绑定。",
                          gui_.theme.dim, gui_.font_small);

        if (create_busy) {
            std::wstring bl = !running_now.empty() ? (L"正在处理：" + gui::widen(running_now))
                                                   : gui::widen(pending);
            gui_.text_clipped({ lx, s3.top + 152, s3.right - 24, s3.top + 170 },
                              bl, gui_.theme.primary, gui_.font_small);
        } else if (!notice.empty()) {
            gui_.text_clipped({ lx, s3.top + 152, s3.right - 24, s3.top + 170 },
                              gui::widen(notice),
                              notice.find("失败") != std::string::npos ? gui_.theme.err : gui_.theme.ok,
                              gui_.font_small);
        }

        gui_.text_clipped({ lx, s3.bottom - 38, s3.right - 186, s3.bottom - 20 },
                          L"创建完成后可关闭窗口返回引导页。", gui_.theme.faint, gui_.font_small);
        RECT create_b{ s3.right - 18 - 150, s3.bottom - 44, s3.right - 18, s3.bottom - 14 };
        if (gui_.button("emucfg-create", create_b,
                        create_busy ? L"正在创建…" : L"创建模拟器实例", 1, management_idle)) {
            queue_emu_management(true, selected_key,
                                 new_emu_name_.empty() ? suggested : new_emu_name_,
                                 new_emu_cpu_, new_emu_ram_mb_);
            gui_.clear_focus();
        }
    }

    // 底部：不在这里放迁移；已有实例交回完整模拟器页管理
    const std::wstring foot = emu_n > 0
        ? (L"已有 " + std::to_wstring(emu_n) + L" 个模拟器实例，创建新实例不会影响现有实例。")
        : std::wstring(L"完成后可关闭窗口返回引导页。");
    gui_.text_clipped({ inner_l, card.bottom - 36, inner_r - (emu_n > 0 ? 136 : 0), card.bottom - 18 },
                      foot, gui_.theme.faint, gui_.font_small);
    if (emu_n > 0) {
        RECT mb{ inner_r - 126, card.bottom - 42, inner_r, card.bottom - 14 };
        if (gui_.button("emucfg-manage", mb, L"管理已有实例", 0)) {
            show_emulator_config_ = false;
            gui_.clear_focus();
            page_ = "emulators";
        }
    }
}


void AutoHubWindow::page_emulators(RECT content) {
    mj::Value snap = snapshot_fields({ "emulator_runtime", "emulators", "executors", "gpu_devices" });

    RECT bar{ content.left, content.top, content.right, content.top + 88 };
    gui_.panel(bar);

    bool runtime_ready = false;
    bool template_ready = false;
    if (const auto* rt = snap.find("emulator_runtime"); rt && rt->is_object()) {
        runtime_ready = rt->get_bool("adb_ready", false) && rt->get_bool("core_ready", false);
        template_ready = rt->get_bool("template_ready", false);
    }
    const bool create_ready = runtime_ready && template_ready;
    if (std::string launch_notice = hub_->emulators().take_launch_notice(); !launch_notice.empty()) {
        std::lock_guard<std::mutex> lk(msg_mtx_);
        emu_msg_ = std::move(launch_notice);
    }
    std::string notice, management_pending, running_now;
    {
        std::lock_guard<std::mutex> lk(msg_mtx_);
        notice = emu_msg_;
        management_pending = emu_management_pending_;
        running_now = action_now_;
    }
    const bool base_working = emu_base_busy_.load();
    const bool management_idle = management_pending.empty() && !base_working;
    const int bx = bar.left + 14;
    if (gui_.button("emu-refresh", { bx, bar.top + 8, bx + 68, bar.top + 32 },
                    L"刷新", 0, management_idle)) {
        if (!post_action([this] { gpu_info::devices(true); hub_->emulators().refresh_status(); }, "刷新模拟器状态")) {
            std::lock_guard<std::mutex> lk(msg_mtx_);
            emu_msg_ = "刷新失败：操作队列已满，请稍后重试";
        }
    }
    if (gui_.button("emu-deploy", { bx + 76, bar.top + 8, bx + 204, bar.top + 32 },
                    L"拉取并构建资源", create_ready ? 0 : 1, management_idle && !create_ready)) {
        queue_emu_management(false);
    }
    if (gui_.button("emu-create", { bx + 212, bar.top + 8, bx + 304, bar.top + 32 },
                    L"新建实例", create_ready ? 1 : 0, management_idle && create_ready)) {
        open_new_emu();
    }
    bool has_legacy_disks = false;
    if (auto* arr = snap.find("emulators"); arr && arr->is_array()) {
        for (auto& em : arr->items()) {
            if (!em.get_bool("is_base", false) && !em.get_bool("frozen", false) &&
                em.get_str("base_image_id", "").empty()) { has_legacy_disks = true; break; }
        }
    }
    if (gui_.button("emu-migrate-diff", { bx + 312, bar.top + 8, bx + 440, bar.top + 32 },
                    L"迁移为差分盘", 0, management_idle && has_legacy_disks)) {
        if (!post_action([this] {
                std::string err;
                int done = 0;
                auto list = hub_->emulators().list();
                for (const auto& inst : list) {
                    if (inst.is_base || inst.frozen || !inst.base_image_id.empty()) continue;
                    std::string e;
                    if (!hub_->emulators().migrate_to_diff(inst.id, e)) { err = e; break; }
                    ++done;
                }
                {
                    std::lock_guard<std::mutex> lk(msg_mtx_);
                    emu_msg_ = err.empty() ? ("已迁移 " + std::to_string(done) + " 个模拟器为差分盘")
                                           : ("迁移失败：" + err);
                }
                refresh_snapshot();
            }, "迁移为差分盘")) {
            std::lock_guard<std::mutex> lk(msg_mtx_);
            emu_msg_ = "迁移失败：操作队列已满，请稍后重试";
        }
    }

    const std::wstring status = base_working ? std::wstring(L"正在拉取游戏并构建基础镜像…")
        : !management_idle ? gui::widen(management_pending)
        : !running_now.empty() ? L"正在处理：" + gui::widen(running_now)
        : create_ready ? L"运行资源已就绪，可以新建模拟器实例。"
        : runtime_ready ? L"运行环境可运行；请先拉取并构建模板资源，再新建实例。"
                        : L"请先拉取并构建运行资源，完成后即可新建实例。";
    gui_.text_clipped({ bar.left + 14, bar.top + 40, bar.right - 14, bar.top + 58 },
                      status, (!management_idle || !running_now.empty()) ? gui_.theme.primary : gui_.theme.dim,
                      gui_.font_small);
    if (!notice.empty()) {
        gui_.text_clipped({ bar.left + 14, bar.top + 62, bar.right - 14, bar.top + 80 },
                          gui::widen(notice), notice.find("失败") != std::string::npos
                              ? gui_.theme.err : gui_.theme.ok, gui_.font_small);
    }

    int y = bar.bottom + 12;

    RECT panel{ content.left, y, content.right, content.bottom };
    gui_.panel(panel, L"自托管模拟器实例");

    std::vector<mj::Value> emus;
    if (auto* arr = snap.find("emulators"); arr && arr->is_array()) {
        for (auto& em : arr->items()) {
            if (em.get_bool("is_base", false) || em.get_bool("frozen", false)) continue;  // 基础镜像不显示在托管列表
            emus.push_back(em);
        }
    }
    std::vector<mj::Value> execs;
    if (auto* arr = snap.find("executors"); arr && arr->is_array()) execs = arr->items();
    std::vector<mj::Value> gpus;
    if (auto* arr = snap.find("gpu_devices"); arr && arr->is_array()) gpus = arr->items();

    int list_top = panel.top + 38;
    int row_h = 164;   // 四行：绑定执行器、模拟 GPU、性能分配与标题/规格
    gui_.begin_scroll({ panel.left + 10, list_top, panel.right - 10, panel.bottom - 10 },
                      (int)emus.size() * row_h + 10, scroll_["emus"]);
    int ry = list_top + 4 - (int)scroll_["emus"];
    if (emus.empty()) {
        gui_.text_clipped({ panel.left + 18, ry + 10, panel.right - 18, ry + 32 },
                  create_ready ? L"还没有模拟器实例。点「新建实例」创建独立的 Android 环境。"
                               : L"运行资源尚未准备。请先点击上方「拉取并构建资源」，完成后即可新建模拟器实例。",
                  gui_.theme.dim, gui_.font_small);
    }
    const int list_bottom = panel.bottom - 10;   // 与 begin_scroll 的裁剪区一致
    for (const auto& em : emus) {
        // 只跳过完全在上方、完全在下方才停；部分可见的卡片照常画，由裁剪区裁切。
        // 原来用「必须完整可见」做 break，滚动一格后首行顶部越界，整张列表就消失了。
        if (ry >= list_bottom) break;
        if (ry + row_h <= list_top) { ry += row_h; continue; }

        std::string id = em.get_str("id", "");
        std::string name = em.get_str("name", id);
        std::string state = em.get_str("state", "stopped");
        std::string serial = em.get_str("adb_serial", "");
        int cpu = (int)em.get_int("cpu_cores", 4);
        int ram = (int)em.get_int("ram_mb", 4096);
        int w = (int)em.get_int("width", 1280);
        int h = (int)em.get_int("height", 720);
        bool headless = em.get_bool("headless", false);
        const std::string game_key = em.get_str("game", "");
        const auto* game_preset = EmulatorManager::find_game_preset(game_key);
        std::string last_err = em.get_str("last_error", "");
        // 该实例是否有已受理但还没跑完的动作（点击当帧就能显示，不必等后台）
        std::string pending;
        {
            std::lock_guard<std::mutex> lk(msg_mtx_);
            auto pit = emu_pending_.find(id);
            if (pit != emu_pending_.end()) pending = pit->second;
        }
        const bool emu_busy = !pending.empty();

        // 卡片右侧留出滚动条槽（与列表滚动条隔 3px），避免滑块压卡片边框
        RECT card{ panel.left + 14, ry, panel.right - 20, ry + row_h - 8 };
        gui_.round_rect(card, gui_.theme.card_bg_soft, gui_.theme.border, 4);

        COLORREF dot = emu_busy ? gui_.theme.warn
                     : state == "running" ? gui_.theme.ok
                     : state == "starting" ? gui_.theme.warn
                     : state == "error" ? gui_.theme.err : gui_.theme.dim;
        gui_.round_rect({ card.left + 12, card.top + 16, card.left + 20, card.top + 24 },
                        dot, dot, 4);

        std::wstring st_txt = state == "running" ? L"运行中"
                            : state == "starting" ? L"启动中"
                            : state == "error" ? L"异常" : L"已停止";
        if (emu_busy) st_txt = L"处理中";
        gui_.text(card.left + 28, card.top + 10,
                  gui::widen(name) + L"  [" + st_txt + L"]",
                  gui_.theme.text, gui_.font_bold);

        // 卡片不再显示游戏标签（标签容易与实际绑定的执行器不一致，用户也无需关心）
        std::wstring spec = std::to_wstring(w) + L"x" + std::to_wstring(h)
                          + L"  |  " + std::to_wstring(cpu) + L"核/" +
                                (ram >= 1024 ? (std::to_wstring(ram / 1024) + L"GB")
                                             : (std::to_wstring(ram) + L"MB"))
                          + (headless ? L"  |  后台运行" : L"  |  带窗口");
        if (!last_err.empty()) spec += L"  |  " + gui::widen(last_err);
        // 规格/错误行位于按钮行下方 4px，可占满整卡宽度（原来被 card.right-220 提前截断）
        gui_.text_clipped({ card.left + 28, card.top + 40, card.right - 14, card.top + 60 },
                          spec, last_err.empty() ? gui_.theme.dim : gui_.theme.err, gui_.font_small);

        // 模拟器 ↔ 执行器绑定：单选，使用稳定 ID 且仅列出同游戏执行器（已错绑项保留便于解绑）。
        static constexpr char exec_key_prefix[] = "exec:";
        std::vector<std::wstring> bopts{ L"未绑定" };
        std::vector<std::string> bkeys{ "unbind" };
        std::wstring bound_names;
        int bidx = 0;
        for (const auto& ex : execs) {
            const std::string kind = ex.get_str("kind", "");
            const std::string want_game = Hub::expected_game_for_kind(kind);
            if (want_game.empty()) continue;
            const std::string xid = ex.get_str("id", "");
            if (xid.empty()) continue;
            const bool is_bound = (ex.get_str("emulator_id", "") == id);
            const bool same_game = game_key.empty() || want_game == game_key;
            if (!same_game && !is_bound) continue;
            std::wstring label_w = gui::widen(ex.get_str("label", xid));
            if (!same_game) label_w += L"·类型不匹配";
            bopts.push_back(std::move(label_w));
            bkeys.push_back(exec_key_prefix + xid);
            if (is_bound) {
                bound_names += (bound_names.empty() ? L"" : L"、") + gui::widen(ex.get_str("label", xid));
                if (bidx == 0) bidx = (int)bkeys.size() - 1;
            }
        }
        if (bidx >= (int)bopts.size()) bidx = 0;
        gui_.text(card.left + 28, card.top + 62, L"绑定执行器", gui_.theme.dim, gui_.font_small);
        int bsel = gui_.combo(("emu-bind-" + id).c_str(),
                              { card.left + 96, card.top + 58, card.left + 296, card.top + 82 },
                              bopts, bidx, L"", false, false, &bkeys);
        if (emu_busy) bsel = -1;   // 进行中不接受再次改绑，避免连点排两条相反的绑定
        const bool follow_on = em.get_bool("follow_executor", false);
        gui_.text_clipped({ card.left + 304, card.top + 62, card.right - 144, card.top + 82 },
                          emu_busy ? gui::widen(pending)
                                   : (bound_names.empty()
                                          ? std::wstring(L"未绑定：启动执行器时不会自动拉起模拟器")
                                          : (follow_on
                                                ? (L"已绑定 " + bound_names + L"：随执行器启停")
                                                : (L"已绑定 " + bound_names + L"：启动时自动拉起"))),
                          emu_busy ? gui_.theme.warn
                                   : (bound_names.empty() ? gui_.theme.dim : gui_.theme.primary),
                          gui_.font_small);
        CheckState fst = (follow_on && !bound_names.empty()) ? CheckState::On : CheckState::Off;
        if (gui_.checkbox3(("emu-follow-" + id).c_str(),
                           { card.right - 136, card.top + 60, card.right - 12, card.top + 80 },
                           L"随执行器启停", fst, nullptr, true,
                           !emu_busy && !bound_names.empty())) {
            const bool next_follow = fst == CheckState::On;
            post_emu_action(id, next_follow ? "已受理：开启随执行器启停…" : "已受理：关闭随执行器启停…",
                [this, id, name, next_follow] {
                    std::string err;
                    const bool ok = hub_->set_emulator_follow_executor(id, next_follow, err);
                    {
                        std::lock_guard<std::mutex> lk(msg_mtx_);
                        emu_pending_.erase(id);
                        emu_msg_ = ok ? (next_follow ? ("已开启 " + name + " 随执行器启停")
                                                     : ("已关闭 " + name + " 随执行器启停"))
                                      : ("设置随执行器启停失败：" + err);
                    }
                    refresh_snapshot();
                }, "设置随执行器启停");
        }
        if (bsel >= 0 && bsel < (int)bkeys.size() && bsel != bidx) {
            const bool do_bind = bsel > 0;
            const std::string target = do_bind
                ? bkeys[(size_t)bsel].substr(sizeof(exec_key_prefix) - 1)
                : std::string();
            post_emu_action(id, do_bind ? "已受理：绑定执行器…" : "已受理：解除绑定…",
                [this, id, target, name, do_bind] {
                    std::string err;
                    const bool ok = hub_->set_emulator_binding(id, target, err);
                    {
                        std::lock_guard<std::mutex> lk(msg_mtx_);
                        emu_pending_.erase(id);
                        if (ok && do_bind) {
                            emu_msg_ = "已把执行器绑定到 " + name;
                        } else if (ok) {
                            emu_msg_ = "已解除 " + name + " 的执行器绑定";
                        } else {
                            emu_msg_ = "绑定失败：" + err;
                        }
                    }
                    refresh_snapshot();
                }, do_bind ? "绑定执行器" : "解除绑定");
        }

        // 模拟器 GPU 指定：启动/重启时通过 ANGLE_PREFERRED_DEVICE 传给 MuMu VMM。
        // 终末地（endfield）实例禁用 Intel 显卡选项（MuMu ANGLE/Vulkan 下 Intel 驱动不兼容）。
        const std::string game_cur = em.get_str("game", "");
        const bool forbid_intel_gpu = gpu_info::game_forbids_intel_gpu(game_cur);
        std::vector<std::wstring> gopts{ L"自动选择" };
        std::vector<std::string> gnames{ "" };
        const std::string gpu_cur = em.get_str("gpu", "");
        int gidx = 0;
        for (const auto& gpu : gpus) {
            const std::string gn = gpu.get_str("name", "");
            if (gn.empty()) continue;
            const int64_t vendor = gpu.get_int("vendor_id", 0);
            const bool intel_gpu = vendor == 0x8086 || gpu_info::ascii_lower(gn).find("intel") != std::string::npos;
            if (forbid_intel_gpu && intel_gpu) continue;
            const std::string tl = gpu.get_str("type_label", "");
            gopts.push_back(gui::widen(gn) + (tl.empty() ? L"" : L"（" + gui::widen(tl) + L"）"));
            gnames.push_back(gn);
            if (gidx == 0 && gn == gpu_cur) gidx = (int)gnames.size() - 1;
        }
        const bool gpu_cur_blocked = forbid_intel_gpu && gpu_info::intel_gpu_forbidden(game_cur, gpu_cur);
        if (!gpu_cur.empty() && gidx == 0) {
            gopts.push_back(gui::widen(gpu_cur) + (gpu_cur_blocked ? L"（终末地不支持，请切换）" : L"（当前不可用）"));
            gnames.push_back(gpu_cur);
            gidx = (int)gnames.size() - 1;
        }
        gui_.text(card.left + 28, card.top + 90, L"模拟 GPU", gui_.theme.dim, gui_.font_small);
        int gsel = gui_.combo(("emu-gpu-" + id).c_str(),
                              { card.left + 96, card.top + 86, card.left + 456, card.top + 110 },
                              gopts, gidx);
        if (emu_busy) gsel = -1;
        const bool gpu_restart_required = em.get_bool("gpu_restart_required", false);
        const bool gpu_restart_suggested = em.get_bool("gpu_restart_suggested", false);
        if (gpu_cur_blocked || gpu_restart_required || gpu_restart_suggested) {
            gui_.text_clipped({ card.left + 464, card.top + 90, card.right - 12, card.top + 110 },
                              gpu_cur_blocked ? L"终末地不支持"
                                              : gpu_restart_required ? L"重启后生效" : L"可重启应用设置",
                              gpu_cur_blocked ? gui_.theme.warn : gui_.theme.primary, gui_.font_small);
        }
        if (gsel >= 0 && gsel != gidx) {
            const std::string target = gnames[(size_t)gsel];
            post_emu_action(id, "已受理：设置 GPU…",
                [this, id, target, name] {
                    std::string err;
                    const bool ok = hub_->emulators().set_gpu(id, target, err);
                    {
                        std::lock_guard<std::mutex> lk(msg_mtx_);
                        emu_pending_.erase(id);
                        if (ok) {
                            emu_msg_ = "已保存 " + name + " 的 GPU 设置：" +
                                       (target.empty() ? std::string("自动") : target);
                        } else {
                            emu_msg_ = "GPU 设置失败：" + err;
                        }
                    }
                    refresh_snapshot();
                }, "设置模拟器 GPU");
        }

        // 性能分配：CPU 核数 / 内存；运行中的实例重启后生效，停止状态下次启动生效。
        std::vector<int> cpu_vals{ 2, 4, 6, 8, 12, 16 };
        int cpu_idx = -1;
        for (size_t i = 0; i < cpu_vals.size(); ++i) if (cpu_vals[i] == cpu) cpu_idx = (int)i;
        if (cpu_idx < 0) { cpu_idx = (int)cpu_vals.size(); cpu_vals.push_back(cpu); }
        std::vector<std::wstring> cpu_opts;
        for (int v : cpu_vals) cpu_opts.push_back(std::to_wstring(v) + L" 核");
        std::vector<int> ram_vals{ 2048, 4096, 5120, 6144, 8192, 12288, 16384 };
        int ram_idx = -1;
        for (size_t i = 0; i < ram_vals.size(); ++i) if (ram_vals[i] == ram) ram_idx = (int)i;
        if (ram_idx < 0) { ram_idx = (int)ram_vals.size(); ram_vals.push_back(ram); }
        auto fmt_ram = [](int mb) -> std::wstring {
            return mb % 1024 == 0 ? (std::to_wstring(mb / 1024) + L" GB")
                                  : (std::to_wstring(mb) + L" MB");
        };
        std::vector<std::wstring> ram_opts;
        for (int v : ram_vals) ram_opts.push_back(fmt_ram(v));
        gui_.text(card.left + 28, card.top + 118, L"性能分配", gui_.theme.dim, gui_.font_small);
        int cpusel = gui_.combo(("emu-cpu-" + id).c_str(),
                                { card.left + 96, card.top + 114, card.left + 196, card.top + 138 },
                                cpu_opts, cpu_idx);
        int ramsel = gui_.combo(("emu-ram-" + id).c_str(),
                                { card.left + 204, card.top + 114, card.left + 304, card.top + 138 },
                                ram_opts, ram_idx);
        if (emu_busy) { cpusel = -1; ramsel = -1; }
        const bool perf_running = (state == "running");
        gui_.text_clipped({ card.left + 312, card.top + 118, card.right - 12, card.top + 138 },
                          L"改动" + std::wstring(perf_running ? L"后自动重启生效" : L"下次启动生效"),
                          gui_.theme.dim, gui_.font_small);
        if ((cpusel >= 0 && cpusel != cpu_idx) || (ramsel >= 0 && ramsel != ram_idx)) {
            const int next_cpu = (cpusel >= 0 && cpusel != cpu_idx) ? cpu_vals[(size_t)cpusel] : cpu;
            const int next_ram = (ramsel >= 0 && ramsel != ram_idx) ? ram_vals[(size_t)ramsel] : ram;
            post_emu_action(id, "已受理：设置性能分配…",
                [this, id, next_cpu, next_ram, name, perf_running] {
                    std::string err;
                    const bool ok = hub_->emulators().set_performance(id, next_cpu, next_ram, err);
                    bool restart_ok = true;
                    std::string restart_err;
                    if (ok && perf_running) {
                        restart_ok = hub_->emulators().restart(id, restart_err);
                    }
                    {
                        std::lock_guard<std::mutex> lk(msg_mtx_);
                        emu_pending_.erase(id);
                        if (ok) {
                            emu_msg_ = "已把 " + name + " 的性能设为 " + std::to_string(next_cpu)
                                     + " 核 / " + std::to_string(next_ram) + " MB"
                                     + (perf_running ? (restart_ok ? "（已重启应用）"
                                                                    : "（已保存，自动重启失败：" + restart_err + "）")
                                                     : "");
                        } else {
                            emu_msg_ = "性能设置失败：" + err;
                        }
                    }
                    refresh_snapshot();
                }, "设置模拟器性能");
        }

        int by = card.top + 7;   // 与标题/状态点同一中线（26px 按钮中心 card.top+20）
        int rx = card.right - 12;
        RECT del_b{ rx - 54, by, rx, by + 26 };
        rx = del_b.left - 8;
        RECT rst_b{ rx - 54, by, rx, by + 26 };
        rx = rst_b.left - 8;
        RECT act_b{ rx - 60, by, rx, by + 26 };

        RECT view_b{ act_b.left - 96, by, act_b.left - 8, by + 26 };
        bool can_view = (state == "running");
        bool viewing = (emu_preview_id_ == id);

        // 按预设提供入口；是否安装由后台 ADB 查询确认。
        if (game_preset && !game_preset->package.empty()) {
            RECT game_b{ view_b.left - 96, by, view_b.left - 8, by + 26 };
            if (gui_.button(("emu-game-" + id).c_str(), game_b, L"打开游戏", 0, can_view && !emu_busy)) {
                post_emu_action(id, "已受理：打开游戏…",
                    [this, id] {
                        std::string uerr, message, err;
                        const bool update_ok = hub_->ensure_emulator_game_latest(id, uerr);
                        const bool ok = update_ok && hub_->emulators().launch_game(id, message, err);
                        {
                            std::lock_guard<std::mutex> lk(msg_mtx_);
                            emu_pending_.erase(id);
                            emu_msg_ = !update_ok
                                ? ("游戏更新失败：" + uerr)
                                : (ok ? std::move(message) : ("打开游戏失败：" + err));
                        }
                    }, "打开游戏");
            }
        }
        if (gui_.button(("emu-view-" + id).c_str(), view_b,
                        viewing ? L"关闭画面" : L"显示画面", 0, can_view)) {
            if (viewing) stop_emu_preview();
            else start_emu_preview(id);
        }

        bool stopped_or_err = (state == "stopped" || state == "error");
        if (gui_.button(("emu-act-" + id).c_str(), act_b,
                        stopped_or_err ? L"▶ 启动" : L"■ 停止",
                        stopped_or_err ? 1 : 2, !emu_busy)) {
            const bool starting = stopped_or_err;
            post_emu_action(id, starting ? "已受理：启动中…" : "已受理：停止中…",
                [this, id, name, starting] {
                    std::string err;
                    const bool ok = starting ? hub_->emulators().start(id, err)
                                             : hub_->emulators().stop(id, err);
                    {
                        std::lock_guard<std::mutex> lk(msg_mtx_);
                        emu_pending_.erase(id);
                        if (!ok) {
                            emu_msg_ = std::string(starting ? "启动失败：" : "停止失败：") + err;
                        } else {
                            emu_msg_ = starting ? ("已发起启动 " + name + "，等待系统就绪…")
                                                : ("已停止 " + name);
                        }
                    }
                    refresh_snapshot();
                }, starting ? "启动模拟器" : "停止模拟器");
        }
        if (gui_.button(("emu-rst-" + id).c_str(), rst_b, L"重启", 0, !emu_busy)) {
            post_emu_action(id, "已受理：重启中…",
                [this, id, name] {
                    std::string err;
                    const bool ok = hub_->emulators().restart(id, err);
                    {
                        std::lock_guard<std::mutex> lk(msg_mtx_);
                        emu_pending_.erase(id);
                        emu_msg_ = ok ? ("已重启 " + name) : ("重启失败：" + err);
                    }
                    refresh_snapshot();
                }, "重启模拟器");
        }
        if (gui_.button(("emu-del-" + id).c_str(), del_b, L"删除", 2, !emu_busy)) {
            if (!bound_names.empty() || !stopped_or_err) {
                std::lock_guard<std::mutex> lk(msg_mtx_);
                emu_msg_ = "删除失败：请先停止实例并解除所有执行器绑定";
                if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
            } else {
                emu_confirm_del_ = id;
                emu_confirm_name_ = name;
                if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
            }
        }
        ry += row_h;
    }
    gui_.end_scroll();
    gui_.flush_combo_popup();
}


void AutoHubWindow::open_emulator_config() {
    new_emu_game_ = -1;
    new_emu_cpu_ = 4;
    new_emu_ram_mb_ = 5120;
    new_emu_name_.clear();
    emu_game_chosen_ = false;
    debug_emu_config_ready_ = false;
    debug_emu_base_ready_ = false;
    debug_emu_base_busy_ = false;
    debug_emu_base_progress_ = -1;
    debug_emu_base_stage_.clear();
    {
        std::lock_guard<std::mutex> lk(msg_mtx_);
        if (emu_management_pending_.empty()) emu_msg_.clear();
        if (emu_base_busy_.load() || !emu_base_error_.empty()) {
            const int idx = emu_config_game_index(emu_base_game_);
            if (idx >= 0) {
                new_emu_game_ = idx;
                emu_game_chosen_ = true;
            }
        }
    }
    gui_.clear_focus();
    show_emulator_config_ = true;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void AutoHubWindow::open_new_emu() {
    new_emu_game_ = 0;
    new_emu_cpu_ = 4;
    new_emu_ram_mb_ = 5120;
    new_emu_name_.clear();
    gui_.clear_focus();
    show_new_emu_ = true;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

bool AutoHubWindow::start_emu_base_build(const std::string& game) {
    if (game.empty()) return false;
    bool expected = false;
    if (!emu_base_busy_.compare_exchange_strong(expected, true)) return false;
    {
        std::lock_guard<std::mutex> lk(msg_mtx_);
        emu_base_game_ = game;
        emu_base_stage_ = "准备运行环境";
        emu_base_error_.clear();
    }
    emu_base_progress_ = -1;
    const bool queued = post_action([this, game] { run_emu_base_build(game); },
                                    "拉取游戏并构建基础镜像");
    if (!queued) {
        std::lock_guard<std::mutex> lk(msg_mtx_);
        emu_base_error_ = "操作队列已满，请稍后重试";
        emu_base_stage_.clear();
        emu_base_progress_ = -1;
        emu_base_busy_ = false;
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    return queued;
}

void AutoHubWindow::run_emu_base_build(const std::string& game) {
    {
        std::lock_guard<std::mutex> lock(msg_mtx_);
        emu_base_stage_ = "正在准备官方安装包与无账号基础镜像…";
        emu_base_error_.clear();
    }
    std::string err;
    bool ready = false;
    try {
        ready = hub_->build_clean_game_base(game, err, &emu_base_progress_);
        refresh_snapshot();
    } catch (const std::exception& e) { err = e.what(); }
    catch (...) { err = "构建基础镜像异常"; }
    {
        std::lock_guard<std::mutex> lock(msg_mtx_);
        emu_base_stage_ = ready ? "基础镜像已就绪" : "";
        emu_base_error_ = ready ? "" : err;
    }
    if (!ready) util::trace("[emu-base] build failed: " + err);
    emu_base_progress_ = -1;
    emu_base_busy_ = false;
}


bool AutoHubWindow::queue_emu_management(bool create, std::string game, std::string name,
                                        int cpu_cores, int ram_mb) {
    {
        std::lock_guard<std::mutex> lk(msg_mtx_);
        if (!emu_management_pending_.empty() || emu_base_busy_.load()) return false;
        emu_msg_.clear();
        emu_management_pending_ = create ? "已受理：正在准备新实例…" : "已受理：正在部署 MuMu 核心…";
    }
    const bool queued = post_action([this, create, game, name, cpu_cores, ram_mb] {
        std::string message;
        const std::string failure = create ? "创建失败：" : "部署失败：";
        try {
            auto& manager = hub_->emulators();
            std::string err;
            if (create) {
                EmulatorInstance instance;
                manager.load();
                const bool ready = game != "arknights" || !manager.default_base_id(game).empty() ||
                                   hub_->build_clean_game_base(game, err);
                if (ready && manager.create(game, name, instance, err, cpu_cores, ram_mb)) {
                    message = (!instance.base_image_id.empty()
                               ? "已基于基础镜像创建 " + instance.name + "，请自行安装/登录游戏。"
                               : "已创建 " + instance.name + "，请自行安装游戏。");
                } else {
                    message = failure + err;
                }
            } else if (manager.deploy(err)) {
                message = "MuMu 核心与模板已部署。";
            } else {
                message = failure + err;
            }
        } catch (const std::exception& e) {
            message = failure + e.what();
        } catch (...) {
            message = failure + "未知错误";
        }
        {
            std::lock_guard<std::mutex> lk(msg_mtx_);
            emu_msg_ = std::move(message);
            emu_management_pending_.clear();
        }
    }, create ? "新建模拟器" : "部署 MuMu 核心");
    if (!queued) {
        std::lock_guard<std::mutex> lk(msg_mtx_);
        emu_management_pending_.clear();
        emu_msg_ = create ? "创建失败：操作队列已满，请稍后重试"
                          : "部署失败：操作队列已满，请稍后重试";
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    return queued;
}

void AutoHubWindow::draw_emu_management_overlay(RECT client) {
    if (!show_new_emu_ && emu_confirm_del_.empty()) return;
    gui_.scrim(client);
    constexpr int W = 424, H = 272;
    const int x = (client.left + client.right - W) / 2;
    const int y = (client.top + client.bottom - H) / 2;
    RECT card{ x, y, x + W, y + H };
    gui_.round_rect(card, gui_.theme.panel, gui_.theme.border, 6);
    RECT ok{ card.right - (show_new_emu_ ? 116 : 144), card.bottom - 42,
             card.right - 16, card.bottom - 14 };
    RECT cancel{ ok.left - 90, ok.top, ok.left - 8, ok.bottom };
    if (show_new_emu_) {
        gui_.text(x + 16, y + 14, L"新建模拟器实例", gui_.theme.text, gui_.font_title);
        gui_.text(x + 16, y + 51, L"游戏预设", gui_.theme.dim, gui_.font_small);
        const int game = gui_.option_strip("newemu-game", { x + 86, y + 45, card.right - 16, y + 72 },
                                           { L"终末地", L"明日方舟", L"星穹铁道" }, new_emu_game_);
        if (game >= 0) new_emu_game_ = game;
        const char* key = new_emu_game_ == 0 ? "endfield"
                         : (new_emu_game_ == 1 ? "arknights" : "starrail");
        const auto* preset = EmulatorManager::find_game_preset(key);
        const std::string prefix = preset->label;
        std::set<std::string> names;
        {
            std::lock_guard<std::mutex> lk(snap_mtx_);
            if (const auto* entries = snap_.find("emulators"); entries && entries->is_array()) {
                for (const auto& entry : entries->items()) names.insert(entry.get_str("name", ""));
            }
        }
        int suffix = 1;
        while (names.count(prefix + "-" + std::to_string(suffix))) ++suffix;
        bool has_base = false;
        {
            std::lock_guard<std::mutex> lk(snap_mtx_);
            if (const auto* entries = snap_.find("emulators"); entries && entries->is_array()) {
                for (const auto& entry : entries->items()) {
                    const auto row = EmulatorInstance::from_json(entry);
                    if (row.game == key && row.cloneable()) { has_base = true; break; }
                }
            }
        }
        const std::string suggested = prefix + "-" + std::to_string(suffix);
        const std::wstring hint = L"留空使用 " + gui::widen(suggested);
        gui_.text(x + 16, y + 85, L"实例名称", gui_.theme.dim, gui_.font_small);
        gui_.text_input("newemu-name", { x + 86, y + 79, card.right - 16, y + 106 },
                        new_emu_name_, hint.c_str());

        // 性能分配：新建实例时直接写入 .nemu 的 CPU / 内存配置。
        std::vector<int> cpu_vals{ 2, 4, 6, 8, 12, 16 };
        int cpu_idx = -1;
        for (size_t i = 0; i < cpu_vals.size(); ++i) if (cpu_vals[i] == new_emu_cpu_) cpu_idx = (int)i;
        if (cpu_idx < 0) { cpu_idx = (int)cpu_vals.size(); cpu_vals.push_back(new_emu_cpu_); }
        std::vector<std::wstring> cpu_opts;
        for (int v : cpu_vals) cpu_opts.push_back(std::to_wstring(v) + L" 核");
        std::vector<int> ram_vals{ 2048, 4096, 5120, 6144, 8192, 12288, 16384 };
        int ram_idx = -1;
        for (size_t i = 0; i < ram_vals.size(); ++i) if (ram_vals[i] == new_emu_ram_mb_) ram_idx = (int)i;
        if (ram_idx < 0) { ram_idx = (int)ram_vals.size(); ram_vals.push_back(new_emu_ram_mb_); }
        auto fmt_ram = [](int mb) -> std::wstring {
            return mb % 1024 == 0 ? (std::to_wstring(mb / 1024) + L" GB")
                                  : (std::to_wstring(mb) + L" MB");
        };
        std::vector<std::wstring> ram_opts;
        for (int v : ram_vals) ram_opts.push_back(fmt_ram(v));
        gui_.text(x + 16, y + 134, L"性能分配", gui_.theme.dim, gui_.font_small);
        const int csel = gui_.combo("newemu-cpu", { x + 86, y + 127, x + 230, y + 153 },
                                    cpu_opts, cpu_idx);
        if (csel >= 0 && csel < (int)cpu_vals.size()) new_emu_cpu_ = cpu_vals[(size_t)csel];
        gui_.text(x + 240, y + 134, L"内存", gui_.theme.dim, gui_.font_small);
        const int rsel = gui_.combo("newemu-ram", { x + 282, y + 127, card.right - 16, y + 153 },
                                    ram_opts, ram_idx);
        if (rsel >= 0 && rsel < (int)ram_vals.size()) new_emu_ram_mb_ = ram_vals[(size_t)rsel];

        gui_.text(x + 16, y + 162,
                  has_base ? L"基于已冻结的基础镜像克隆（独立副本，请自行安装/登录游戏）。"
                           : (std::string(key) == "arknights" ? L"先构建无账号的基础镜像，再创建独立实例。"
                                                               : L"创建纯净的独立 Android 实例，不含游戏，请自行安装。"),
                  gui_.theme.text, gui_.font_small);
        gui_.text_clipped({ x + 16, y + 188, card.right - 16, y + 208 },
                  L"分辨率 " + std::to_wstring(preset->width) + L" × " +
                  std::to_wstring(preset->height) + L"；性能在实例启动时生效，不自动绑定执行器。",
                  gui_.theme.dim, gui_.font_small);
        if (gui_.button("newemu-cancel", cancel, L"取消", 0) || input_.vk == VK_ESCAPE) {
            show_new_emu_ = false;
            gui_.clear_focus();
        } else if (gui_.button("newemu-ok", ok, L"确认创建", 1)) {
            // Return to the page so both queue rejection and async results are visible.
            show_new_emu_ = false;
            queue_emu_management(true, key, new_emu_name_.empty() ? suggested : new_emu_name_,
                                 new_emu_cpu_, new_emu_ram_mb_);
        }
        gui_.flush_combo_popup();
    } else {
        gui_.text(x + 16, y + 14, L"确认删除模拟器", gui_.theme.text, gui_.font_title);
        gui_.text_clipped({ x + 16, y + 48, card.right - 16, y + 76 },
                          gui::widen(emu_confirm_name_), gui_.theme.text, gui_.font_bold);
        gui_.text(x + 16, y + 87, L"请先停止实例并解除所有执行器绑定。", gui_.theme.text, gui_.font_small);
        gui_.text(x + 16, y + 112, L"实例数据将移入回收区，不会永久删除。", gui_.theme.dim, gui_.font_small);
        if (gui_.button("delemu-cancel", cancel, L"取消", 0) || input_.vk == VK_ESCAPE) {
            emu_confirm_del_.clear();
        } else if (gui_.button("delemu-ok", ok, L"确认移入回收区", 2)) {
            const std::string id = emu_confirm_del_, name = emu_confirm_name_;
            emu_confirm_del_.clear();
            post_emu_action(id, "已受理：正在移入回收区…", [this, id, name] {
                std::string err;
                bool ok = false;
                try {
                    ok = hub_->remove_emulator(id, err);
                } catch (const std::exception& e) {
                    err = e.what();
                } catch (...) {
                    err = "未知错误";
                }
                std::lock_guard<std::mutex> lk(msg_mtx_);
                emu_pending_.erase(id);
                emu_msg_ = ok ? ("已将 " + name + " 移入回收区") : "删除失败：" + err;
            }, "删除模拟器");
        }
    }
    // WM_PAINT consumes input; config changes on the closing click must repaint the page.
    if (!show_new_emu_ && emu_confirm_del_.empty() && hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

// ---------------------------------------------------------------- 模拟器画面预览
// 预览抓帧：直接用 PNG（实测 1280x720 下 PNG 约 177ms，raw 约 310ms），
// 全程走管道不落盘；解码用 GDI+，失败返回 false，界面保持上一帧。
static bool emu_decode_png(const char* data, size_t size,
                           std::vector<unsigned char>& bgra, int& out_w, int& out_h) {
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!mem) return false;
    if (void* dst = GlobalLock(mem)) {
        memcpy(dst, data, size);
        GlobalUnlock(mem);
    }
    IStream* stream = nullptr;
    if (CreateStreamOnHGlobal(mem, TRUE, &stream) != S_OK) {
        GlobalFree(mem);
        return false;
    }
    Gdiplus::Bitmap bmp(stream, FALSE);
    if (bmp.GetLastStatus() != Gdiplus::Ok) {
        stream->Release();
        return false;
    }
    const int w = (int)bmp.GetWidth(), h = (int)bmp.GetHeight();
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) {
        stream->Release();
        return false;
    }
    Gdiplus::Rect rect(0, 0, w, h);
    Gdiplus::BitmapData bd{};
    if (bmp.LockBits(&rect, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) != Gdiplus::Ok) {
        stream->Release();
        return false;
    }
    bgra.resize((size_t)w * (size_t)h * 4);
    for (int y = 0; y < h; ++y) {
        const unsigned char* row = (const unsigned char*)bd.Scan0 + (ptrdiff_t)y * bd.Stride;
        unsigned char* dst = bgra.data() + (size_t)y * (size_t)w * 4;
        memcpy(dst, row, (size_t)w * 4);
        for (int x = 0; x < w; ++x) dst[x * 4 + 3] = 255;   // 抓屏不需要 alpha
    }
    bmp.UnlockBits(&bd);
    stream->Release();
    out_w = w;
    out_h = h;
    return true;
}

static bool emu_capture_bgra(const std::string& adb, const std::string& serial,
                             std::vector<unsigned char>& bgra, int& out_w, int& out_h) {
    if (adb.empty() || serial.empty()) return false;
    const std::wstring cmd = L"\"" + util::utf8_to_wide(adb) + L"\" -s " +
                             util::utf8_to_wide(serial) + L" exec-out screencap -p";
    std::string png, err_out;
    if (!util::run_capture(cmd, png, 4000, &err_out) || png.size() < 64) return false;
    return emu_decode_png(png.data(), png.size(), bgra, out_w, out_h);
}

// ---------------------------------------------------------------- scrcpy 预览通道
// 优先读取数据目录内的工具；兼容旧随包布局和 winget 安装。
std::string AutoHubWindow::find_scrcpy_exe() {
    const std::string in_data = util::data_sub("tools") + "\\scrcpy\\scrcpy.exe";
    if (util::file_exists(in_data)) return in_data;
    const std::string bundled = util::exe_dir() + "\\tools\\scrcpy\\scrcpy.exe";
    if (util::file_exists(bundled)) return bundled;
    // winget 安装位置：%LOCALAPPDATA%\Microsoft\WinGet\Packages\Genymobile.scrcpy_*\scrcpy-win*\scrcpy.exe
    const char* local = getenv("LOCALAPPDATA");
    if (!local) return {};
    const std::string base = std::string(local) + "\\Microsoft\\WinGet\\Packages";
    WIN32_FIND_DATAA fd{};
    HANDLE h = FindFirstFileA((base + "\\Genymobile.scrcpy_*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::string found;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        WIN32_FIND_DATAA fd2{};
        HANDLE h2 = FindFirstFileA((base + "\\" + fd.cFileName + "\\scrcpy-win*").c_str(), &fd2);
        if (h2 == INVALID_HANDLE_VALUE) continue;
        do {
            if (!(fd2.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            const std::string cand = base + "\\" + fd.cFileName + "\\" + fd2.cFileName + "\\scrcpy.exe";
            if (util::file_exists(cand)) { found = cand; break; }
        } while (FindNextFileA(h2, &fd2));
        FindClose(h2);
        if (!found.empty()) break;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return found;
}

bool AutoHubWindow::start_emu_scrcpy(const std::string& id, const std::string& serial) {
    const std::string scrcpy = find_scrcpy_exe();
    util::trace("scrcpy exe=" + (scrcpy.empty() ? std::string("<none>") : scrcpy) + " serial=" + serial);
    if (scrcpy.empty() || serial.empty()) return false;
    const std::string adb = hub_->emulators().adb_path();
    if (adb.empty()) return false;
    const auto wd = util::utf8_to_wide(util::runtime_dir());
    const auto temp = util::utf8_to_wide(util::runtime_temp_dir());
    if (wd.empty() || temp.empty()) {
        util::trace("scrcpy runtime or temp directory unavailable");
        return false;
    }
    const auto adb_exe = util::utf8_to_wide(adb);
    if (adb_exe.empty()) return false;
    auto env = util::make_env_block(L"", temp, adb_exe);
    if (env.empty()) {
        util::trace("scrcpy could not clone child environment");
        return false;
    }
    stop_emu_scrcpy();

    emu_scrcpy_title_ = "AutoHub 画面 · " + id;
    // 独立窗口：SDL 会在视频就绪时自己改窗口尺寸，塞进子窗口反而被它改回最小尺寸
    // 位置要稳：主窗口最小化到托盘时 GetWindowRect 是 -32000 之类的离屏坐标，
    // 直接照搬会把 scrcpy 窗口开到屏幕外，看起来就是「点了没画面」。
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int ww = work.right - work.left, wh = work.bottom - work.top;
    RECT wr{};
    const bool main_visible = hwnd_ && !IsIconic(hwnd_) && GetWindowRect(hwnd_, &wr) &&
                              wr.left > -10000 && wr.right - wr.left > 200;
    int pw = 0, ph = 0, px = 0, py = 0;
    if (main_visible) {
        pw = (wr.right - wr.left) * 3 / 4;
        ph = pw * 9 / 16;
        px = wr.left + ((wr.right - wr.left) - pw) / 2;
        py = wr.top + ((wr.bottom - wr.top) - ph) / 2;
    } else {
        pw = ww * 2 / 3;
        ph = pw * 9 / 16;
        px = work.left + (ww - pw) / 2;
        py = work.top + (wh - ph) / 2;
    }
    if (pw > ww - 40) { pw = ww - 40; ph = pw * 9 / 16; }
    if (ph > wh - 80) { ph = wh - 80; pw = ph * 16 / 9; }
    px = (std::max)((int)work.left + 8, (std::min)(px, (int)work.right - pw - 8));
    py = (std::max)((int)work.top + 8, (std::min)(py, (int)work.bottom - ph - 8));
    // 键盘显式走 SDK 文本事件：避免默认物理键盘/组合键模式在游戏输入框里
    // 中途触发全选或清空已输入内容；关闭剪贴板自动同步避免覆盖本机剪贴板。
    std::wstring cmd = L"\"" + util::utf8_to_wide(scrcpy) + L"\" -s " + util::utf8_to_wide(serial) +
                       L" --no-audio --window-title \"" + util::utf8_to_wide(emu_scrcpy_title_) + L"\"" +
                       L" --keyboard=sdk --prefer-text --no-clipboard-autosync" +
                       L" --max-fps 30 --video-bit-rate 4M" +
                       L" --window-width " + std::to_wstring(pw) +
                       L" --window-height " + std::to_wstring(ph) +
                       L" --window-x " + std::to_wstring(px) +
                       L" --window-y " + std::to_wstring(py);
    // scrcpy 不需要被驱动，但要能看到它为什么退出：stderr 落到 state\scrcpy-<id>.log
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmdline(cmd.begin(), cmd.end());
    cmdline.push_back(0);
    const DWORD flags = CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT;

    const std::wstring log_path =
        util::utf8_to_wide(util::data_sub("state") + "\\" + util::worker_data_key("scrcpy", id) + ".log");
    SECURITY_ATTRIBUTES inherit{ sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };
    HANDLE log = CreateFileW(log_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit,
                             OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (log != INVALID_HANDLE_VALUE && (!util::ordinary_file_handle(log) || !SetEndOfFile(log))) {
        CloseHandle(log);
        log = INVALID_HANDLE_VALUE;
    }
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             &inherit, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (nul == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
        util::trace("scrcpy could not open NUL err=" + std::to_string(err));
        return false;
    }
    si.dwFlags |= STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = log == INVALID_HANDLE_VALUE ? nul : log;
    si.hStdInput = nul;
    const BOOL started = CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, TRUE,
                                        flags, env.data(), wd.c_str(), &si, &pi);
    const DWORD start_error = started ? ERROR_SUCCESS : GetLastError();
    if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
    CloseHandle(nul);
    if (!started) {
        util::trace("scrcpy CreateProcess failed err=" + std::to_string(start_error));
        return false;
    }
    CloseHandle(pi.hThread);
    // 挂进统一 Job：AutoHub 退出（含崩溃）时 scrcpy 一起结束，不留孤儿窗口
    if (HANDLE job = util::child_job()) AssignProcessToJobObject(job, pi.hProcess);
    emu_scrcpy_proc_ = pi.hProcess;
    util::trace("scrcpy spawned pid=" + std::to_string((unsigned long)pi.dwProcessId));
    emu_scrcpy_run_ = true;
    emu_scrcpy_watch_ = std::thread([this] {
        // 全局红线 REQ-258：预览窗口不得强制置前或抢占用户焦点，只等待进程退出。
        while (emu_scrcpy_run_) {
            if (!emu_scrcpy_proc_ || WaitForSingleObject(emu_scrcpy_proc_, 0) != WAIT_TIMEOUT) {
                if (hwnd_) PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
                break;
            }
            Sleep(50);   // 短睡：关闭预览时 join 才不会卡住 UI
        }
    });
    return true;
}

void AutoHubWindow::stop_emu_scrcpy() {
    emu_scrcpy_run_ = false;
    if (emu_scrcpy_watch_.joinable()) emu_scrcpy_watch_.join();
    if (emu_scrcpy_proc_) {
        if (WaitForSingleObject(emu_scrcpy_proc_, 0) == WAIT_TIMEOUT) TerminateProcess(emu_scrcpy_proc_, 0);
        CloseHandle(emu_scrcpy_proc_);
        emu_scrcpy_proc_ = nullptr;
    }
    emu_scrcpy_title_.clear();
}

void AutoHubWindow::start_emu_preview(const std::string& id) {
    stop_emu_preview();
    EmulatorInstance inst;
    if (!hub_->emulators().get(id, inst)) return;
    const std::string adb = hub_->emulators().adb_path();
    const std::string serial = inst.adb_serial();
    emu_preview_id_ = id;
    // 停用 headless MuMu 每 5 秒重建 uinput 触屏导致的 Activity 配置变更重建（输入被清空）
    hub_->emulators().suppress_input_churn(id);
    // 优先 scrcpy：低延迟视频 + 自带触控；起不来再回退到 adb 抓帧
    if (start_emu_scrcpy(id, serial)) return;
    emu_preview_run_ = true;
    emu_preview_thread_ = std::thread([this, adb, serial] {
        std::vector<unsigned char> pixels;
        int w = 0, h = 0;
        while (emu_preview_run_) {
            const uint64_t t0 = GetTickCount64();
            const bool got = emu_capture_bgra(adb, serial, pixels, w, h) && w > 0 && h > 0;
            if (got) {
                BITMAPINFO bi{};
                bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bi.bmiHeader.biWidth = w;
                bi.bmiHeader.biHeight = -h;   // 负值 = 自上而下，和帧数据一致
                bi.bmiHeader.biPlanes = 1;
                bi.bmiHeader.biBitCount = 32;
                bi.bmiHeader.biCompression = BI_RGB;
                void* bits = nullptr;
                HBITMAP bmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
                if (bmp && bits) {
                    memcpy(bits, pixels.data(), (size_t)w * (size_t)h * 4);
                    std::lock_guard<std::mutex> lk(emu_frame_mtx_);
                    if (emu_frame_bmp_) DeleteObject(emu_frame_bmp_);
                    emu_frame_bmp_ = bmp;
                    emu_frame_w_ = w;
                    emu_frame_h_ = h;
                } else if (bmp) {
                    DeleteObject(bmp);
                }
                if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);   // 新帧到了马上重画
            }
            // 抓帧本身已要 100-200ms：只在明显比目标快时补一点 sleep，别白等
            const uint64_t spent = GetTickCount64() - t0;
            if (spent < 60 && emu_preview_run_) Sleep((DWORD)(60 - spent));
        }
    });
}

void AutoHubWindow::stop_emu_preview() {
    stop_emu_scrcpy();
    emu_preview_run_ = false;
    if (emu_preview_thread_.joinable()) emu_preview_thread_.join();
    std::lock_guard<std::mutex> lk(emu_frame_mtx_);
    if (emu_frame_bmp_) {
        DeleteObject(emu_frame_bmp_);
        emu_frame_bmp_ = nullptr;
    }
    emu_frame_w_ = 0;
    emu_frame_h_ = 0;
    emu_preview_id_.clear();
    emu_touch_active_ = false;
    emu_touch_serial_.clear();
    emu_dst_ = RECT{};
}

void AutoHubWindow::draw_emu_preview_overlay() {
    if (emu_preview_id_.empty()) return;
    // scrcpy 通道：画面在独立窗口，这里不再覆盖界面、也不吃输入
    if (emu_scrcpy_proc_) {
        if (!emu_scrcpy_proc_ || WaitForSingleObject(emu_scrcpy_proc_, 0) != WAIT_TIMEOUT) {
            stop_emu_preview();
        }
        return;
    }
    RECT cl = logical_client_rect();
    gui_.scrim(cl);

    const int W = (std::min)(900, (int)(cl.right - cl.left) - 80);
    const int H = (std::min)(680, (int)(cl.bottom - cl.top) - 80);
    RECT card{ (cl.right - W) / 2, (cl.bottom - H) / 2, (cl.right + W) / 2, (cl.bottom + H) / 2 };
    gui_.round_rect(card, gui_.theme.panel, gui_.theme.border, 6);

    std::string name = emu_preview_id_;
    std::string serial;
    EmulatorInstance inst;
    if (hub_->emulators().get(emu_preview_id_, inst)) {
        name = inst.name;
        serial = inst.adb_serial();
    }
    gui_.text_clipped({ card.left + 16, card.top + 12, card.right - 108, card.top + 34 },
                      gui::widen("模拟器画面 · " + name + "  (" + serial + ")"),
                      gui_.theme.text, gui_.font_title);
    if (gui_.button("emu-prev-close", { card.right - 96, card.top + 10, card.right - 16, card.top + 36 },
                    L"关闭画面", 0)) {
        stop_emu_preview();
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    RECT area{ card.left + 16, card.top + 44, card.right - 16, card.bottom - 40 };
    gui_.round_rect(area, RGB(0x08, 0x08, 0x08), gui_.theme.border, 4);

    const bool scrcpy_up = emu_scrcpy_proc_ &&
                           WaitForSingleObject(emu_scrcpy_proc_, 0) == WAIT_TIMEOUT;
    if (emu_scrcpy_proc_ && !scrcpy_up) {
        stop_emu_preview();   // scrcpy 退出了：这次画面会话就此结束，别留一块黑框
        return;
    }
    if (scrcpy_up) {
        // 画面在独立 scrcpy 窗口里：这里只放说明，别再抓帧抢带宽
        gui_.text_clipped({ area.left + 16, area.top + 12, area.right - 16, area.top + 32 },
                          L"画面已在独立的 scrcpy 窗口里打开：可直接点按、拖动、输入键盘，延迟接近 scrcpy。",
                          gui_.theme.dim, gui_.font_small);
        gui_.text_clipped({ area.left + 16, area.top + 34, area.right - 16, area.top + 54 },
                          L"关掉那个窗口或点「关闭画面」都会结束本次画面会话；模拟器本身继续在后台运行。",
                          gui_.theme.dim, gui_.font_small);
    } else {
        std::lock_guard<std::mutex> lk(emu_frame_mtx_);
        if (emu_frame_bmp_ && emu_frame_w_ > 0 && emu_frame_h_ > 0) {
            const int aw = area.right - area.left - 2, ah = area.bottom - area.top - 2;
            int dw = aw, dh = aw * emu_frame_h_ / emu_frame_w_;
            if (dh > ah) {
                dh = ah;
                dw = ah * emu_frame_w_ / emu_frame_h_;
            }
            RECT dst{ area.left + 1 + (aw - dw) / 2, area.top + 1 + (ah - dh) / 2,
                      area.left + 1 + (aw - dw) / 2 + dw, area.top + 1 + (ah - dh) / 2 + dh };
            gui_.image(dst, emu_frame_bmp_, emu_frame_w_, emu_frame_h_);
            // 记住映射，供触控用（画面区以外不接受触控）
            emu_dst_ = dst;
            emu_dev_w_ = emu_frame_w_;
            emu_dev_h_ = emu_frame_h_;
            emu_touch_serial_ = serial;
        } else {
            gui_.text(area.left + 16, area.top + 14, L"正在获取画面…", gui_.theme.dim, gui_.font_small);
        }
    }
    gui_.text_clipped({ card.left + 16, card.bottom - 32, card.right - 16, card.bottom - 12 },
                      L"画面里可以直接点按/拖动来操作模拟器；关闭画面只是收起预览，实例继续在后台运行。",
                      gui_.theme.dim, gui_.font_small);
}

// ---------------------------------------------------------------- 画面触控
// 预览区里按下 -> 记起点；松开时位移小当作点击、位移大当作滑动手势。
bool AutoHubWindow::emu_touch_begin(int x, int y) {
    if (emu_preview_id_.empty()) return false;
    if (emu_dst_.right <= emu_dst_.left || emu_dev_w_ <= 0 || emu_dev_h_ <= 0) return false;
    if (x < emu_dst_.left || x >= emu_dst_.right || y < emu_dst_.top || y >= emu_dst_.bottom) {
        return false;
    }
    emu_touch_active_ = true;
    emu_touch_start_.x = x;
    emu_touch_start_.y = y;
    emu_touch_start_ms_ = GetTickCount64();
    return true;
}

void AutoHubWindow::emu_touch_send(bool tap, int x0, int y0, int x1, int y1, int ms) {
    const std::string serial = emu_touch_serial_;
    const std::string adb = hub_->emulators().adb_path();
    if (serial.empty() || adb.empty()) return;
    auto to_dev = [this](int x, int y, int& dx, int& dy) {
        const double sx = (double)emu_dev_w_ / (double)(emu_dst_.right - emu_dst_.left);
        const double sy = (double)emu_dev_h_ / (double)(emu_dst_.bottom - emu_dst_.top);
        dx = (int)((x - emu_dst_.left) * sx);
        dy = (int)((y - emu_dst_.top) * sy);
        dx = (std::max)(0, (std::min)(emu_dev_w_ - 1, dx));
        dy = (std::max)(0, (std::min)(emu_dev_h_ - 1, dy));
    };
    int ax = 0, ay = 0, bx = 0, by = 0;
    to_dev(x0, y0, ax, ay);
    to_dev(x1, y1, bx, by);
    std::string args = tap ? ("tap " + std::to_string(ax) + " " + std::to_string(ay))
                           : ("swipe " + std::to_string(ax) + " " + std::to_string(ay) + " " +
                              std::to_string(bx) + " " + std::to_string(by) + " " +
                              std::to_string((std::max)(60, ms)));
    const std::wstring cmd = L"\"" + util::utf8_to_wide(adb) + L"\" -s " +
                             util::utf8_to_wide(serial) + L" shell input " +
                             util::utf8_to_wide(args);
    // 触控不进动作队列：否则要排在刷新/状态查询后面，手感会明显滞后
    std::thread([cmd] {
        std::string out;
        util::run_capture(cmd, out, 5000);
    }).detach();
}

void AutoHubWindow::emu_touch_end(int x, int y) {
    if (!emu_touch_active_) return;
    emu_touch_active_ = false;
    const int dx = x - emu_touch_start_.x;
    const int dy = y - emu_touch_start_.y;
    const uint64_t held = GetTickCount64() - emu_touch_start_ms_;
    const bool tap = (dx > -8 && dx < 8 && dy > -8 && dy < 8) || held < 120;
    if (tap) {
        emu_touch_send(true, emu_touch_start_.x, emu_touch_start_.y, x, y, 0);
    } else {
        emu_touch_send(false, emu_touch_start_.x, emu_touch_start_.y, x, y, (int)held);
    }
}

void AutoHubWindow::set_account_binding_notice(const std::string& notice) {
    {
        std::lock_guard<std::mutex> lk(msg_mtx_);
        account_binding_notice_ = notice;
    }
    if (hwnd_) PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
}

void AutoHubWindow::refresh_account_profiles() {
    std::vector<Account> accounts = hub_->accounts().list();
    std::vector<ExecutorEntry> execs = hub_->executors();
    std::string sig;
    for (const auto& a : accounts) sig += mj::Value::dump(a.to_json());
    for (const auto& e : execs) sig += e.id + "|" + e.kind + "|" + e.account_id + ";";
    if (sig != prts_attr_sig_) {
        prts_attr_sig_ = sig;
        prts_attr_report_ = mj::Value::dump(hub_->apply_account_profiles());
        panel_params_stale_ = true;
    }
}

// ================================================================ 规划页
void AutoHubWindow::page_prts(RECT content) {
    static const std::vector<std::wstring> subs = {
        L"智能规划", L"全属性配置", L"关卡策略研究"
    };
    int clicked = gui_.option_strip("prts-sub",
                                    { content.left, content.top, content.left + 480, content.top + 30 },
                                    subs, prts_sub_, false, true);
    if (clicked >= 0) {
        prts_sub_ = clicked;
        prts_attr_new_ = false;
    }
    RECT body{ content.left, content.top + 42, content.right, content.bottom };
    if (prts_sub_ == 1) draw_prts_attrs(body);
    else if (prts_sub_ == 2) draw_prts_stage_research(body);
    else draw_prts_planner(body);
}

void AutoHubWindow::draw_prts_planner(RECT content) {
    mj::Value snap = snapshot_fields({ "plans" });
    RECT ir{ content.left, content.top, content.right - 348, content.top + 30 };
    gui_.text_input("goal-input", ir, goal_, L"输入目标，例如：清理所有执行器的今日日常");
    RECT pr{ content.right - 338, content.top, content.right - 170, content.top + 30 };
    static const std::vector<std::wstring> popts = { L"默认", L"LLM", L"启发式" };
    int clicked = gui_.option_strip("planner-sel", pr, popts, planner_sel_);
    if (clicked >= 0) planner_sel_ = clicked;
    RECT br{ content.right - 160, content.top, content.right, content.top + 30 };
    if (gui_.button("btn-propose", br, L"生成计划", 1)) {
        std::string pl = planner_sel_ == 1 ? "llm" : planner_sel_ == 2 ? "heuristic" : "";
        std::string g = goal_;
        post_action([this, g, pl] { action_propose(g, pl); }, "生成计划");
    }

    int y = content.top + 42;
    mj::Value plan;
    if (!last_plan_json_.empty() && mj::try_parse(last_plan_json_, plan)) {
        std::string status = plan.get_str("status", "proposed");
        std::string pid = plan.get_str("id", "");
        RECT panel{ content.left, y, content.right, y + 300 };
        gui_.panel(panel, L"🧠 计划");
        int ty = panel.top + 36;
        gui_.text(panel.left + 18, ty, L"规划器: " + gui::widen(plan.get_str("planner", "")),
                  gui_.theme.dim, gui_.font_small);
        gui_.text(panel.left + 110, ty, L"状态: " + gui::widen(status), gui_.theme.dim, gui_.font_small);
        gui_.text(panel.left + 200, ty, L"#" + gui::widen(pid), gui_.theme.dim, gui_.font_small);
        ty += 20;
        gui_.text(panel.left + 18, ty, gui::widen(plan.get_str("rationale", "")), gui_.theme.text, gui_.font);
        ty += 24;
        if (auto* ws = plan.find("warnings"); ws && ws->is_array() && !ws->items().empty()) {
            std::wstring w = L"⚠ ";
            for (auto& x : ws->items()) w += gui::widen(x.as_string()) + L" | ";
            gui_.text_clipped({ panel.left + 18, ty, panel.right - 18, ty + 18 },
                              w.substr(0, 400), gui_.theme.warn, gui_.font_small);
            ty += 22;
        }
        int cols[] = { panel.left + 18, panel.left + 60, panel.left + 230, panel.left + 420,
                       panel.left + 600 };
        const wchar_t* heads[] = { L"#", L"执行器", L"任务", L"参数", L"理由" };
        for (int i = 0; i < 5; ++i) gui_.text(cols[i], ty, heads[i], gui_.theme.dim, gui_.font_small);
        ty += 20;
        gui_.fill({ panel.left + 14, ty - 4, panel.right - 14, ty - 3 }, gui_.theme.border);
        if (auto* steps = plan.find("steps"); steps && steps->is_array()) {
            int i = 0;
            for (auto& st : steps->items()) {
                ++i;
                gui_.text(cols[0], ty + 3, std::to_wstring(i), gui_.theme.dim, gui_.font_small);
                gui_.text(cols[1], ty + 3, gui::widen(st.get_str("exec_label", "")),
                          gui_.theme.text, gui_.font_small);
                gui_.text(cols[2], ty + 3, gui::widen(st.get_str("task", "")),
                          gui_.theme.primary, gui_.font_small);
                {
                    gui_.text_clipped({ cols[3], ty + 3, cols[4] - 10, ty + 21 },
                                      gui::widen(mj::Value::dump(st["params"])),
                                      gui_.theme.dim, gui_.font_small);
                }
                {
                    gui_.text_clipped({ cols[4], ty + 3, panel.right - 18, ty + 21 },
                                      gui::widen(st.get_str("reason", "")),
                                      gui_.theme.dim, gui_.font_small);
                }
                ty += 22;
            }
        }
        RECT a1{ panel.left + 18, panel.bottom - 38, panel.left + 138, panel.bottom - 10 };
        RECT a2{ panel.left + 146, panel.bottom - 38, panel.left + 216, panel.bottom - 10 };
        RECT a3{ panel.left + 224, panel.bottom - 38, panel.left + 314, panel.bottom - 10 };
        if (gui_.button("plan-exec", a1, L"✅ 确认并执行", 1,
                        status == "proposed" || status == "confirmed")) {
            post_action([this, pid] { action_execute(pid); }, "执行计划");
        }
        if (gui_.button("plan-reject", a2, L"✖ 拒绝", 2, status == "proposed")) {
            post_action([this, pid] { action_reject(pid); }, "拒绝计划");
        }
        if (gui_.button("plan-stop", a3, L"⏹ 停止执行", 3)) {
            post_action([this] { action_stop_exec(); }, "停止执行");
        }
        y = panel.bottom + 12;
    }

    RECT hpanel{ content.left, y, content.right, content.bottom };
    gui_.panel(hpanel, L"🕘 计划历史");
    int ty = hpanel.top + 36;
    int pw = hpanel.right - hpanel.left;
    int cols[] = { hpanel.left + pw * 2 / 100, hpanel.left + pw * 22 / 100,
                   hpanel.left + pw * 38 / 100, hpanel.left + pw * 62 / 100,
                   hpanel.left + pw * 86 / 100 };
    const wchar_t* heads[] = { L"时间", L"规划器", L"目标", L"步骤", L"状态" };
    for (int i = 0; i < 5; ++i) gui_.text(cols[i], ty, heads[i], gui_.theme.dim, gui_.font_small);
    ty += 22;
    gui_.fill({ hpanel.left + 12, ty - 4, hpanel.right - 12, ty - 3 }, gui_.theme.border);
    std::vector<mj::Value> plans;
    if (auto* p = snap.find("plans"); p && p->is_array()) plans = p->items();
    int row_h = 26;
    gui_.begin_scroll({ hpanel.left + 10, ty, hpanel.right - 10, hpanel.bottom - 10 },
                      (int)plans.size() * row_h + 10, scroll_["plans"]);
    int ry = ty + 4 - (int)scroll_["plans"];
    for (auto& p : plans) {
        if (ry + row_h <= ty) { ry += row_h; continue; }
        if (ry >= hpanel.bottom - 10) break;
        gui_.text(cols[0], ry + 4, gui::widen(util::fmt_time((double)p.get_int("ts", 0))), gui_.theme.dim, gui_.font_small);
        gui_.text(cols[1], ry + 4, gui::widen(p.get_str("planner", "")), gui_.theme.text, gui_.font_small);
        {
            gui_.text_clipped({ cols[2], ry + 4, cols[3] - 10, ry + 22 },
                              gui::widen(p.get_str("goal", "")), gui_.theme.dim, gui_.font_small);
        }
        int n = 0;
        if (auto* st = p.find("steps")) n = (int)st->items().size();
        gui_.text(cols[3], ry + 4, std::to_wstring(n), gui_.theme.dim, gui_.font_small);
        gui_.text(cols[4], ry + 4, gui::widen(p.get_str("status", "")), gui_.theme.dim, gui_.font_small);
        ry += row_h;
    }
    gui_.end_scroll();
}

void AutoHubWindow::draw_prts_attrs(RECT content) {
    static const std::vector<std::string> kServers = {
        "Official", "Bilibili", "txwy", "YoStarEN", "YoStarJP", "YoStarKR"
    };
    static const std::vector<std::wstring> kServerLabels = {
        L"官服", L"B服", L"腾讯", L"YoStarEN", L"YoStarJP", L"YoStarKR"
    };
    static const std::vector<std::wstring> kGames = { L"MAA", L"MaaEnd" };
    static const std::vector<std::wstring> kMatchLabels = {
        L"手机号后四位", L"邮箱（完整匹配）"
    };
    std::vector<Account> accounts = hub_->accounts().list();
    std::vector<ExecutorEntry> execs = hub_->executors();

    int left_w = (std::min)(360, (int)(content.right - content.left) / 3);
    RECT lp{ content.left, content.top, content.left + left_w, content.bottom };
    gui_.panel(lp, L"👤 账号列表");
    RECT newb{ lp.left + 12, lp.bottom - 40, lp.right - 12, lp.bottom - 10 };
    const int row_h = 44;
    int list_top = lp.top + 38;

    bool sel_exists = false;
    for (const auto& a : accounts) if (a.id == prts_attr_sel_) sel_exists = true;
    if (!prts_attr_new_ && !accounts.empty() && !sel_exists) {
        prts_attr_sel_ = accounts.front().id;
        sel_exists = true;
    }
    if (!prts_attr_new_ && sel_exists && prts_attr_buf_id_ != prts_attr_sel_) {
        for (const auto& a : accounts) {
            if (a.id != prts_attr_sel_) continue;
            prts_attr_label_ = a.label;
            prts_attr_identifier_ = a.identifier;
            prts_attr_notes_ = a.notes;
            prts_attr_game_ = a.game == "maaend" ? 1 : 0;
            prts_attr_server_ = 0;
            for (int i = 0; i < (int)kServers.size(); ++i) {
                if (kServers[i] == a.server) prts_attr_server_ = i;
            }
            prts_attr_match_ = a.match_mode == "Email" ? 1 : 0;
            prts_attr_enabled_ = a.enabled;
            prts_attr_login_phone_ = a.login_phone;
            prts_attr_login_password_ = a.login_password;
            prts_attr_auto_login_ = a.auto_login;
            prts_attr_buf_id_ = prts_attr_sel_;
            break;
        }
    }

    gui_.begin_scroll({ lp.left + 8, list_top, lp.right - 8, newb.top - 8 },
                      (int)accounts.size() * row_h + 8, scroll_["prts-acc"]);
    int ry = list_top + 4 - (int)scroll_["prts-acc"];
    for (const auto& a : accounts) {
        if (ry + row_h <= list_top || ry >= newb.top - 8) { ry += row_h; continue; }
        RECT rr{ lp.left + 8, ry, lp.right - 8, ry + row_h - 4 };
        bool sel = !prts_attr_new_ && a.id == prts_attr_sel_;
        bool hov = gui_.hovered(rr);
        if (sel) gui_.round_rect(rr, gui_.theme.primary_light, gui_.theme.primary, 4);
        else if (hov) gui_.round_rect(rr, gui_.theme.hover, gui_.theme.border, 4);
        std::wstring name = gui::widen(a.label.empty() ? a.id : a.label);
        std::wstring sub = kind_game_cn(a.game) + L" · " +
                           gui::widen(a.identifier);
        if (!a.enabled) sub += L" · 已停用";
        gui_.text_clipped({ rr.left + 8, ry + 4, rr.right - 8, ry + 20 }, name,
                          sel ? gui_.theme.accent_text : gui_.theme.text, gui_.font);
        gui_.text_clipped({ rr.left + 8, ry + 21, rr.right - 8, ry + 37 }, sub,
                          gui_.theme.dim, gui_.font_small);
        if (hov && gui_.input().pressed) {
            prts_attr_sel_ = a.id;
            prts_attr_new_ = false;
        }
        ry += row_h;
    }
    gui_.end_scroll();
    if (accounts.empty() && !prts_attr_new_) {
        gui_.text(lp.left + 16, list_top + 10, L"暂无账号，点击下方新建", gui_.theme.dim, gui_.font_small);
    }
    if (gui_.button("prts-attr-new", newb, L"＋ 新建账号", 1)) {
        prts_attr_new_ = true;
        prts_new_label_.clear();
        prts_new_identifier_.clear();
        prts_new_notes_.clear();
        prts_new_game_ = 0;
        prts_new_server_ = 0;
        prts_new_match_ = 0;
        prts_new_login_phone_.clear();
        prts_new_login_password_.clear();
        prts_new_auto_login_ = false;
    }

    int x0 = lp.right + 12;
    RECT ap{ x0, content.top, content.right, content.top + 400 };
    gui_.panel(ap, L"📝 账号属性");
    if (gui_.button("prts-open-executors",
                    { ap.right - 164, ap.top + 6, ap.right - 12, ap.top + 32 },
                    L"去执行器管理绑定")) {
        page_ = "executors";
        return;
    }
    const int fx = ap.left + 78;
    bool has_acc = false;
    const Account* cur_acc = nullptr;
    if (!prts_attr_new_) {
        for (const auto& a : accounts) {
            if (a.id == prts_attr_sel_) { has_acc = true; cur_acc = &a; break; }
        }
    }
    if (prts_attr_new_ || has_acc) {
        bool is_new = prts_attr_new_;
        std::string& label_buf = is_new ? prts_new_label_ : prts_attr_label_;
        std::string& ident_buf = is_new ? prts_new_identifier_ : prts_attr_identifier_;
        std::string& notes_buf = is_new ? prts_new_notes_ : prts_attr_notes_;
        int game_idx = is_new ? prts_new_game_ : prts_attr_game_;
        int server_idx = is_new ? prts_new_server_ : prts_attr_server_;
        int match_idx = is_new ? prts_new_match_ : prts_attr_match_;
        bool enabled = is_new ? true : prts_attr_enabled_;
        int y = ap.top + 40;
        gui_.text(ap.left + 18, y + 7, L"名称", gui_.theme.text, gui_.font_small);
        gui_.text_input(is_new ? "prts-new-label" : "prts-attr-label",
                        { fx, y, ap.right - 18, y + 30 }, label_buf, L"展示名称");
        y += 36;
        gui_.text(ap.left + 18, y + 7, L"标识", gui_.theme.text, gui_.font_small);
        gui_.text_input(is_new ? "prts-new-ident" : "prts-attr-ident",
                        { fx, y, ap.right - 18, y + 30 }, ident_buf,
                        game_idx == 1 ? L"手机号后四位或脱敏邮箱" : L"登录名 / 账号标识");
        y += 36;
        gui_.text(ap.left + 18, y + 7, L"备注", gui_.theme.text, gui_.font_small);
        gui_.text_input(is_new ? "prts-new-notes" : "prts-attr-notes",
                        { fx, y, ap.right - 18, y + 30 }, notes_buf, L"可选");
        y += 38;
        gui_.text(ap.left + 18, y + 6, L"核心", gui_.theme.text, gui_.font_small);
        if (is_new) {
            int c = gui_.option_strip("prts-new-game", { fx, y, fx + 180, y + 28 }, kGames,
                                      game_idx, false, true);
            if (c >= 0) { prts_new_game_ = c; game_idx = c; }
        } else {
            gui_.text(fx + 4, y + 6, kGames[game_idx], gui_.theme.text, gui_.font_small);
        }
        gui_.text(fx + 200, y + 6, L"区服", gui_.theme.text, gui_.font_small);
        if (game_idx == 0) {
            int c = gui_.option_strip(is_new ? "prts-new-server" : "prts-attr-server",
                                      { fx + 244, y, fx + 244 + 340, y + 28 }, kServerLabels,
                                      server_idx);
            if (c >= 0) {
                if (is_new) prts_new_server_ = c;
                else prts_attr_server_ = c;
                server_idx = c;
            }
        } else {
            gui_.text(fx + 248, y + 6, L"MaaEnd 不使用区服", gui_.theme.dim, gui_.font_small);
        }
        y += 36;
        gui_.text(ap.left + 18, y + 6, L"匹配", gui_.theme.text, gui_.font_small);
        if (game_idx == 1) {
            int c = gui_.option_strip(is_new ? "prts-new-match" : "prts-attr-match",
                                      { fx, y, fx + 340, y + 28 }, kMatchLabels, match_idx, false, true);
            if (c >= 0) {
                if (is_new) prts_new_match_ = c;
                else prts_attr_match_ = c;
                match_idx = c;
            }
        } else {
            gui_.text(fx + 4, y + 6, L"MAA 按登录名匹配账号", gui_.theme.dim, gui_.font_small);
        }
        y += 34;
        if (!is_new) {
            CheckState st = prts_attr_enabled_ ? CheckState::On : CheckState::Off;
            gui_.checkbox3("prts-attr-enabled", { ap.left + 18, y, ap.left + 260, y + 26 },
                           L"启用该账号", st);
            prts_attr_enabled_ = st == CheckState::On;
        }
        y += 32;
        if (game_idx == 0) {
            std::string& phone_buf = is_new ? prts_new_login_phone_ : prts_attr_login_phone_;
            std::string& pwd_buf = is_new ? prts_new_login_password_ : prts_attr_login_password_;
            bool& auto_login = is_new ? prts_new_auto_login_ : prts_attr_auto_login_;
            gui_.text(ap.left + 18, y + 7, L"手机号", gui_.theme.text, gui_.font_small);
            gui_.text_input(is_new ? "prts-new-phone" : "prts-attr-phone",
                            { fx, y, ap.right - 18, y + 30 }, phone_buf, L"自动登录手机号（可选）");
            y += 36;
            gui_.text(ap.left + 18, y + 7, L"密码", gui_.theme.text, gui_.font_small);
            gui_.text_input(is_new ? "prts-new-pwd" : "prts-attr-pwd",
                            { fx, y, ap.right - 18, y + 30 }, pwd_buf, L"自动登录密码（可选）", 0, true);
            y += 36;
            CheckState st = auto_login ? CheckState::On : CheckState::Off;
            gui_.checkbox3(is_new ? "prts-new-auto-login" : "prts-attr-auto-login",
                           { ap.left + 18, y, ap.left + 360, y + 26 },
                           L"启动游戏时自动检查并登录该账号（仅明日方舟，不触发短信验证码）", st);
            auto_login = st == CheckState::On;
            y += 30;
        } else {
            gui_.text(ap.left + 18, y + 6,
                      L"自动账密登录仅支持明日方舟（终末地需手机验证码，不启用）。",
                      gui_.theme.dim, gui_.font_small);
            y += 28;
        }
        if (is_new) {
            RECT cb{ ap.right - 230, ap.bottom - 40, ap.right - 122, ap.bottom - 10 };
            RECT xb{ ap.right - 112, ap.bottom - 40, ap.right - 16, ap.bottom - 10 };
            if (gui_.button("prts-new-create", cb, L"创建账号", 1)) {
                if (prts_new_identifier_.empty()) {
                    set_notice("请填写账号标识");
                } else {
                    std::string game = prts_new_game_ == 1 ? "maaend" : "maa";
                    std::string label = prts_new_label_.empty() ? prts_new_identifier_ : prts_new_label_;
                    Account a = hub_->accounts().add(label, game, prts_new_identifier_,
                                                     prts_new_match_ == 1 ? "Email" : "LastFourDigits",
                                                     kServers[(std::min)((int)kServers.size() - 1, prts_new_server_)],
                                                     prts_new_notes_);
                    if (game == "maa" && (!prts_new_login_phone_.empty() || !prts_new_login_password_.empty())) {
                        mj::Value lp = mj::Value::object();
                        lp.set("login_phone", prts_new_login_phone_);
                        lp.set("login_password", prts_new_login_password_);
                        lp.set("auto_login", prts_new_auto_login_);
                        hub_->accounts().update(a.id, lp);
                    }
                    prts_attr_sel_ = a.id;
                    prts_attr_new_ = false;
                    prts_attr_buf_id_.clear();
                    set_notice("账号已创建，请前往执行器管理绑定");
                }
            }
            if (gui_.button("prts-new-cancel", xb, L"取消")) prts_attr_new_ = false;
        } else {
            RECT sb{ ap.right - 230, ap.bottom - 40, ap.right - 122, ap.bottom - 10 };
            RECT db{ ap.right - 112, ap.bottom - 40, ap.right - 16, ap.bottom - 10 };
            if (gui_.button("prts-attr-save", sb, L"保存并应用", 1)) {
                mj::Value patch = mj::Value::object();
                patch.set("label", prts_attr_label_);
                patch.set("identifier", prts_attr_identifier_);
                patch.set("notes", prts_attr_notes_);
                patch.set("server", kServers[(std::min)((int)kServers.size() - 1, prts_attr_server_)]);
                patch.set("match_mode", prts_attr_match_ == 1 ? "Email" : "LastFourDigits");
                patch.set("enabled", prts_attr_enabled_);
                if (prts_attr_game_ == 0) {
                    patch.set("login_phone", prts_attr_login_phone_);
                    patch.set("login_password", prts_attr_login_password_);
                    patch.set("auto_login", prts_attr_auto_login_);
                }
                if (hub_->accounts().update(prts_attr_sel_, patch)) {
                    set_notice("账号已保存，自动应用执行器参数");
                } else {
                    set_notice("保存失败：账号不存在");
                }
            }
            if (gui_.button("prts-attr-del", db, L"删除", 2)) {
                std::string id = prts_attr_sel_;
                for (const auto& e : execs) {
                    if (e.account_id != id) continue;
                    mj::Value patch = mj::Value::object();
                    patch.set("account_id", "");
                    std::string err;
                    hub_->update_executor(e.id, patch, mj::Value::object(), err);
                }
                hub_->accounts().remove(id);
                prts_attr_sel_.clear();
                prts_attr_buf_id_.clear();
                set_notice("账号已删除");
            }
        }
    } else {
        gui_.text(ap.left + 18, ap.top + 46, L"暂无账号。点击左侧「＋ 新建账号」创建账号属性。",
                  gui_.theme.dim, gui_.font);
        gui_.text(ap.left + 18, ap.top + 74,
                  L"账号属性保存后，会自动调整已绑定执行器的核心参数。",
                  gui_.theme.dim, gui_.font_small);
        (void)cur_acc;
    }

    RECT rp{ x0, ap.bottom + 12, content.right, content.bottom };
    if (rp.bottom - rp.top < 70) return;
    gui_.panel(rp, L"⚙ 已自动应用的执行器参数");
    mj::Value rep;
    bool parsed = !prts_attr_report_.empty() && mj::try_parse(prts_attr_report_, rep) && rep.is_array();
    if (!parsed || rep.items().empty()) {
        gui_.text(rp.left + 18, rp.top + 46,
                  L"暂无已绑定账号的执行器。请在执行器管理中绑定账号。",
                  gui_.theme.dim, gui_.font_small);
    } else {
        const int rrow_h = 30;
        gui_.begin_scroll({ rp.left + 12, rp.top + 40, rp.right - 12, rp.bottom - 10 },
                          (int)rep.items().size() * rrow_h + 10, scroll_["prts-report"]);
        int yy = rp.top + 46 - (int)scroll_["prts-report"];
        for (const auto& it : rep.items()) {
            std::wstring line = gui::widen(it.get_str("exec_label", "")) + L" [" +
                                gui::widen(it.get_str("kind", "")) + L"] ← " +
                                gui::widen(it.get_str("account_label", ""));
            std::string skipped = it.get_str("skipped", "");
            if (!skipped.empty()) {
                line += L" · 跳过：" + gui::widen(skipped);
            } else if (auto* ch = it.find("changes"); ch && ch->is_array()) {
                line += L" · 调整 " + std::to_wstring(ch->items().size()) + L" 项";
                if (!ch->items().empty()) {
                    line += L"：";
                    bool first = true;
                    for (const auto& c : ch->items()) {
                        if (!first) line += L", ";
                        line += gui::widen(c.as_string());
                        first = false;
                    }
                }
            }
            if (yy + rrow_h > rp.top + 40 && yy < rp.bottom - 10) {
                gui_.text_clipped({ rp.left + 18, yy, rp.right - 18, yy + 22 }, line,
                                  gui_.theme.text, gui_.font_small);
            }
            yy += rrow_h;
        }
        gui_.end_scroll();
    }
}

void AutoHubWindow::draw_prts_stage_research(RECT content) {
    if (!prts_stage_loaded_) {
        prts_stage_loaded_ = true;
        std::string sp = util::data_sub("state") + "\\stage-research.json";
        std::string txt;
        if (util::file_exists(sp) && util::read_file(sp, txt)) {
            mj::Value j;
            if (mj::try_parse(txt, j) && j.is_object()) {
                if (prts_stage_input_.empty()) prts_stage_input_ = j.get_str("stage", "");
                if (prts_stage_ops_.empty()) prts_stage_ops_ = j.get_str("operators_csv", "");
                if (auto* r = j.find("report"); r && r->is_object()) prts_stage_report_ = mj::Value::dump_pretty(*r);
                prts_stage_error_ = j.get_str("error", "");
                prts_stage_saved_path_ = sp;
            }
        }
    }
    RECT p{ content.left, content.top, content.right, content.bottom };
    gui_.panel(p, L"🧪 LLM 关卡策略研究");
    const int x = p.left + 20;
    int y = p.top + 46;
    gui_.text(x, y, L"从 PRTS Wiki 获取关卡与干员参数，由 LLM 生成全息作战解法研究（目标 15 分镀层）。",
              gui_.theme.dim, gui_.font_small);
    y += 26;
    gui_.text(x, y + 7, L"关卡", gui_.theme.text, gui_.font_small);
    gui_.text_input("prts-stage-input", { x + 56, y, x + 300, y + 30 }, prts_stage_input_,
                    L"如 全息H6-3");
    gui_.text(x + 314, y + 7, L"干员", gui_.theme.text, gui_.font_small);
    gui_.text_input("prts-stage-ops", { x + 364, y, p.right - 20, y + 30 }, prts_stage_ops_,
                    L"逗号分隔；留空用默认常用干员");
    y += 40;

    // 执行器选择（默认 MAA-1 / 第一个 MAA 执行器）
    std::vector<ExecutorEntry> exs = hub_->executors();
    std::vector<std::wstring> eopts;
    std::vector<std::string> eids;
    for (const auto& e : exs) {
        std::wstring lb = gui::widen(e.label.empty() ? e.id : e.label);
        lb += e.kind == "maa" ? L"（明日方舟）" : (e.kind == "maaend" ? L"（终末地）" : L"（星穹铁道）");
        eopts.push_back(lb);
        eids.push_back(e.id);
    }
    if (eids != prts_stage_exec_ids_) {
        prts_stage_exec_ids_ = eids;
        prts_stage_exec_idx_ = 0;
        for (size_t i = 0; i < exs.size(); ++i) {
            if (exs[i].kind == "maa") { prts_stage_exec_idx_ = (int)i; break; }
        }
    }
    gui_.text(x, y + 7, L"执行器", gui_.theme.text, gui_.font_small);
    if (eopts.empty()) {
        gui_.text(x + 70, y + 7, L"暂无执行器（将仅使用 LLM 通用研究）", gui_.theme.dim, gui_.font_small);
    } else {
        if (prts_stage_exec_idx_ >= (int)eopts.size()) prts_stage_exec_idx_ = 0;
        int sel = gui_.combo("prts-stage-exec", { x + 70, y, x + 340, y + 30 }, eopts, prts_stage_exec_idx_);
        if (sel >= 0) prts_stage_exec_idx_ = sel;
    }
    y += 40;

    AppSettings st = hub_->settings().get();
    bool llm_ok = !st.llm_base_url.empty() && !st.llm_model.empty();
    std::wstring llm = llm_ok ? (L"LLM：" + gui::widen(st.llm_model) + L" @ " + gui::widen(st.llm_base_url))
                              : L"LLM 未配置（请在 设置 → 智能规划（LLM） 配置）";
    gui_.text(x, y, llm, llm_ok ? gui_.theme.dim : gui_.theme.err, gui_.font_small);
    y += 28;

    bool running = false;
    {
        std::lock_guard<std::mutex> lk(prts_stage_mtx_);
        running = prts_stage_running_;
    }
    if (gui_.button("prts-stage-start", { x, y, x + 180, y + 32 },
                    running ? L"研究中…" : L"开始研究", 1, !running)) {
        if (prts_stage_input_.empty()) {
            prts_stage_notice_ = L"请先填写关卡（例如 全息H6-3）";
        } else if (!llm_ok) {
            prts_stage_notice_ = L"请先在 设置 → 智能规划（LLM） 配置 LLM";
        } else {
            std::string stage = prts_stage_input_;
            std::string ops = prts_stage_ops_;
            std::string eid, ctx_json = "{}";
            if (prts_stage_exec_idx_ >= 0 && prts_stage_exec_idx_ < (int)eids.size()) {
                eid = eids[(size_t)prts_stage_exec_idx_];
                ExecutorEntry ee;
                if (hub_->get_executor(eid, ee)) {
                    mj::Value ctx = mj::Value::object();
                    ctx.set("executor_id", ee.id);
                    ctx.set("executor_label", ee.label);
                    ctx.set("executor_kind", ee.kind);
                    Account acc;
                    if (!ee.account_id.empty() && hub_->accounts().get(ee.account_id, acc)) {
                        ctx.set("account_label", acc.label);
                        ctx.set("account_identifier", acc.identifier);
                        ctx.set("account_server", acc.server);
                    }
                    ctx_json = mj::Value::dump(ctx);
                }
            }
            {
                std::lock_guard<std::mutex> lk(prts_stage_mtx_);
                prts_stage_running_ = true;
                prts_stage_error_.clear();
                prts_stage_report_.clear();
            }
            prts_stage_notice_ = L"正在获取 PRTS Wiki 数据并调用 LLM 研究…";
            AppSettings st_copy = st;
            std::thread([this, stage, ops, st_copy, ctx_json, eid] {
                stage_research::ResearchOutput out = stage_research::run(stage, ops, st_copy, ctx_json);
                mj::Value saved = mj::Value::object();
                saved.set("stage", out.stage);
                saved.set("mode", out.mode);
                saved.set("ok", out.ok);
                saved.set("error", out.error);
                saved.set("model", out.model);
                saved.set("executor_id", eid);
                saved.set("operators_csv", ops);
                saved.set("fetched_at", out.fetched_at);
                saved.set("report", out.report);
                if (!out.ok && !out.llm_raw.empty()) saved.set("raw", out.llm_raw);
                std::string path = util::data_sub("state") + "\\stage-research.json";
                write_json_atomic(path, saved);
                std::string pretty;
                if (out.ok) pretty = mj::Value::dump_pretty(out.report);
                else pretty = out.error + (out.llm_raw.empty() ? std::string() : (std::string("\n--- 原始输出 ---\n") + out.llm_raw));
                {
                    std::lock_guard<std::mutex> lk(prts_stage_mtx_);
                    prts_stage_running_ = false;
                    prts_stage_error_ = out.ok ? std::string() : out.error;
                    prts_stage_report_ = pretty;
                    prts_stage_saved_path_ = path;
                }
                if (hwnd_) PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
            }).detach();
        }
    }
    if (gui_.button("prts-stage-open-file", { x + 192, y, x + 380, y + 32 }, L"打开研究结果文件")) {
        if (!prts_stage_saved_path_.empty() && util::file_exists(prts_stage_saved_path_)) {
            ShellExecuteW(nullptr, L"open", util::utf8_to_wide(prts_stage_saved_path_).c_str(),
                          nullptr, nullptr, SW_SHOWNORMAL);
        }
    }
    if (!prts_stage_notice_.empty()) {
        gui_.text(x + 392, y + 7, prts_stage_notice_, gui_.theme.primary, gui_.font_small);
    }
    y += 42;

    RECT res{ x, y, p.right - 20, p.bottom - 14 };
    gui_.panel(res, L"研究结果（PRTS Wiki → LLM）");
    std::string report, err;
    bool still_running = false;
    {
        std::lock_guard<std::mutex> lk(prts_stage_mtx_);
        report = prts_stage_report_;
        err = prts_stage_error_;
        still_running = prts_stage_running_;
    }
    if (still_running) {
        gui_.text(res.left + 16, res.top + 44, L"正在获取 PRTS 数据并调用 LLM 研究…", gui_.theme.dim, gui_.font_small);
    } else if (!err.empty()) {
        gui_.text_clipped({ res.left + 16, res.top + 44, res.right - 16, res.top + 64 },
                          gui::widen("研究失败：" + err), gui_.theme.err, gui_.font_small);
    }
    std::string show = report;
    if (show.empty() && !err.empty()) show = err;
    if (still_running) show.clear();
    if (show.empty() && !still_running && err.empty()) {
        gui_.text(res.left + 16, res.top + 44, L"尚未开始研究。输入关卡（如 全息H6-3）后点击「开始研究」。",
                  gui_.theme.dim, gui_.font_small);
    }
    if (!show.empty()) {
        std::vector<std::wstring> lines;
        std::wstring w = gui::widen(show);
        size_t start = 0;
        const size_t maxw = 76;
        const wchar_t kNL = (wchar_t)10;
        while (start <= w.size()) {
            size_t nl = w.find(kNL, start);
            std::wstring line = w.substr(start, nl == std::wstring::npos ? std::wstring::npos : nl - start);
            if (line.empty()) lines.push_back(L"");
            else for (size_t i = 0; i < line.size(); i += maxw) lines.push_back(line.substr(i, maxw));
            if (nl == std::wstring::npos) break;
            start = nl + 1;
        }
        const int lh = 20;
        int top = res.top + 40;
        gui_.begin_scroll({ res.left + 10, top, res.right - 10, res.bottom - 8 },
                          (int)lines.size() * lh + 8, scroll_["prts_stage_res"]);
        int ly = top + 4 - (int)scroll_["prts_stage_res"];
        for (size_t i = 0; i < lines.size(); ++i) {
            if (ly + lh <= top) { ly += lh; continue; }
            if (ly >= res.bottom - 8) break;
            gui_.text(res.left + 16, ly, lines[i], i == 0 ? gui_.theme.text : gui_.theme.dim, gui_.font_small);
            ly += lh;
        }
        gui_.end_scroll();
    }
    gui_.flush_combo_popup();
}

// ================================================================ 事件页
void AutoHubWindow::page_events(RECT content) {
    mj::Value snap = snapshot_fields({ "events" });
    RECT panel{ content.left, content.top, content.right, content.bottom };
    gui_.panel(panel, L"事件日志");
    struct EventRow {
        std::wstring time;
        std::wstring exec;
        std::wstring text;
        COLORREF col = 0;
    };
    std::vector<EventRow> rows;
    if (auto* e = snap.find("events"); e && e->is_array()) {
        rows.reserve(e->items().size());
        for (const auto& ev : e->items()) {
            std::wstring text;
            int sev = 0;
            if (!format_event_summary(ev, text, sev)) continue;
            EventRow row;
            int64_t ts = ev.get_int("ts", 0);
            row.time = L"--:--:--";
            if (ts > 0) {
                time_t tt = (time_t)ts;
                struct tm tmv;
                if (localtime_s(&tmv, &tt) == 0) {
                    wchar_t buf[16];
                    swprintf(buf, 16, L"%02d:%02d:%02d", tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
                    row.time = buf;
                }
            }
            row.exec = ev.get_str("exec_label", "").empty()
                ? gui::widen(ev.get_str("exec_id", "")) : gui::widen(ev.get_str("exec_label", ""));
            row.text = std::move(text);
            row.col = sev == 3 ? gui_.theme.err
                    : sev == 2 ? gui_.theme.warn
                    : sev == 4 ? gui_.theme.ok
                    : sev == 5 ? gui_.theme.primary
                    : gui_.theme.text;
            rows.push_back(std::move(row));
        }
    }
    int row_h = 26;
    gui_.begin_scroll({ panel.left + 10, panel.top + 40, panel.right - 10, panel.bottom - 10 },
                      (int)rows.size() * row_h + 10, scroll_["ev"]);
    int ry = panel.top + 44 - (int)scroll_["ev"];
    if (rows.empty()) gui_.text(panel.left + 16, ry + 8, L"暂无事件", gui_.theme.dim, gui_.font_small);
    const int ev_clip_bottom = panel.bottom - 10;
    for (const auto& row : rows) {
        if (ry + row_h <= panel.top + 40) { ry += row_h; continue; }
        if (ry >= ev_clip_bottom) break;
        gui_.text(panel.left + 16, ry + 4, row.time, gui_.theme.dim, gui_.font_small);
        gui_.text_clipped({ panel.left + 86, ry + 4, panel.left + 222, ry + 24 },
                          row.exec, gui_.theme.primary, gui_.font_small);
        gui_.text_clipped({ panel.left + 232, ry + 4, panel.right - 16, ry + 24 },
                          row.text, row.col, gui_.font_small);
        ry += row_h;
    }
    gui_.end_scroll();
}

// ================================================================ 数据辅助
// 返回拷贝而非指针：快照会被后台线程整体替换，裸指针会悬空
bool AutoHubWindow::find_executor(const std::string& id, mj::Value& out) const {
    std::lock_guard<std::mutex> lk(snap_mtx_);
    if (auto* e = snap_.find("executors"); e && e->is_array()) {
        for (auto& x : e->items()) {
            if (x.get_str("id", "") == id) { out = x; return true; }
        }
    }
    return false;
}

// 只拷贝页面实际用到的快照分区，避免把整份快照（含事件与重型 oper_box 数据）每帧深拷贝。
mj::Value AutoHubWindow::snapshot_fields(std::initializer_list<const char*> keys) const {
    mj::Value out = mj::Value::object();
    std::lock_guard<std::mutex> lk(snap_mtx_);
    for (const char* k : keys) {
        if (auto* v = snap_.find(k)) out.set(k, *v);
    }
    return out;
}

mj::Value AutoHubWindow::snapshot_exec_data(const std::string& id) const {
    std::lock_guard<std::mutex> lk(snap_mtx_);
    if (auto* d = snap_.find("data"); d && d->is_object()) {
        if (auto* ed = d->find(id); ed && ed->is_object()) return *ed;
    }
    return mj::Value::object();
}


std::vector<mj::Value> AutoHubWindow::catalog_of(const std::string& kind) const {
    // 只读快照缓存，绝不在 UI 线程调用 worker（避免阻塞渲染）
    std::lock_guard<std::mutex> lk(snap_mtx_);
    if (auto* e = snap_.find("executors"); e && e->is_array()) {
        for (auto& x : e->items()) {
            if (x.get_str("kind", "") != kind) continue;
            if (auto* c = x.find("catalog"); c && c->is_array() && !c->items().empty()) {
                return add_builtin_maa_tasks(kind, c->items());
            }
        }
    }
    return add_builtin_maa_tasks(kind, {});
}

std::vector<mj::Value> AutoHubWindow::task_groups_of(const std::string& id) const {
    std::lock_guard<std::mutex> lk(snap_mtx_);
    if (auto* e = snap_.find("executors"); e && e->is_array()) {
        for (auto& x : e->items()) {
            if (x.get_str("id", "") != id) continue;
            if (auto* g = x.find("task_groups"); g && g->is_array()) return g->items();
        }
    }
    return {};
}

std::vector<mj::Value> AutoHubWindow::task_presets_of(const std::string& id) const {
    std::lock_guard<std::mutex> lk(snap_mtx_);
    if (auto* e = snap_.find("executors"); e && e->is_array()) {
        for (auto& x : e->items()) {
            if (x.get_str("id", "") != id) continue;
            if (auto* p = x.find("task_presets"); p && p->is_array()) return p->items();
        }
    }
    return {};
}

// catalog → task_list_ 过滤 → 按 task_order_ 重排（与左列显示一致）
std::vector<mj::Value> AutoHubWindow::ordered_catalog_items(const std::string& id) {
    mj::Value cat = hub_->executor_catalog(id);
    std::vector<mj::Value> items;
    if (cat.is_array()) items = cat.items();
    items = add_builtin_maa_tasks(kind_of(id), std::move(items));
    std::vector<mj::Value> ordered;
    for (auto& entry : ordered_task_entries(id, items)) ordered.push_back(entry.second);
    return ordered;
}

// ================================================================ 后台线程
// 即时快照：只读持久化文件，不碰 worker 管道（毫秒级），用于启动首帧
void AutoHubWindow::refresh_snapshot_fast() {
    mj::Value v = hub_->snapshot_fast();
    std::lock_guard<std::mutex> lk(snap_mtx_);
    snap_ = std::move(v);
    ++snap_version_;
}

void AutoHubWindow::debug_select_exec(const std::string& exec_id) {
    for (auto& e : hub_->executors()) {
        if (e.id != exec_id) continue;
        selected_exec_ = exec_id;
        for (auto& kv : task_ui_[selected_exec_]) kv.second.selected = false;
        fprintf(stderr, "[render] selected exec=%s kind=%s\n", selected_exec_.c_str(), e.kind.c_str());
        return;
    }
}

// 测试用：选中指定任务并展开其参数面板（指定执行器优先，否则按任务类型挑选）
void AutoHubWindow::debug_select_task(const std::string& task, const std::string& exec_id) {
    // MaaEnd 专属任务 -> 选 maaend 执行器；否则选 maa 执行器
    bool want_end = true;
    const std::string base = task_type_name(task);
    static const char* kMaaOnly[] = { "StartUp", "CloseDown", "Fight", "Infrast",
                                      "Recruit", "Mall", "Award", "Roguelike",
                                      "Copilot", "Depot", "OperBox", "Reclamation",
                                      "Custom", "OperProgress", "UserDataUpdate",
                                      "DepotMaintain", "SwitchTheme" };
    for (auto* t : kMaaOnly) {
        if (base == t) { want_end = false; break; }
    }
    auto ids = hub_->executors();
    std::string pick, fallback;
    if (!exec_id.empty()) {
        for (auto& e : ids) {
            if (e.id == exec_id) { pick = exec_id; break; }
        }
    }
    if (pick.empty()) {
        for (auto& e : ids) {
            if ((e.kind == "maaend") == want_end) { pick = e.id; break; }
            if (fallback.empty()) fallback = e.id;
        }
    }
    if (pick.empty()) pick = fallback;
    if (pick.empty() && !ids.empty()) pick = ids[0].id;
    if (pick.empty()) return;
    selected_exec_ = pick;
    auto& m = task_ui_[selected_exec_];
    for (auto& kv : m) kv.second.selected = false;
    TaskUiState& ui = m[task];
    ui.selected = true;
    ui.open = true;
    fprintf(stderr, "[render] selected exec=%s task=%s open=%d\n",
            selected_exec_.c_str(), task.c_str(), (int)ui.open);
}

void AutoHubWindow::debug_seed_logs(int count) {
    if (selected_exec_.empty()) {
        auto ids = hub_->executors();
        if (!ids.empty()) selected_exec_ = ids[0].id;
    }
    if (selected_exec_.empty()) return;
    std::vector<mj::Value> events;
    events.reserve((size_t)count);
    const std::string long_line =
        "\u8fd9\u662f\u4e00\u6761\u7528\u4e8e\u6d4b\u8bd5\u7a97\u53e3\u7f29\u653e\u65e5\u5fd7\u533a\u6298\u884c"
        "\u4e0e\u7f13\u5b58\u7684\u6a21\u62df\u4e8b\u4ef6\uff0c\u5305\u542b\u8f83\u957f\u7684\u4e2d\u6587\u4e0e Mixed payload "
        "0123456789 abcdefghijklmnopqrstuvwxyz";
    for (int i = 0; i < count; ++i) {
        mj::Value e = mj::Value::object();
        e.set("id", mj::Value("seed-log-" + std::to_string(i)));
        e.set("ts", mj::Value((int64_t)(1700000000 + i)));
        e.set("exec_id", mj::Value(selected_exec_));
        e.set("category", mj::Value((i % 17 == 0) ? "warning" : "info"));
        e.set("what", mj::Value(long_line + " #" + std::to_string(i)));
        e.set("raw", mj::Value(long_line + " #" + std::to_string(i)));
        e.set("task", mj::Value("Dungeon"));
        events.push_back(std::move(e));
    }
    {
        std::lock_guard<std::mutex> lk(log_mtx_);
        log_history_[selected_exec_] = std::move(events);
    }
    log_rows_cache_.erase(selected_exec_);
}

std::string AutoHubWindow::debug_resize_bench(int steps) {
    if (steps < 1) steps = 1;
    refresh_snapshot_fast();
    RECT client{};
    if (hwnd_) GetClientRect(hwnd_, &client);
    int W = (client.right - client.left) > 0 ? (client.right - client.left) : 800;
    int H = (client.bottom - client.top) > 0 ? (client.bottom - client.top) : 600;
    int maxW = W, maxH = H;
    std::vector<std::pair<int, int>> sizes;
    static const int kSizes[][2] = {
        { 1400, 900 }, { 1500, 960 }, { 1600, 1000 }, { 1300, 840 },
        { 1200, 760 }, { 1700, 1050 }, { 1000, 640 }, { 1800, 1100 },
    };
    for (int i = 0; i < steps; ++i) {
        auto& s = kSizes[(size_t)(i % 8)];
        sizes.push_back({ s[0], s[1] });
        if (s[0] > maxW) maxW = s[0];
        if (s[1] > maxH) maxH = s[1];
    }
    HDC screen = GetDC(nullptr);
    HDC target = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, maxW, maxH);
    HGDIOBJ old_bmp = SelectObject(target, bmp);
    ReleaseDC(nullptr, screen);

    auto now_ms = [] { return std::chrono::duration<double, std::milli>(
                               std::chrono::steady_clock::now().time_since_epoch()).count(); };

    uint64_t full_before = full_paints_;
    uint64_t preview_before = preview_paints_;
    uint64_t rebuild_before = log_layout_rebuilds_;
    uint64_t wrap_before = log_wrap_rebuilds_;
    double t0 = now_ms();
    paint_client(target, RECT{ 0, 0, W, H });
    double full_first_ms = now_ms() - t0;
    uint64_t full_after_first = full_paints_;
    uint64_t rebuild_first = log_layout_rebuilds_ - rebuild_before;
    uint64_t wrap_first = log_wrap_rebuilds_ - wrap_before;

    if (hwnd_) SendMessageW(hwnd_, WM_ENTERSIZEMOVE, 0, 0);
    double preview_total = 0.0, preview_max = 0.0;
    for (auto& s : sizes) {
        if (hwnd_) {
            SendMessageW(hwnd_, WM_SIZE, SIZE_RESTORED, MAKELPARAM(s.first, s.second));
        }
        double t = now_ms();
        paint_client(target, RECT{ 0, 0, s.first, s.second });
        double dt = now_ms() - t;
        preview_total += dt;
        if (dt > preview_max) preview_max = dt;
    }
    uint64_t full_during = full_paints_ - full_after_first;
    uint64_t previews_during = preview_paints_ - preview_before;
    uint64_t rebuilds_during = log_layout_rebuilds_ - rebuild_before - rebuild_first;
    uint64_t wraps_during = log_wrap_rebuilds_ - wrap_before - wrap_first;
    if (hwnd_) SendMessageW(hwnd_, WM_EXITSIZEMOVE, 0, 0);
    int fw = sizes.back().first, fh = sizes.back().second;
    uint64_t full_before_final = full_paints_;
    t0 = now_ms();
    paint_client(target, RECT{ 0, 0, fw, fh });
    double full_after_ms = now_ms() - t0;
    uint64_t full_final = full_paints_ - full_before_final;
    uint64_t rebuild_final = log_layout_rebuilds_ - rebuild_before - rebuild_first - rebuilds_during;
    uint64_t wrap_final = log_wrap_rebuilds_ - wrap_before - wrap_first - wraps_during;

    SelectObject(target, old_bmp);
    DeleteObject(bmp);
    DeleteDC(target);

    mj::Value out = mj::Value::object();
    out.set("page", mj::Value(page_));
    out.set("exec", mj::Value(selected_exec_));
    out.set("steps", mj::Value((int64_t)steps));
    out.set("width", mj::Value((int64_t)W));
    out.set("height", mj::Value((int64_t)H));
    out.set("final_width", mj::Value((int64_t)fw));
    out.set("final_height", mj::Value((int64_t)fh));
    out.set("full_first_ms", mj::Value(full_first_ms));
    out.set("full_after_ms", mj::Value(full_after_ms));
    out.set("preview_total_ms", mj::Value(preview_total));
    out.set("preview_avg_ms", mj::Value(preview_total / (double)sizes.size()));
    out.set("preview_max_ms", mj::Value(preview_max));
    out.set("preview_frames", mj::Value((int64_t)previews_during));
    out.set("full_frames_during", mj::Value((int64_t)full_during));
    out.set("full_frames_final", mj::Value((int64_t)full_final));
    out.set("log_rebuilds_first", mj::Value((int64_t)rebuild_first));
    out.set("log_rebuilds_during", mj::Value((int64_t)rebuilds_during));
    out.set("log_rebuilds_final", mj::Value((int64_t)rebuild_final));
    out.set("log_wrap_first", mj::Value((int64_t)wrap_first));
    out.set("log_wrap_during", mj::Value((int64_t)wraps_during));
    out.set("log_wrap_final", mj::Value((int64_t)wrap_final));
    out.set("full_paints_total", mj::Value((int64_t)(full_paints_ - full_before)));
    (void)rebuild_final;
    return mj::Value::dump(out);
}

// 测试用：强制打开任务右键菜单
void AutoHubWindow::debug_open_ctx_menu(const std::string& task) {
    if (selected_exec_.empty()) {
        auto ids = hub_->executors();
        if (!ids.empty()) selected_exec_ = ids[0].id;
    }
    ctx_menu_open_ = true;
    ctx_menu_exec_ = selected_exec_;
    ctx_menu_task_ = task;
    ctx_menu_x_ = 420;
    ctx_menu_y_ = 300;
    fprintf(stderr, "[render] ctx menu opened task=%s\n", task.c_str());
}

void AutoHubWindow::debug_open_end_preset() {
    if (selected_exec_.empty() || kind_of(selected_exec_) != "maaend") {
        for (auto& e : hub_->executors()) {
            if (e.kind == "maaend") { selected_exec_ = e.id; break; }
        }
    }
    show_preset_modal_ = true;
    fprintf(stderr, "[render] end preset overlay opened exec=%s\n", selected_exec_.c_str());
}

void AutoHubWindow::debug_apply_end_preset(const std::string& name) {
    std::string pick;
    for (auto& e : hub_->executors()) {
        if (e.kind == "maaend") { pick = e.id; break; }
    }
    if (pick.empty()) {
        fprintf(stderr, "[render] apply-preset: no maaend executor\n");
        return;
    }
    selected_exec_ = pick;
    refresh_snapshot();
    for (auto& p : task_presets_of(pick)) {
        if (p.get_str("name", "") == name) {
            bool ok = apply_maaend_preset(pick, p, true);
            fprintf(stderr, "[render] apply-preset %s exec=%s ok=%d\n",
                    name.c_str(), pick.c_str(), ok ? 1 : 0);
            return;
        }
    }
    fprintf(stderr, "[render] apply-preset %s not found\n", name.c_str());
}

// 测试用：强制打开「添加新任务」浮层
void AutoHubWindow::debug_open_add_task() {
    show_add_task_ = true;
    if (selected_exec_.empty()) {
        auto ids = hub_->executors();
        if (!ids.empty()) selected_exec_ = ids[0].id;
    }
    fprintf(stderr, "[render] add-task overlay opened\n");
}

// 测试用：强制打开「新建执行器」浮层
void AutoHubWindow::debug_open_new_exec() {
    show_new_exec_ = true;
    new_kind_ = 0;
    fprintf(stderr, "[render] new-exec overlay opened\n");
}

void AutoHubWindow::debug_open_new_emu() {
    page_ = "emulators";
    open_new_emu();
    fprintf(stderr, "[render] new-emulator overlay opened\n");
}

// 测试用：打开定时编辑浮层（可强制智能代理选中，验证手动定时器被禁用）
void AutoHubWindow::debug_open_edit_schedule(bool smart_agent) {
    open_edit_schedule(nullptr, selected_exec_);
    edit_sched_agent_ = smart_agent;
    if (smart_agent) edit_sched_force_ = false;
    fprintf(stderr, "[render] edit-schedule overlay opened smart=%d\n", smart_agent ? 1 : 0);
}

// 测试用：直接进入定时详情（默认取第一条有定时的执行器组）
void AutoHubWindow::debug_open_sched_detail(const std::string& exec_id) {
    refresh_snapshot();
    mj::Value snap = snapshot_fields({ "executors", "schedules" });
    std::string pick = exec_id;
    if (pick.empty()) {
        if (auto* sc = snap.find("schedules"); sc && sc->is_object()) {
            if (auto* ent = sc->find("entries"); ent && ent->is_array()) {
                for (const auto& e : ent->items()) {
                    const std::string eid = e.get_str("exec_id", "");
                    if (!eid.empty()) { pick = eid; break; }
                }
            }
        }
    }
    sched_detail_open_ = true;
    sched_detail_exec_ = pick;
    sched_selected_.clear();
    sched_batch_del_armed_ = false;
    show_batch_sched_ = false;
    scroll_["sched-detail"] = 0;
    fprintf(stderr, "[render] schedule detail opened exec=%s\n", pick.c_str());
}

// 测试用：进入首个定时组详情，选中全部定时并打开批量编辑浮层
void AutoHubWindow::debug_open_sched_batch_edit() {
    debug_open_sched_detail("");
    refresh_snapshot();
    mj::Value snap = snapshot_fields({ "schedules" });
    sched_selected_.clear();
    const mj::Value* first = nullptr;
    if (auto* sc = snap.find("schedules"); sc && sc->is_object()) {
        if (auto* ent = sc->find("entries"); ent && ent->is_array()) {
            for (const auto& e : ent->items()) {
                if (e.get_str("exec_id", "") != sched_detail_exec_) continue;
                const std::string sid = e.get_str("id", "");
                if (!sid.empty()) sched_selected_.insert(sid);
                if (!first) first = &e;
            }
        }
    }
    batch_sched_enabled_apply_ = false;
    batch_sched_times_apply_ = false;
    batch_sched_wd_apply_ = false;
    batch_sched_force_apply_ = false;
    batch_sched_close_apply_ = false;
    batch_sched_config_apply_ = false;
    batch_sched_error_.clear();
    if (first) {
        batch_sched_enabled_ = first->get_bool("enabled", true);
        batch_sched_times_ = sched_times_text(*first);
        for (int d = 0; d < 7; ++d) batch_sched_wd_[d] = sched_day_allowed(*first, d);
        batch_sched_force_ = first->get_bool("force_start", false);
        batch_sched_close_ = first->get_bool("close_game_after", false);
        batch_sched_config_ = first->get_str("config", "Default");
    }
    show_batch_sched_ = true;
    fprintf(stderr, "[render] schedule batch overlay opened selected=%zu\n", sched_selected_.size());
}

void AutoHubWindow::merge_log_history(const mj::Value& events) {
    if (!events.is_array()) return;
    std::lock_guard<std::mutex> lk(log_mtx_);
    for (auto& event : events.items()) {
        std::string id = event.get_str("id", "");
        std::string exec = event.get_str("exec_id", "");
        if (exec.empty()) continue;
        if (id.empty()) {
            id = std::to_string((int64_t)event.get_int("ts", 0)) + "|"
               + event.get_str("what", "") + "|" + event.get_str("raw", "");
        }
        if (!log_seen_.insert(id).second) continue;
        // 只留日志列显示/格式化需要的字段（details 等大对象不重复存一份），
        // 与 HubEvent 的负载收缩配合，避免每帧整段历史深拷贝与解析大 JSON。
        mj::Value slim = mj::Value::object();
        for (const char* k : { "id", "ts", "exec_id", "exec_label", "app",
                               "source", "category", "what", "task", "task_id" }) {
            if (const mj::Value* v = event.find(k)) slim.set(k, *v);
        }
        slim.set("raw", event.get_str("raw", ""));
        auto& history = log_history_[exec];
        history.push_back(std::move(slim));
        // 与原生 Core 事件量对齐：一次 MaaEnd 全套约 3k~1w 条 sink 事件，原 2000 上限会截尾；
        // 50k 条仍只存日志显示字段，按需增量格式化，避免历史深拷贝/重解析。
        constexpr size_t kLogHistoryKeep = 50000;
        if (history.size() > kLogHistoryKeep)
            history.erase(history.begin(), history.begin() + 10000);
    }
    if (log_seen_.size() > 200000) {
        log_seen_.clear();
        for (auto& kv : log_history_)
            for (auto& event : kv.second)
                if (!event.get_str("id", "").empty()) log_seen_.insert(event.get_str("id", ""));
    }
}

void AutoHubWindow::clear_log_history(const std::string& id, int64_t cleared_ts) {
    std::lock_guard<std::mutex> lk(log_mtx_);
    auto it = log_history_.find(id);
    if (it == log_history_.end()) return;
    auto& history = it->second;
    history.erase(std::remove_if(history.begin(), history.end(), [&](const mj::Value& event) {
        int64_t ts = event.get_int("ts", 0);
        return ts > 0 && ts <= cleared_ts;
    }), history.end());
}

void AutoHubWindow::clear_once_states(const std::string& id) {
    auto it = task_ui_.find(id);
    if (it == task_ui_.end()) return;
    for (auto& kv : it->second) {
        kv.second.once = false;
        for (auto pt = kv.second.params.begin(); pt != kv.second.params.end(); ) {
            if (pt->first.rfind("__once_", 0) == 0) pt = kv.second.params.erase(pt);
            else ++pt;
        }
    }
}

void AutoHubWindow::poll_wait_and_stop() {
    if (wait_stop_exec_.empty()) return;
    const std::string id = wait_stop_exec_;
    const std::string running = hub_->running_task_of(id);
    if (task_type_name(running) != "Roguelike") {
        wait_stop_exec_.clear();
        set_notice("肉鸽任务已结束，无需停止");
        return;
    }
    bool battle_done = false;
    {
        std::lock_guard<std::mutex> lk(log_mtx_);
        auto it = log_history_.find(id);
        if (it != log_history_.end()) {
            for (auto event = it->second.rbegin(); event != it->second.rend(); ++event) {
                if (event->get_str("what", "") != "StageDrops") continue;
                if ((int64_t)event->get_int("ts", 0) >= (int64_t)wait_stop_started_) battle_done = true;
                break;
            }
        }
    }
    const bool timed_out = util::now_sec() - wait_stop_started_ >= WAIT_STOP_TIMEOUT_SEC;
    if (!battle_done && !timed_out) return;
    wait_stop_exec_.clear();
    if (task_type_name(hub_->running_task_of(id)) != "Roguelike") {
        set_notice("肉鸽任务已结束，无需停止");
        return;
    }
    post_action([this, id] { hub_->request_stop_executor(id); }, "停止");
    set_notice(timed_out ? "等待战斗超时，已请求停止" : "当前战斗已结束，已请求停止");
}

void AutoHubWindow::refresh_snapshot() {
    double now = util::now_sec();
    if (!no_backend_ && now - last_emu_refresh_ >= 3.0) {
        hub_->emulators().refresh_status();
        last_emu_refresh_ = now;
    }
    if (!no_backend_) hub_->emulators().poll_launches();
    mj::Value s = hub_->snapshot();
    // 日志显示量对齐原生 Core：按单调事件序号把上次刷新后的全部事件并入历史，
    // 不再只取 recent_events(500) 的尾窗口（突发 >500 条/500ms 时会静默丢行）。
    auto fresh = hub_->events_since(last_log_event_seq_);
    if (!fresh.empty()) {
        mj::Value events = mj::Value::array();
        events.items().reserve(fresh.size());
        for (auto& event : fresh) {
            if (event->seq_ > last_log_event_seq_) last_log_event_seq_ = event->seq_;
            events.push(event->to_json());
        }
        merge_log_history(events);
    }
    std::lock_guard<std::mutex> lk(snap_mtx_);
    snap_ = std::move(s);
    ++snap_version_;
}

std::string AutoHubWindow::stage_server(const std::string& id) const {
    mj::Value startup = hub_->task_params(id, "StartUp");
    if (auto* client = startup.find("client_type")) {
        if (client->is_number()) {
            static const char* const clients[] = {
                "Official", "Bilibili", "txwy", "YoStarEN", "YoStarJP", "YoStarKR"
            };
            int64_t index = client->as_int(0);
            if (index >= 0 && index < (int64_t)(sizeof(clients) / sizeof(clients[0]))) {
                return clients[index];
            }
        } else if (client->is_string()) {
            return client->as_string();
        }
    }
    return "Official";
}

void AutoHubWindow::refresh_stage_activity() {
    const std::string cache = util::data_sub("state") + "\\StageActivityV2.json";
    AppSettings settings = hub_->app_settings();
    std::string body = CoreManager::fetch_url(
        "https://api.maa.plus/MaaAssistantArknights/api/gui/StageActivityV2.json",
        8000, &settings);
    if (!body.empty()) {
        try {
            mj::Value root = mj::Parser(body).parse();
            if (!root.is_object()) body.clear();
        } catch (...) {
            body.clear();
        }
    }
    if (body.empty()) {
        util::trace("stage activity refresh failed; using cached data");
        return;
    }
    stage_catalog::write_text_file(cache, body);
    {
        std::lock_guard<std::mutex> lk(stage_mtx_);
        stage_activity_text_ = std::move(body);
        ++stage_activity_revision_;
    }
    PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
}

void AutoHubWindow::ensure_stage_catalog(const std::string& id) {
    // 先把后台已构建好的目录切换给 UI 线程（O(1)，无阻塞 I/O）
    {
        std::lock_guard<std::mutex> lk(stage_mtx_);
        if (stage_catalog_ready_) {
            stage_catalog_ = std::move(stage_catalog_pending_);
            stage_catalog_ready_ = false;
        }
    }
    ExecutorEntry executor;
    if (!hub_->get_executor(id, executor)) return;
    CoreInfo core;
    if (!hub_->cores().get(executor.core_id, core)) {
        core = hub_->cores().default_core("maa");
    }
    const std::string server = stage_catalog::normalize_server(stage_server(id));
    uint64_t revision = 0;
    {
        std::lock_guard<std::mutex> lk(stage_mtx_);
        revision = stage_activity_revision_;
    }
    const double now = util::now_sec();
    std::string key = id + "|" + core.path + "|" + server + "|" + std::to_string(revision)
                    + "|" + std::to_string((int64_t)(now / 60.0));
    {
        std::lock_guard<std::mutex> lk(stage_mtx_);
        if (key == stage_catalog_key_) return;
    }

    auto build_cat = [this, core_path = core.path, server, now]() {
        mj::Value stage_root = mj::Value::array();
        mj::Value item_root = mj::Value::object();
        std::string item_text = stage_catalog::read_text_file(core_path + "\\resource\\item_index.json");
        if (!item_text.empty()) {
            try { item_root = mj::Parser(item_text).parse(); } catch (...) {}
        }
        std::string activity_text;
        {
            std::lock_guard<std::mutex> lk(stage_mtx_);
            activity_text = stage_activity_text_;
        }
        if (activity_text.empty()) {
            activity_text = stage_catalog::read_text_file(util::data_sub("state") + "\\StageActivityV2.json");
        }
        if (activity_text.empty()) {
            activity_text = stage_catalog::read_text_file(core_path + "\\cache\\gui\\StageActivityV2.json");
        }
        mj::Value activity_root = mj::Value::object();
        if (!activity_text.empty()) {
            try { activity_root = mj::Parser(activity_text).parse(); } catch (...) {}
        }
        return stage_catalog::build(stage_root, activity_root, item_root, server, now);
    };

    if (offscreen_) {
        stage_catalog_ = build_cat();
        stage_catalog_key_ = std::move(key);
        return;
    }

    {
        std::lock_guard<std::mutex> lk(stage_mtx_);
        if (stage_catalog_loading_key_ == key) return;
        stage_catalog_loading_key_ = key;
    }
    post_action([this, key, build_cat] {
        auto built = build_cat();
        {
            std::lock_guard<std::mutex> lk(stage_mtx_);
            stage_catalog_pending_ = std::move(built);
            stage_catalog_ready_ = true;
            stage_catalog_key_ = key;
            if (stage_catalog_loading_key_ == key) stage_catalog_loading_key_.clear();
        }
        if (hwnd_) PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
    }, "");
}

void AutoHubWindow::backend_loop() {
    // 渐进式启动：先立刻产出「即时快照」（只读持久化，毫秒级），
    // 让左侧执行器立即可见；worker 启动/核心加载在后台并行进行，就绪后增量刷新。
    double t0 = util::now_sec();
    hub_->ensure_default_executors();
    refresh_snapshot_fast();                       // ← 即时帧（不等 worker）
    double t1 = util::now_sec();
    PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);        // 立刻让 UI 画出来
    hub_->start_all();                             // 并行拉起 worker + 加载核心
    double t2 = util::now_sec();
    hub_->refresh_catalogs();
    refresh_snapshot();
    double t3 = util::now_sec();
    PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
    fprintf(stderr, "[startup] first_paint=%.0fms start_all=%.0fms full_ready=%.0fms\n",
            (t1 - t0) * 1000, (t2 - t1) * 1000, (t3 - t0) * 1000);
    if (!offscreen_ && hub_->settings().get().start_run) {
        hub_->run_startup_tasks();
    }
    refresh_stage_activity();
    stage_activity_checked_ = util::now_sec();
    while (running_) {
        double stage_now = util::now_sec();
        if (stage_activity_checked_ <= 0.0 || stage_now - stage_activity_checked_ > 6 * 3600.0) {
            refresh_stage_activity();
            stage_activity_checked_ = stage_now;
        }
        // ---- 自动更新：启动检查 + 定时检查（对齐 MAA CheckOnStartup / CheckOnSchedule）
        // 二者都在 backend 线程执行，不占 UI 线程。
        {
            AppSettings st = hub_->app_settings();
            double now = util::now_sec();
            bool due = false;
            if (!startup_checked_) {
                startup_checked_ = true;
                if (st.update_check_on_start) due = true;
            } else if (st.update_check_on_schedule && last_update_check_ > 0
                       && now - last_update_check_ > 6 * 3600.0) {
                due = true;
            }
            if (due && !update_checking_.exchange(true)) {
                for (const char* k : { "maa", "maaend", "src" }) {
                    CoreInfo c = hub_->cores().default_core(k);
                    if (c.id.empty()) continue;
                    UpdateInfo ui = CoreManager::check_update(k, c.version, c.release_tag, &st);
                    ui.kind = k;
                    {
                        std::lock_guard<std::mutex> lk(upd_mtx_);
                        update_infos_[k] = ui;
                        update_info_ = ui;
                        has_update_info_ = true;
                    }
                    // r28 两级开关：核心管理页每类核心的「自动更新」决定是否自动处理；
                    // 处理粒度由设置页「自动下载/自动安装」决定。
                    const std::string ks = k;
                    const bool auto_on = ks == "maa" ? st.update_auto_maa
                                       : ks == "maaend" ? st.update_auto_maaend : st.update_auto_src;
                    util::trace(std::string("autoupd k=") + k + " ok=" + (ui.ok ? "1" : "0") +
                                " has_update=" + (ui.has_update ? "1" : "0") +
                                " auto=" + (auto_on ? "1" : "0") +
                                " dl=" + (st.update_auto_download ? "1" : "0") +
                                " inst=" + (st.update_auto_install ? "1" : "0") +
                                " url=" + (ui.download_url.empty() ? "0" : "1") +
                                (ui.ok ? "" : (" err=" + ui.error)));
                    if (ui.ok && ui.has_update) {
                        if (auto_on && st.update_auto_download && !ui.download_url.empty()) {
                            set_notice("发现新版本 " + ui.latest + "，自动下载中…");
                            struct ProgressReset { std::atomic<int>& p; ~ProgressReset() { p = -1; } } resetProgress{dl_progress_};
                            dl_progress_ = 0;
                            {
                                std::lock_guard<std::mutex> lk(msg_mtx_);
                                dl_stage_ = "下载";
                            }
                            std::string installed;
                            std::string id = CoreManager::pull_core(
                                k, ui.download_url, "", &dl_progress_, &dl_stage_, &st,
                                ui.latest_tag, /*set_default=*/st.update_auto_install,
                                ui.asset_sha256, &installed, nullptr, &msg_mtx_, ui.latest);

                            if (!id.empty()) {
                                hub_->cores().reload();
                                if (st.update_auto_install) {
                                    hub_->ensure_default_executors();
                                    { std::lock_guard<std::mutex> lk(msg_mtx_); dl_stage_ = "同步执行器"; }
                                    hub_->sync_executors_to_latest_core(k);
                                    std::lock_guard<std::mutex> lk(upd_mtx_);
                                    update_infos_[k].has_update = false;
                                    update_info_.has_update = false;
                                }
                            }
                            std::string err_stage;
                            if (id.empty()) {
                                std::lock_guard<std::mutex> lk(msg_mtx_);
                                err_stage = dl_stage_;
                            }
                            set_notice(id.empty()
                                           ? ("自动更新失败：" + err_stage)
                                           : (st.update_auto_install
                                                  ? ("已自动更新到 " + installed + " 并同步全部执行器")
                                                  : ("新核心 " + installed
                                                     + " 已下载登记（自动安装未开启，未切换默认，"
                                                       "可在核心管理页手动设为默认）")));
                        } else {
                            set_notice("发现新版本 " + ui.latest
                                       + (auto_on ? "（设置页「自动下载」未开启）"
                                                  : "（该核心未开启自动更新）"));
                        }
                    }
                }
                last_update_check_ = now;
                update_checking_ = false;
                PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
            }
        }
        std::pair<std::function<void()>, std::string> job;
        bool have_job = false;
        {
            std::lock_guard<std::mutex> lk(action_mtx_);
            if (!actions_.empty()) {
                job = std::move(actions_.front());
                actions_.pop_front();
                have_job = true;
            }
        }
        if (have_job) {
            {
                std::lock_guard<std::mutex> lk(msg_mtx_);
                action_now_ = job.second;
            }
            if (hwnd_) PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);   // 先让「正在处理」出现
            try {
                job.first();
            } catch (const std::exception& e) {
                set_notice(std::string("操作失败: ") + e.what());
            } catch (...) {
                set_notice("操作失败");
            }
            {
                std::lock_guard<std::mutex> lk(msg_mtx_);
                action_now_.clear();
            }
            // 长动作（connect/拉取）执行期间若已请求退出，立即跳出不再刷新
            if (!running_) return;
            refresh_snapshot();
            PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
        } else {
            refresh_snapshot();
            // 随执行器启停：模拟器状态与绑定执行器状态随时对齐（启动/空闲/手动改动都能追平）。
            if (!offscreen_) hub_->reconcile_follow_emulators();
            poll_task_states();   // 同步左列任务状态点（运行中 -> 完成/出错）
            if (!offscreen_ && running_ && !hub_->any_executor_busy()) {
                double now = util::now_sec();
                std::string cur_sel = hub_->settings().get().last_exec_id;
                std::vector<std::string> candidates;
                std::string sel_kind;
                {
                    std::lock_guard<std::mutex> lk(snap_mtx_);
                    if (auto* exs = snap_.find("executors"); exs && exs->is_array()) {
                        for (auto& x : exs->items()) {
                            if (x.get_str("id", "") == cur_sel) {
                                sel_kind = x.get_str("kind", "");
                                candidates.push_back(cur_sel);
                                break;
                            }
                        }
                        for (auto& x : exs->items()) {
                            std::string k = x.get_str("kind", "");
                            if (k != sel_kind) {
                                candidates.push_back(x.get_str("id", ""));
                                break;
                            }
                        }
                    }
                }
                for (const std::string& cid : candidates) {
                    if (!running_) break;
                    bool should_conn = false;
                    {
                        std::lock_guard<std::mutex> lk(snap_mtx_);
                        if (auto* exs = snap_.find("executors"); exs && exs->is_array()) {
                            for (auto& x : exs->items()) {
                                if (x.get_str("id", "") == cid) {
                                    std::string cn = x.get_str("conn", "unknown");
                                    bool gr = x.get_bool("game_running", false);
                                    if (cn != "connected" && gr && (now - last_auto_conn_[cid]) >= 10.0) {
                                        should_conn = true;
                                    }
                                    break;
                                }
                            }
                        }
                    }
                    if (should_conn) {
                        last_auto_conn_[cid] = now;
                        apply_startup_connect(cid);
                        hub_->connect_executor(cid);
                        refresh_snapshot();
                    }
                }
            }
            PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
            Sleep(500);
        }
    }
}

// 轮询各执行器的运行任务状态：任务结束后把「运行中」转为「完成/出错」
void AutoHubWindow::poll_task_states() {
    auto ids = hub_->executors();
    for (auto& e : ids) {
        if (hub_->is_seq_running(e.id)) continue;
        std::string running = hub_->running_task_of(e.id);
        if (running.empty()) continue;
        mj::Value st = hub_->executor_status(e.id, 0);
        // worker 已停止/停止中，或该执行器没有正在跑的任务 => 结束
        std::string run_st = st.get_str("run", "");
        bool busy = st.get_bool("busy", false) || run_st == "running" || run_st == "stopping";
        if (!busy) {
            std::string err = st.get_str("last_error", "");
            hub_->set_task_result(e.id, running, err.empty() ? "ok" : "error");
            hub_->set_running_task(e.id, "");
        }
    }
}

bool AutoHubWindow::post_action(std::function<void()> fn, const std::string& busy_text) {
    std::lock_guard<std::mutex> lk(action_mtx_);
    // 队列上限：满了就明确拒绝，不能静默丢掉已经受理的动作
    if (actions_.size() >= 8) return false;
    actions_.push_back({ std::move(fn), busy_text });
    return true;
}

// 模拟器操作：先登记「已受理」，再入队；队列满时立刻撤销并说明原因。
// 用户点下去就能看到反馈，不必等启动/ADB 这类慢动作跑完。
bool AutoHubWindow::post_emu_action(const std::string& emu_id, const std::string& pending_text,
                                   std::function<void()> fn, const std::string& busy_text) {
    {
        std::lock_guard<std::mutex> lk(msg_mtx_);
        emu_pending_[emu_id] = pending_text;
    }
    const bool queued = post_action(std::move(fn), busy_text);
    if (!queued) {
        std::lock_guard<std::mutex> lk(msg_mtx_);
        emu_pending_.erase(emu_id);
        emu_msg_ = busy_text + "失败：操作队列已满，请稍后重试";
    }
    if (hwnd_) PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
    return queued;
}

void AutoHubWindow::set_notice(const std::string& s) {
    {
        // r24：core_msg_ 被 backend/post_action 线程写、UI 线程读，必须同锁
        std::lock_guard<std::mutex> lk(msg_mtx_);
        core_msg_ = s;
    }
    std::lock_guard<std::mutex> lk(snap_mtx_);
    ++snap_version_;
}

// ================================================================ 动作
void AutoHubWindow::action_create_executor() {
    std::string kind = new_kind_ == 0 ? "maa" : (new_kind_ == 1 ? "maaend" : "src");
    std::string label = new_label_;
    if (label.empty()) {
        // 留空时按同类实例数顺延编号，避免出现两个同名执行器
        int n = 1;
        for (auto& e : hub_->executors()) {
            if (e.kind == kind) ++n;
        }
        label = (kind == "maa" ? "MAA " : (kind == "maaend" ? "MaaEnd " : "StarRailCopilot ")) + std::to_string(n);
    }
    std::string id = hub_->create_executor(kind, label, "");
    if (id.empty()) {
        const std::string why = hub_->last_executor_error();
        const std::string kind_name = kind == "maa" ? "MAA"
                                    : (kind == "maaend" ? "MaaEnd" : "StarRailCopilot");
        if (why.find("没有可用核心") != std::string::npos) {
            // 引导页第 1 步承诺“自动准备对应核心”：缺核心时直接弹出下载窗口，
            // 下载完成后 action_auto_update 会自动创建该类型的默认执行器。
            show_new_exec_ = false;
            show_core_download_ = true;
            set_notice("还没有 " + kind_name + " 核心，已打开下载窗口；下载完成后会自动创建默认执行器");
        } else {
            set_notice("创建失败：" + why);
        }
        return;
    }
    selected_exec_ = id;
    page_ = "executor";
    show_new_exec_ = false;
    new_label_.clear();
    post_action([this, id] { hub_->ensure_worker(id); }, "\u521d\u59cb\u5316\u6267\u884c\u5668");
    set_notice("\u5df2\u521b\u5efa\u6267\u884c\u5668 " + label);
}

void AutoHubWindow::action_save_edit_executor() {
    std::string id = edit_exec_id_;
    std::string kind = edit_exec_kind_;
    if (id.empty() || edit_saving_) return;

    mj::Value patch = mj::Value::object();
    if (!edit_label_.empty()) patch.set("label", edit_label_);

    mj::Value cpatch = mj::Value::object();
    if (kind == "maa" || kind == "src") {
        // 只有用户真的改过绑定才提交 emulator_id：省略 = 保留原绑定，
        // 空串 = 显式解绑。避免快照变化时把索引错配成别的模拟器或直接解绑。
        if (edit_emu_changed_) {
            std::string emu_id;
            if (edit_emu_idx_ > 0 && edit_emu_idx_ - 1 < (int)edit_emu_ids_.size()) {
                emu_id = edit_emu_ids_[(size_t)edit_emu_idx_ - 1];
            }
            patch.set("emulator_id", emu_id);
        }
        const bool unbinding = edit_emu_changed_ && patch.get_str("emulator_id", "").empty();
        if (!unbinding) {
            cpatch.set("adb_path", edit_conn_adb_);
            cpatch.set("address", edit_conn_addr_);
        }
        cpatch.set("config", edit_conn_cfg_.empty() ? "General" : edit_conn_cfg_);
        if (kind == "maa") {
            static const char* kTouch[] = { "maatouch", "minitouch", "adb" };
            cpatch.set("touch_mode", kTouch[std::clamp(edit_conn_touch_, 0, 2)]);
        } else {
            cpatch.set("mode", "adb");
        }
    } else {
        static const char* kSc[] = { "screendc", "framepool", "dxgidesktopdup", "gdi", "printwindow" };
        static const char* kIn[] = { "seize", "sendmessage", "postmessage", "legacyevent" };
        cpatch.set("screencap_method", kSc[std::clamp(edit_end_sc_, 0, 4)]);
        cpatch.set("mouse_method", kIn[std::clamp(edit_end_mm_, 0, 3)]);
        cpatch.set("keyboard_method", kIn[std::clamp(edit_end_km_, 0, 3)]);
    }

    edit_saving_ = true;
    {
        std::lock_guard<std::mutex> lk(msg_mtx_);
        edit_save_state_ = 0;
        edit_save_err_.clear();
    }
    // 一次校验、一次落盘、至多重启一次 worker；回调带真实错误。
    const bool queued = post_action([this, id, patch, cpatch] {
        std::string err;
        const bool ok = hub_->update_executor(id, patch, cpatch, err);
        {
            std::lock_guard<std::mutex> lk(msg_mtx_);
            edit_save_state_ = ok ? 1 : 2;
            edit_save_err_ = ok ? std::string() : err;
        }
        if (ok) {
            set_notice("\u5df2\u4fdd\u5b58\u6267\u884c\u5668\u914d\u7f6e");
            refresh_snapshot();
        }
    }, "\u4fdd\u5b58\u6267\u884c\u5668\u914d\u7f6e");
    if (!queued) {
        edit_saving_ = false;
        std::lock_guard<std::mutex> lk(msg_mtx_);
        edit_save_state_ = 2;
        edit_save_err_ = "\u64cd\u4f5c\u961f\u5217\u5df2\u6ee1\uff0c\u8bf7\u7a0d\u540e\u91cd\u8bd5";
    }
    if (hwnd_) PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
}

void AutoHubWindow::action_delete_executor(const std::string& id) {
    if (id.empty()) return;
    if (selected_exec_ == id) {
        selected_exec_.clear();
        for (const auto& e : hub_->executors()) {
            if (e.id != id) { selected_exec_ = e.id; break; }
        }
    }
    post_action([this, id] {
        hub_->remove_executor(id);
        refresh_snapshot();
    }, "\u5220\u9664\u6267\u884c\u5668");
    set_notice("\u5df2\u5220\u9664\u6267\u884c\u5668");
}


void AutoHubWindow::apply_startup_connect(const std::string& id) {
    ExecutorEntry e;
    if (!hub_->get_executor(id, e)) return;
    mj::Value su = hub_->task_params(id, "StartUp");
    if (!su.is_object() || su.members().empty()) return;
    mj::Value patch = mj::Value::object();
    auto set_if_changed = [&](const std::string& key, const mj::Value& value) {
        if (mj::Value::dump(e.connect[key]) != mj::Value::dump(value)) patch.set(key, value);
    };

    if (const auto* detect = su.find("auto_detect"); detect && detect->is_bool()) {
        bool always = su.get_bool("always_auto_detect", false);
        if (detect->as_bool(false) || always) {
            const bool need_detect = always
                || e.connect.get_str("address", "").empty()
                || e.connect.get_str("mode", "win32") != "adb";
            if (need_detect) {
                util::AdbDevice device;
                if (util::detect_adb(device)) {
                    set_if_changed("mode", mj::Value("adb"));
                    set_if_changed("adb_path", mj::Value(device.adb_path));
                    set_if_changed("address", mj::Value(device.address));
                    set_if_changed("config", mj::Value(device.config));
                }
            }
        } else {
            // 关闭自动检测后使用手动连接；空地址明确回到 Win32，不沿用上次自动结果。
            set_if_changed("mode", mj::Value("win32"));
            set_if_changed("address", mj::Value(""));
        }
    }
    std::string adb = su.get_str("adb_path", "");
    std::string addr = su.get_str("connect_address", "");
    if (!adb.empty()) set_if_changed("adb_path", mj::Value(adb));
    if (!addr.empty()) {
        set_if_changed("mode", mj::Value("adb"));
        set_if_changed("address", mj::Value(addr));
    }
    // 面板“默认/后台/直连”对应 MaaCore 的 ScreenDC/FramePool/DesktopDupWindow。
    if (auto* sc = su.find("screencap_method"); sc && sc->is_number()) {
        static const int64_t methods[] = { 32, 2, 8 };
        int64_t value = sc->as_int(0);
        if (value >= 0 && value < 3) value = methods[value];
        set_if_changed("screencap_method", mj::Value(value));
    }
    if (auto* touch = su.find("touch_mode")) {
        static const char* modes[] = { "minitouch", "maatouch", "adb" };
        if (touch->is_number()) {
            int64_t index = touch->as_int(0);
            if (index >= 0 && index < 3)
                set_if_changed("touch_mode", mj::Value(modes[index]));
        } else if (touch->is_string()) {
            set_if_changed("touch_mode", *touch);
        }
    }
    // 模拟器启动参数（对齐 MAA「启动设置」：路径/命令/等待秒数，留空自动）
    if (auto* b = su.find("auto_launch_emulator"); b && b->is_bool()) {
        set_if_changed("emulator_launch", *b);
    }
    for (const char* key : { "emulator_path", "emulator_args" }) {
        auto* value = su.find(key);
        if (value && value->is_string()) set_if_changed(key, *value);
    }
    if (auto* wait = su.find("emulator_wait_sec"); wait && wait->is_number()) {
        set_if_changed("emulator_wait_sec", *wait);
    }
    if (!patch.members().empty()) hub_->update_executor_connect(id, patch);
}

void AutoHubWindow::execute_power_action(const std::string& kind) {
    auto set_suspend = [](BOOLEAN hibernate) {
        HMODULE mod = LoadLibraryW(L"powrprof.dll");
        if (!mod) return;
        using Fn = BOOLEAN(WINAPI*)(BOOLEAN, BOOLEAN, BOOLEAN);
        auto fn = reinterpret_cast<Fn>(GetProcAddress(mod, "SetSuspendState"));
        if (fn) fn(hibernate, FALSE, FALSE);
        FreeLibrary(mod);
    };
    if (kind == "hibernate") {
        set_suspend(TRUE);
    } else if (kind == "sleep") {
        set_suspend(FALSE);
    } else if (kind == "shutdown") {
        HANDLE tok = nullptr;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) {
            TOKEN_PRIVILEGES tp{};
            if (LookupPrivilegeValueW(nullptr, L"SeShutdownPrivilege", &tp.Privileges[0].Luid)) {
                tp.PrivilegeCount = 1;
                tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
                AdjustTokenPrivileges(tok, FALSE, &tp, 0, nullptr, nullptr);
            }
            CloseHandle(tok);
        }
        ExitWindowsEx(EWX_SHUTDOWN | EWX_FORCEIFHUNG, 0);
    }
}

void AutoHubWindow::draw_power_countdown_overlay() {
    std::string act;
    double deadline = 0.0;
    {
        std::lock_guard<std::mutex> lk(pa_mtx_);
        act = pending_power_action_;
        deadline = pending_power_deadline_;
    }
    if (act.empty()) return;

    double rem = deadline - util::now_sec();
    if (rem <= 0.0) {
        {
            std::lock_guard<std::mutex> lk(pa_mtx_);
            pending_power_action_.clear();
        }
        execute_power_action(act);
        return;
    }

    RECT cl = logical_client_rect();
    gui_.scrim(cl);
    const int W = 340, H = 148;
    RECT card{ (cl.right - W) / 2, (cl.bottom - H) / 2, (cl.right + W) / 2, (cl.bottom + H) / 2 };
    gui_.round_rect(card, gui_.theme.panel, gui_.theme.warn, 6);

    const wchar_t* act_name = act == "shutdown" ? L"\u5173\u673a"
                             : act == "hibernate" ? L"\u4f11\u7720"
                             : L"\u7761\u7720";
    gui_.text(card.left + 18, card.top + 16,
              L"\u5b8c\u6210\u540e\u52a8\u4f5c\u786e\u8ba4",
              gui_.theme.text, gui_.font_title);
    int secs = (int)ceil(rem);
    if (secs < 1) secs = 1;
    std::wstring msg = std::wstring(L"\u4efb\u52a1\u5df2\u5b8c\u6210\uff0c\u5c06\u5728 ")
                     + std::to_wstring(secs)
                     + L" \u79d2\u540e\u6267\u884c\u300c" + act_name + L"\u300d";
    gui_.text(card.left + 18, card.top + 52, msg, gui_.theme.text, gui_.font);

    RECT cancel_b{ card.right - 190, card.bottom - 44, card.right - 104, card.bottom - 14 };
    RECT now_b{ card.right - 96, card.bottom - 44, card.right - 16, card.bottom - 14 };
    if (gui_.button("pwr-cancel", cancel_b, L"\u53d6\u6d88", 0)) {
        std::lock_guard<std::mutex> lk(pa_mtx_);
        pending_power_action_.clear();
    } else if (gui_.button("pwr-now", now_b, L"\u7acb\u5373\u6267\u884c", 2)) {
        {
            std::lock_guard<std::mutex> lk(pa_mtx_);
            pending_power_action_.clear();
        }
        execute_power_action(act);
    }
}

bool AutoHubWindow::run_post_actions(const std::string& id, const mj::Value& pa) {
    if (!pa.is_object()) return false;
    auto on = [&](const char* k) {
        auto* v = pa.find(k);
        return v && v->as_bool(false);
    };
    bool executed = false;
    bool current_game_close_started = false;
    const bool critical_allowed = !on("if_no_other_maa") || !hub_->any_executor_busy(id);
    if (on("back_to_android_home")) {
        ExecutorEntry e;
        if (hub_->get_executor(id, e) && e.config.get_path_str("connect.mode", "") == "adb") {
            std::string adb = e.config.get_path_str("adb.adb_path", "");
            std::string addr = e.config.get_path_str("adb.address", "");
            if (!adb.empty() && !addr.empty()) {
                std::string adb_out;
                util::run_capture(
                    util::utf8_to_wide("\"" + adb + "\" -s \"" + addr + "\" shell input keyevent 3"),
                    adb_out, 5000);
                executed = true;
            }
        }
    }
    if (on("exit_arknights")) {
        ExecutorEntry e;
        if (hub_->get_executor(id, e)) {
            int64_t tid = 0;
            if (e.kind == "maa") {
                mj::Value p = hub_->task_params(id, "StartUp");
                tid = hub_->run_on_executor(id, "CloseDown", p);
            } else if (e.kind == "src") {
                tid = hub_->run_on_executor(id, "Stop", mj::Value::object());
            } else {
                tid = hub_->run_on_executor(id, "CloseGamePC", mj::Value::object());
            }
            if (tid > 0) {
                executed = true;
                current_game_close_started = true;
                if (on("exit_emulator") || on("lock_screen") || on("sleep")
                            || on("hibernate") || on("shutdown") || on("exit_self")) {
                    for (int i = 0; i < 30; ++i) {
                        Sleep(500);
                        mj::Value st = hub_->executor_status(id, 0);
                        std::string r = st.get_str("run", "idle");
                        if (!st.get_bool("busy", false) && r != "running" && r != "stopping") break;
                    }
                }
            }
        }
    }
    if (on("exit_emulator")) {
        ExecutorEntry e;
        if (hub_->get_executor(id, e)) {
            if (!e.emulator_id.empty()) {
                std::string err;
                hub_->emulators().stop(e.emulator_id, err);
                executed = true;
            } else if (e.config.get_path_str("connect.mode", "") == "adb") {
                std::string adb = e.config.get_path_str("adb.adb_path", "");
                std::string addr = e.config.get_path_str("adb.address", "");
                if (!adb.empty() && !addr.empty()) {
                    std::string adb_out;
                    util::run_capture(
                        util::utf8_to_wide("\"" + adb + "\" -s \"" + addr + "\" emu kill"),
                        adb_out, 5000);
                    executed = true;
                }
            } else {
                util::WindowInfo wi;
                std::string cls = e.config.get_str("game_window_class", "UnityWndClass");
                std::string title = e.config.get_str("game_window_title_regex",
                                                     e.kind == "maa" ? "Arknights" : "Endfield");
                if (util::find_window(cls, title, wi) && wi.hwnd) {
                    PostMessageW(wi.hwnd, WM_CLOSE, 0, 0);
                    executed = true;
                }
            }
        }
    }
    if (on("lock_screen") && critical_allowed) {
        LockWorkStation();
        executed = true;
    }
    std::string pwr = on("shutdown") ? "shutdown"
                    : on("hibernate") ? "hibernate"
                    : on("sleep") ? "sleep" : "";
    if (!pwr.empty() && critical_allowed) {
        {
            std::lock_guard<std::mutex> lk(pa_mtx_);
            pending_power_action_ = pwr;
            pending_power_deadline_ = util::now_sec() + 15.0;
        }
        if (hwnd_) PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
        return true;
    }
    if (on("exit_self") && hwnd_) {
        ExecutorEntry e;
        hub_->get_executor(id, e);
        if (e.kind == "maa") {
            // “退出 MAA”只关闭当前执行器的游戏并断开连接，绝不退出整个 Hub。
            if (current_game_close_started) {
                hub_->disconnect_executor(id);
                executed = true;
            } else {
                mj::Value close_params = hub_->task_params(id, "StartUp");
                std::vector<std::pair<std::string, mj::Value>> close_steps;
                close_steps.emplace_back("CloseDown", std::move(close_params));
                auto alive = alive_;
                bool started = hub_->dispatch_ui_sequence(id, std::move(close_steps), false,
                    [this, alive, id](const std::string&) {
                        if (alive && alive->load()) {
                            post_action([this, id] { hub_->disconnect_executor(id); }, "断开连接");
                        }
                    });
                executed = started;
                if (started) set_notice("正在关闭当前 MAA 的游戏并断开连接");
            }
        } else {
            PostMessageW(hwnd_, WM_COMMAND, IDM_TRAY_EXIT, 0);
            executed = true;
        }
    }
    return executed;
}

void AutoHubWindow::action_connect(const std::string& id) {
    apply_startup_connect(id);
    bool ok = hub_->connect_executor(id);
    set_notice(ok ? "已连接" : "连接失败：" + hub_->executor_status(id).get_str("last_error", ""));
}

void AutoHubWindow::action_disconnect(const std::string& id) {
    hub_->disconnect_executor(id);
    set_notice("已断开");
}


void AutoHubWindow::action_run(const std::string& id, const std::string& task,
                              const mj::Value& params) {
    int64_t tid = hub_->run_on_executor(id, task, params);
    if (tid <= 0) hub_->set_task_result(id, task, "error");
    set_notice(tid > 0 ? task + " 已启动 (task " + std::to_string(tid) + ")"
                       : task + " 启动失败：" + hub_->executor_status(id).get_str("last_error", ""));
}

std::vector<std::pair<std::string, mj::Value>> AutoHubWindow::collect_checked_steps(
    const std::string& id, const std::string& from_task) {
    std::vector<std::pair<std::string, mj::Value>> steps;
    std::vector<mj::Value> items = ordered_catalog_items(id);
    items = add_builtin_maa_tasks(kind_of(id), std::move(items));
    auto entries = ordered_task_entries(id, items);
    size_t start = 0;
    if (!from_task.empty()) {
        bool found = false;
        for (size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].first == from_task
                || task_type_name(entries[i].first) == from_task) {
                start = i;
                found = true;
                break;
            }
        }
        if (!found) return steps;
    }
    auto it = task_ui_.find(id);
    auto cit = task_checks_.find(id);
    for (size_t i = start; i < entries.size(); ++i) {
        const std::string& key = entries[i].first;
        if (key.empty()) continue;
        bool checked = false, once = false;
        mj::Value params = hub_->task_params(id, key);
        if (it != task_ui_.end()) {
            auto tit = it->second.find(key);
            if (tit != it->second.end()) {
                checked = tit->second.checked;
                once = tit->second.once;
                for (auto& kv : tit->second.params) params.set(kv.first, kv.second);
            } else {
                checked = (cit != task_checks_.end() && cit->second.count(key) > 0);
            }
        } else {
            checked = (cit != task_checks_.end() && cit->second.count(key) > 0);
        }
        if (!checked && !once) continue;
        params = Hub::resolve_once_params(params);
        if (task_type_name(key) == "Copilot") {
            std::string error;
            if (!resolve_copilot_params(id, params, error)) {
                set_notice(error);
                continue;
            }
        }
        steps.emplace_back(task_type_name(key), Hub::resolve_once_params(params));
    }
    return steps;
}

void AutoHubWindow::launch_ui_sequence(const std::string& id,
                                      std::vector<std::pair<std::string, mj::Value>> steps,
                                      const char* label_notice) {
    if (steps.empty()) {
        set_notice("\u6ca1\u6709\u53ef\u8fd0\u884c\u7684\u5df2\u52fe\u9009\u4efb\u52a1");
        return;
    }
    const bool has_panel = kind_of(id) == "maa" && std::any_of(steps.begin(), steps.end(),
        [](const auto& step) { return Hub::maa_panel_task(step.first); });
    const bool all_skipped = has_panel && std::all_of(steps.begin(), steps.end(),
        [](const auto& step) { return Hub::maa_panel_skip_reason(step.first, step.second) != nullptr; });
    if (!all_skipped) apply_startup_connect(id);
    mj::Value pa = post_action_copy(id);
    int count = (int)steps.size();
    auto alive = alive_;
    bool started = hub_->dispatch_ui_sequence(
        id, std::move(steps), auto_reload_,
        [this, alive, id, pa](const std::string& status) {
            if (!alive || !alive->load()) return;
            {
                std::lock_guard<std::mutex> lk(once_mtx_);
                once_completed_.insert(id);
            }
            if (hwnd_) PostMessageW(hwnd_, WM_APP_SNAP, 0, 0);
            if (status != "done" && status != "partial") return;
            if (pa.get_bool("skip_on_error", false) && status != "done") return;
            bool executed = run_post_actions(id, pa);
            if (executed && pa.get_bool("once", false)) {
                post_action([this, id] {
                    {
                        std::lock_guard<std::mutex> lk(pa_mtx_);
                        post_action_.erase(id);
                    }
                    save_post_action(id);
                    set_notice("\u5b8c\u6210\u540e\u52a8\u4f5c\u5df2\u6267\u884c\u5e76\u6e05\u7a76");
                }, "\u6e05\u7406\u5b8c\u6210\u540e\u52a8\u4f5c");
            }
        });
    if (started && has_panel) {
        set_notice(all_skipped ? "未执行：所选任务均已跳过，请查看执行器日志"
                               : "队列已提交，识别与跳过详情见执行器日志");
    } else if (started) {
        set_notice(std::string(label_notice) + " (" + std::to_string(count) + " \u4e2a\u4efb\u52a1)");
    } else {
        set_notice("\u5f53\u524d\u6267\u884c\u5668\u6b63\u5728\u8fd0\u884c\u4e2d");
    }
}

bool AutoHubWindow::run_item_if_checked(const std::string& id, const std::string& name) {
    auto it = task_ui_.find(id);
    if (it == task_ui_.end()) return false;
    auto tit = it->second.find(name);
    if (tit == it->second.end()) return false;
    if (!tit->second.checked && !tit->second.once) return false;
    mj::Value params = hub_->task_params(id, name);
    for (auto& kv : tit->second.params) params.set(kv.first, kv.second);
    params = Hub::resolve_once_params(params);
    if (hub_->run_on_executor(id, task_type_name(name), params) > 0) {
        tit->second.once = false;
        for (auto pt = tit->second.params.begin(); pt != tit->second.params.end(); ) {
            if (pt->first.rfind("__once_", 0) == 0) pt = tit->second.params.erase(pt);
            else ++pt;
        }
        return true;
    }
    return false;
}

// 从此处运行：从指定任务开始，依次执行它及其后所有已勾选任务（官方 RunFromHere）
void AutoHubWindow::action_run_from(const std::string& id, const std::string& from_task) {
    auto steps = collect_checked_steps(id, from_task);
    launch_ui_sequence(id, std::move(steps), "\u4ece\u6b64\u5904\u8fd0\u884c");
}

void AutoHubWindow::action_run_checked(const std::string& id) {
    auto steps = collect_checked_steps(id);
    launch_ui_sequence(id, std::move(steps), "Link Start!");
}

void AutoHubWindow::action_propose(const std::string& goal, const std::string& planner) {
    mj::Value p = hub_->propose_plan(goal, planner);
    std::lock_guard<std::mutex> lk(snap_mtx_);
    last_plan_json_ = mj::Value::dump(p);
    ++snap_version_;
}

void AutoHubWindow::action_execute(const std::string& plan_id) {
    bool ok = hub_->execute_plan(plan_id);
    set_notice(ok ? "计划已开始执行" : "计划不存在或无法执行");
}

void AutoHubWindow::action_reject(const std::string& plan_id) {
    hub_->update_plan_status(plan_id, "rejected");
    set_notice("计划已拒绝");
}

void AutoHubWindow::action_stop_exec() {
    hub_->stop_execution();
    set_notice("已请求停止执行");
}

// 注意：以下更新类 action 全部在 backend 线程执行（UI 侧用 post_action 入队），
// 检查最长 5×20s、下载 ~300MB 都不会阻塞界面。
void AutoHubWindow::action_check_update(const std::string& core_id) {
    AppSettings st = hub_->app_settings();
    std::vector<std::string> kinds;
    if (core_id == "maa" || core_id == "maaend" || core_id == "src") {
        kinds.push_back(core_id);
    } else if (!core_id.empty()) {
        CoreInfo c;
        if (hub_->cores().get(core_id, c) && !c.kind.empty()) kinds.push_back(c.kind);
    }
    if (kinds.empty()) {
        kinds.push_back("maa");
        kinds.push_back("maaend");
        kinds.push_back("src");
    }
    auto kind_label = [](const std::string& k) {
        return k == "maa" ? std::string("MAA")
             : (k == "maaend" ? std::string("MaaEnd") : std::string("SRC"));
    };
    int upd_cnt = 0;
    std::string summary;
    std::string first_err;
    for (const std::string& k : kinds) {
        CoreInfo c = hub_->cores().default_core(k);
        UpdateInfo ui = CoreManager::check_update(k, c.version, c.release_tag, &st);
        ui.kind = k;
        {
            std::lock_guard<std::mutex> lk(upd_mtx_);
            update_infos_[k] = ui;
            update_info_ = ui;
            has_update_info_ = true;
        }
        if (ui.ok) {
            if (ui.has_update) {
                ++upd_cnt;
                if (!summary.empty()) summary += " / ";
                summary += kind_label(k) + " " + ui.latest;
            }
        } else if (first_err.empty()) {
            first_err = ui.error;
        }
    }
    last_update_check_ = util::now_sec();
    if (upd_cnt > 0) {
        set_notice("发现新版本: " + summary);
    } else if (!first_err.empty()) {
        set_notice("更新检查失败：" + first_err);
    } else {
        set_notice("核心均已是最新版本");
    }
}

// 一键更新：检查 → 下载 → 校验 sha256 → 安装 → 同步复制给全部同类执行器
void AutoHubWindow::action_auto_update(const std::string& kind) {
    const std::string label = kind == "maa" ? "MAA" : (kind == "maaend" ? "MaaEnd" : "SRC");
    CoreInfo c = hub_->cores().default_core(kind);
    AppSettings st = hub_->app_settings();
    struct ProgressReset { std::atomic<int>& p; ~ProgressReset() { p = -1; } } resetProgress{dl_progress_};
    { std::lock_guard<std::mutex> lk(msg_mtx_); dl_stage_ = label + " · 检查版本"; }
    dl_progress_ = 0;
    UpdateInfo ui = CoreManager::check_update(kind, c.version, c.release_tag, &st);
    ui.kind = kind;
    {
        std::lock_guard<std::mutex> lk(upd_mtx_);
        update_infos_[kind] = ui;
        update_info_ = ui;
        has_update_info_ = true;
    }
    last_update_check_ = util::now_sec();
    if (!ui.ok) {
        set_notice("更新检查失败：" + ui.error);
        return;
    }
    if (!ui.has_update) {
        set_notice(label + " 已是最新版本 " + ui.latest);
        return;
    }
    if (ui.download_url.empty()) {
        set_notice("未找到可用的下载地址");
        return;
    }
    set_notice("开始下载 " + ui.latest + " …");
    dl_progress_ = 0;
    {
        std::lock_guard<std::mutex> lk(msg_mtx_);
        dl_stage_ = "下载";
    }
    std::string installed;
    bool unchanged = false;
    std::string id = CoreManager::pull_core(kind, ui.download_url, "", &dl_progress_, &dl_stage_,
                                            &st, ui.latest_tag, /*set_default=*/true,
                                            ui.asset_sha256, &installed, &unchanged, &msg_mtx_, ui.latest);

    if (id.empty()) {
        std::string err_stage;
        {
            std::lock_guard<std::mutex> lk(msg_mtx_);
            err_stage = dl_stage_;
        }
        set_notice(std::string(c.id.empty() ? "下载核心失败：" : "更新核心失败：") + err_stage);
        return;
    }
    hub_->cores().reload();
    hub_->ensure_default_executors();
    { std::lock_guard<std::mutex> lk(msg_mtx_); dl_stage_ = "同步执行器"; }
    hub_->sync_executors_to_latest_core(kind);
    {
        std::lock_guard<std::mutex> lk(upd_mtx_);
        update_infos_[kind].has_update = false;
        update_info_.has_update = false;
    }
    refresh_snapshot();
    set_notice(unchanged ? ("已是最新核心（" + installed + "），已同步执行器")
                         : (std::string(c.id.empty() ? "已下载核心 " : "已更新到 ") + installed + "，已复制同步全部执行器"));
}

// ================================================================ 设置页
void AutoHubWindow::page_settings(RECT content) {
    // 首次进入从快照回填（官方 SettingsView 多组设置）。
    // 快照还没到（后端线程未产出第一份 snapshot）时保持 settings_loaded_=false，
    // 下一帧重试——避免用空快照回填把默认值冲掉。
    if (!settings_loaded_) {
        mj::Value snap = snapshot_fields({ "settings" });
        if (auto* s = snap.find("settings")) {
            AppSettings st = AppSettings::from_json(*s);
            set_proxy_mode_ = st.proxy_mode == "http" ? 1 :
                              st.proxy_mode == "socks5" ? 2 : 0;
            set_proxy_host_ = st.proxy_host;
            set_proxy_port_ = std::to_string(st.proxy_port);
            set_proxy_user_ = st.proxy_user;
            set_proxy_pass_ = st.proxy_pass;
            set_cdk_ = st.mirrorchyan_cdk;
            set_llm_enabled_ = st.llm_enabled;
            set_llm_url_ = st.llm_base_url;
            set_llm_key_ = st.llm_api_key;
            set_llm_model_ = st.llm_model;
            set_theme_ = st.theme;
            // 启动 / 更新复选框也只在回填时赋值一次；放在每帧会覆盖用户点击
            set_auto_start_   = st.auto_start;
            set_start_min_    = st.start_minimized;
            set_start_run_    = st.start_run;
            set_upd_check_    = st.update_check_on_start;
            set_upd_sched_    = st.update_check_on_schedule;
            set_upd_dl_       = st.update_auto_download;
            set_upd_install_  = st.update_auto_install;
            set_upd_channel_  = st.update_version_type == "beta" ? 1
                              : st.update_version_type == "nightly" ? 2 : 0;
            set_upd_source_   = st.update_source == "github" ? 1
                              : st.update_source == "mirrorchyan" ? 2 : 0;
            set_gh_token_     = st.github_token;
            auto inf_idx = [](const std::string& v) {
                return v == "cpu" ? 1 : v == "directml" ? 2 : v == "webgpu" ? 3 : 0;
            };
            set_inf_maa_ = inf_idx(st.inference_maa);
            set_inf_maaend_ = inf_idx(st.inference_maaend);
            settings_loaded_ = true;
        }
    }

    // 右侧固定设置分类快速跳转；左侧滚动区让出导航列宽度，避免文字被遮挡。
    RECT full = content;
    constexpr int SET_NAV_W = 96;
    constexpr int SET_NAV_GAP = 6;
    const bool show_nav = (full.right - full.left) > 320;
    if (show_nav) content.right = full.right - SET_NAV_W - SET_NAV_GAP;

    int view_h = content.bottom - content.top;
    int& measured = content_h_["settings"];
    int ch = measured > 0 ? measured : (std::max)(view_h, 920);
    float& sy = scroll_["settings"];
    gui_.begin_scroll(content, ch, sy);

    int rr = content.right - 12;
    int y0 = content.top - (int)sy;
    int y = y0;
    // 全页统一标签列宽：地址/代理/Mirror酱/GitHub Token/更新渠道/LLM 输入框同一条左对齐线
    const int FORM_LBL = 110;
    std::map<std::string, int> anchors;
    auto group = [&](const char* id, const wchar_t* title) {
        // 官方设置页是 HandyControl TitleElement：小节标题为普通加粗文字 + 分隔线，
        // 不是整块主色高亮条
        if (id) anchors[id] = y - y0;
        gui_.text(content.left, y + 2, title, gui_.theme.text, gui_.font_bold);
        y += 22;
        gui_.divider({ content.left, y, rr, y + 1 });
        y += 10;
    };
    auto note = [&](const std::wstring& text) {
        int lines = 1;
        for (wchar_t c : text) if (c == L'\n') ++lines;
        gui_.text(content.left, y, text, gui_.theme.dim, gui_.font_small);
        y += lines * 18 + 8;
    };

    // ---------------- 更新与代理 ----------------
    group("proxy", L"\u66f4\u65b0\u4e0e\u4ee3\u7406");
    int mi = gui_.option_strip("set-proxy-mode",
                               { content.left, y, content.left + 330, y + 26 },
                               { L"\u4e0d\u4f7f\u7528\u4ee3\u7406", L"HTTP \u4ee3\u7406",
                                 L"SOCKS5 \u4ee3\u7406" }, set_proxy_mode_);
    if (mi >= 0) set_proxy_mode_ = mi;
    y += 32;
    if (set_proxy_mode_ != 0) {
        // 标签统一 110px（与页面其他表单同列），输入框等宽（地址/端口一行，用户名/密码一行）
        const int PL = FORM_LBL;
        int half = (rr - content.left - PL - 12 - 52) / 2;
        gui_.text(content.left, y + 4, L"\u5730\u5740", gui_.theme.dim, gui_.font_small);
        gui_.text_input("set-proxy-host", { content.left + PL, y, content.left + PL + half, y + 26 },
                        set_proxy_host_, L"127.0.0.1");
        gui_.text(content.left + PL + half + 12, y + 4, L"\u7aef\u53e3",
                  gui_.theme.dim, gui_.font_small);
        gui_.text_input("set-proxy-port",
                        { content.left + PL + half + 12 + 40, y, rr, y + 26 },
                        set_proxy_port_, L"7890");
        y += 30;
        gui_.text(content.left, y + 4, L"\u7528\u6237\u540d", gui_.theme.dim, gui_.font_small);
        gui_.text_input("set-proxy-user", { content.left + PL, y, content.left + PL + half, y + 26 },
                        set_proxy_user_, L"\u53ef\u9009");
        gui_.text(content.left + PL + half + 12, y + 4, L"\u5bc6\u7801",
                  gui_.theme.dim, gui_.font_small);
        gui_.text_input("set-proxy-pass",
                        { content.left + PL + half + 12 + 40, y, rr, y + 26 },
                        set_proxy_pass_, L"\u53ef\u9009", 0, true);
        y += 34;
    }
    gui_.text(content.left, y + 4, L"Mirror\u9171 CDK", gui_.theme.dim, gui_.font_small);
    gui_.text_input("set-cdk", { content.left + FORM_LBL, y, rr, y + 26 },
                    set_cdk_, L"\u586b\u5199\u540e\u4f18\u5148\u4f7f\u7528 Mirror\u9171 \u4e0b\u8f7d", 0, true);
    y += 32;
    note(L"\u7559\u7a7a\u5219\u6309 GitHub \u2192 gh-proxy \u2192 ghfast \u2192 moeyy \u987a\u5e8f\u56de\u9000");

    // ---------------- 连接设置 ----------------
    group("connect", L"\u8fde\u63a5\u8bbe\u7f6e");
    note(L"\u5b98\u65b9\u5171 24 \u9879\u3002AutoHub \u5df2\u5b9e\u73b0\u5176\u6838\u5fc3\u90e8\u5206\uff1a\n"
         L"\u81ea\u52a8\u68c0\u6d4b\u8fde\u63a5\u3001\u6bcf\u6b21\u91cd\u65b0\u68c0\u6d4b\u3001"
         L"\u8fde\u63a5\u914d\u7f6e\u3001\u8fde\u63a5\u5730\u5740\u3001\u622a\u56fe\u65b9\u5f0f\u3001\u9f20\u6807\u8f93\u5165\u3001\n"
         L"\u952e\u76d8\u8f93\u5165\u3001\u89e6\u63a7\u6a21\u5f0f\u3002\n"
         L"\u8fd9\u4e9b\u9879\u76ee\u524d\u5728\u5404\u6267\u884c\u5668\u7684\u300c\u5f00\u59cb\u5524\u9192\u300d\u4efb\u52a1\u9762\u677f\u4e2d\u914d\u7f6e\uff08\u6bcf\u6267\u884c\u5668\u72ec\u7acb\uff09\uff1b\n"
         L"\u5176\u4f59\u4e3a\u6a21\u62df\u5668\u4e13\u5c5e\uff08ADB \u66ff\u6362\u3001\u7a97\u53e3\u6062\u590d\u7b49\uff09\u3002");

    // ---------------- 推理后端 ----------------
    group("inference", L"\u63a8\u7406\u540e\u7aef");
    {
        const std::vector<std::wstring> inf_opts{ L"\u81ea\u52a8", L"CPU", L"DirectML", L"WebGPU" };
        gui_.text(content.left, y + 4, L"MAA", gui_.theme.dim, gui_.font_small);
        int im = gui_.option_strip("set-inf-maa",
                                   { content.left + FORM_LBL, y, rr, y + 26 },
                                   inf_opts, set_inf_maa_);
        if (im >= 0) set_inf_maa_ = im;
        y += 32;
        gui_.text(content.left, y + 4, L"MaaEnd", gui_.theme.dim, gui_.font_small);
        int ie = gui_.option_strip("set-inf-maaend",
                                   { content.left + FORM_LBL, y, rr, y + 26 },
                                   inf_opts, set_inf_maaend_);
        if (ie >= 0) set_inf_maaend_ = ie;
        y += 34;
        note(L"MAA\uff1a\u8d70 MaaCore \u9759\u6001\u9009\u9879\uff08OCR\uff09\uff1b\u81ea\u52a8=\u6838\u5fc3\u9ed8\u8ba4\uff0cDirectML/WebGPU \u81ea\u52a8\u9009\u663e\u5361\u3002\n"
             L"MaaEnd\uff1a\u8d70 MaaFramework \u8d44\u6e90\u9009\u9879\uff1b\u81ea\u52a8\u4f18\u5148 DirectML\u2192WebGPU\u2192CPU\u3002\n"
             L"\u4fee\u6539\u540e\u81ea\u52a8\u91cd\u542f\u5bf9\u5e94\u7c7b\u578b\u7684\u6267\u884c\u5668\u751f\u6548\u3002");
    }

    // ---------------- 界面设置 ----------------
    group("ui", L"\u754c\u9762\u8bbe\u7f6e");
    {
        // 官方 界面设置-界面主题（light/dark/system）
        int cur = set_theme_ == "dark" ? 1 : (set_theme_ == "system" ? 2 : 0);
        int hit = gui_.option_strip("set-theme",
                { content.left, y, content.left + 360, y + 26 },
                { L"\u4eae\u8272", L"\u6697\u8272", L"\u8ddf\u968f\u7cfb\u7edf" }, cur);
        if (hit >= 0) {
            set_theme_ = hit == 1 ? "dark" : hit == 2 ? "system" : "light";
            bool dark = (set_theme_ == "dark");
            if (set_theme_ == "system") {
                HKEY hk = nullptr;
                if (RegOpenKeyExW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        0, KEY_READ, &hk) == ERROR_SUCCESS) {
                    DWORD v = 1, sz = sizeof(v);
                    if (RegQueryValueExW(hk, L"AppsUseLightTheme", nullptr, nullptr,
                            (LPBYTE)&v, &sz) == ERROR_SUCCESS) dark = (v == 0);
                    RegCloseKey(hk);
                }
            }
            gui_.set_theme_mode(dark);
        }
        y += 32;
    }
    {
        CheckState gs = gif_hidden_ ? CheckState::Off : CheckState::On;
        gui_.checkbox3("set-gif-widget", { content.left, y, content.left + 280, y + 24 },
                       L"\u663e\u793a\u53f3\u4e0b\u89d2\u6302\u4ef6", gs);
        gif_hidden_ = (gs != CheckState::On);
        y += 30;
    }
    note(L"\u5b98\u65b9\u8fd8\u652f\u6301\u754c\u9762\u4e3b\u9898\u3001\u8fc7\u6e21\u52a8\u753b\u3001\u5e72\u5458\u540d\u79f0\u8bed\u8a00\u3001"
         L"\u65e5\u5fd7\u5361\u7247\u6837\u5f0f\u7b49\uff08AutoHub \u672a\u5b9e\u73b0\uff09");

            // ---------------- 启动设置（官方 9 项，AutoHub 实现可行子集）----------------
    group("startup", L"\u542f\u52a8\u8bbe\u7f6e");
    {
        // 值已在一次性回填里赋好；这里每帧重赋会覆盖用户勾选
        struct U { const char* key; const wchar_t* label; bool* val; };
        const U us[] = {
            { "set-auto-start", L"\u5f00\u673a\u81ea\u52a8\u542f\u52a8 AutoHub", &set_auto_start_ },
            { "set-start-min",  L"\u542f\u52a8\u540e\u76f4\u63a5\u6700\u5c0f\u5316", &set_start_min_ },
            { "set-start-run",  L"\u542f\u52a8\u540e\u76f4\u63a5\u8fd0\u884c", &set_start_run_ },
        };
        for (auto& u : us) {
            CheckState st = *u.val ? CheckState::On : CheckState::Off;
            gui_.checkbox3(u.key, { content.left, y, content.left + 300, y + 22 },
                           u.label, st);
            *u.val = (st == CheckState::On);
            y += 28;
        }
        note(L"\u5b98\u65b9\u8fd8\u6709\u201c\u81ea\u52a8\u5f00\u542f\u6a21\u62df\u5668 / PC \u5ba2\u6237\u7aef\u201d\u4e0e\u201c\u9644\u52a0\u547d\u4ee4\u201d\uff0cAutoHub \u672a\u5b9e\u73b0\u3002");
    }

    // ---------------- 更新设置（对齐 MAA 官方 Update 组）----------------
    group("update", L"\u66f4\u65b0\u8bbe\u7f6e");
    {
        // 值已在一次性回填里赋好；这里每帧重赋会覆盖用户勾选
        struct U { const char* key; const wchar_t* label; bool* val; };
        const U us[] = {
            { "set-upd-check",   L"\u542f\u52a8\u65f6\u68c0\u67e5\u66f4\u65b0", &set_upd_check_ },
            { "set-upd-sched",   L"\u5b9a\u65f6\u68c0\u67e5\uff08\u8fd0\u884c\u671f\u95f4\u6bcf 6 \u5c0f\u65f6\uff09", &set_upd_sched_ },
            { "set-upd-dl",      L"\u81ea\u52a8\u4e0b\u8f7d\u66f4\u65b0\u5305", &set_upd_dl_ },
            { "set-upd-install", L"\u81ea\u52a8\u5b89\u88c5\uff08\u4e0b\u8f7d\u540e\u8bbe\u4e3a\u9ed8\u8ba4\u6838\u5fc3\uff09", &set_upd_install_ },
        };
        for (auto& u : us) {
            CheckState st = *u.val ? CheckState::On : CheckState::Off;
            gui_.checkbox3(u.key, { content.left, y, content.left + 380, y + 22 },
                           u.label, st);
            *u.val = (st == CheckState::On);
            y += 28;
        }
        gui_.text(content.left, y + 4, L"\u9ed8\u8ba4\u66f4\u65b0\u6e20\u9053", gui_.theme.dim, gui_.font_small);
        int ch_hit = gui_.option_strip("set-upd-channel", { content.left + FORM_LBL, y, content.left + FORM_LBL + 300, y + 26 },
                                       { L"\u6b63\u5f0f\u7248", L"\u6d4b\u8bd5\u7248", L"Nightly" }, set_upd_channel_);
        if (ch_hit >= 0) set_upd_channel_ = ch_hit;
        y += 36;
        gui_.text(content.left, y + 4, L"\u66f4\u65b0\u6e90", gui_.theme.dim, gui_.font_small);
        int src_hit = gui_.option_strip("set-upd-source", { content.left + FORM_LBL, y, content.left + FORM_LBL + 300, y + 26 },
                                        { L"\u81ea\u52a8", L"GitHub", L"Mirror\u9171" }, set_upd_source_);
        if (src_hit >= 0) set_upd_source_ = src_hit;
        y += 36;
        gui_.text(content.left, y + 4, L"GitHub Token", gui_.theme.dim, gui_.font_small);
        gui_.text_input("set-gh-token", { content.left + FORM_LBL, y, rr, y + 26 },
                        set_gh_token_, L"ghp_...\uff08\u53ef\u9009\uff0c\u63d0\u9ad8 API \u9650\u989d\uff09", 0, true);
        y += 36;
        note(L"\u66f4\u65b0\u94fe\u8def\uff1a\u68c0\u67e5 \u2192 \u4e0b\u8f7d \u2192 sha256 \u6821\u9a8c \u2192 \u89e3\u5305 \u2192 \u767b\u8bb0 \u2192 \u8bbe\u4e3a\u9ed8\u8ba4\u6838\u5fc3\u3002");
        note(L"\u6838\u5fc3\u7ba1\u7406\u9875\u53ef\u4e3a MAA / MaaEnd \u5355\u72ec\u9009\u62e9\u66f4\u65b0\u901a\u9053\uff1bSRC \u4ec5\u6b63\u5f0f\u7248\u3002");
    }


// ---------------- 智能规划（LLM）----------------
    group("llm", L"\u667a\u80fd\u89c4\u5212\uff08LLM\uff09");
    {
        CheckState es = set_llm_enabled_ ? CheckState::On : CheckState::Off;
        gui_.checkbox3("set-llm-enabled", { content.left, y, content.left + 240, y + 24 },
                       L"\u542f\u7528 LLM \u89c4\u5212", es);
        set_llm_enabled_ = (es == CheckState::On);
        y += 28;
        // 标签统一占 FORM_LBL 宽，输入框撑满剩余宽度（与上方表单同一条左对齐线）
        const int LBL = FORM_LBL;
        gui_.text(content.left, y + 4, L"Base URL", gui_.theme.dim, gui_.font_small);
        gui_.text_input("set-llm-base", { content.left + LBL, y, rr, y + 26 },
                        set_llm_url_, L"https://api.deepseek.com");
        y += 30;
        gui_.text(content.left, y + 4, L"\u6a21\u578b", gui_.theme.dim, gui_.font_small);
        gui_.text_input("set-llm-model", { content.left + LBL, y, rr, y + 26 },
                        set_llm_model_, L"deepseek-chat");
        y += 30;
        gui_.text(content.left, y + 4, L"API Key", gui_.theme.dim, gui_.font_small);
        gui_.text_input("set-llm-key", { content.left + LBL, y, rr, y + 26 },
                        set_llm_key_, L"sk-...", 0, true);
        y += 30;
        note(L"\u672a\u914d\u7f6e\u6216\u4e0d\u53ef\u8fbe\u65f6\u81ea\u52a8\u9000\u56de\u542f\u53d1\u5f0f\u89c4\u5212");
    }

    // ---------------- 保存 ----------------
    {
        RECT sb{ content.left, y, content.left + 140, y + 30 };
        if (gui_.button("set-save", sb, L"\u4fdd\u5b58\u8bbe\u7f6e", 1)) {
            action_save_settings();
        }
        RECT ib{ content.left + 156, y, content.left + 296, y + 30 };
        if (gui_.button("set-import", ib, L"\u5bfc\u5165\u914d\u7f6e...", 0)) {
            defer_ui([this] { action_import_config(); });
        }
        std::string notice;
        { std::lock_guard<std::mutex> lk(msg_mtx_); notice = core_msg_; }
        if (!notice.empty()) {
            // r24：起点从 +156 移到 +312，原来和「导入配置...」按钮同位置互相遮盖
            gui_.text_clipped({ content.left + 312, y + 6, rr, y + 28 },
                              gui::widen(notice),
                              notice.find("失败") != std::string::npos
                                  ? gui_.theme.err : gui_.theme.ok,
                              gui_.font);
        }
        y += 38;
    }
    measured = y - y0 + 12;
    if (measured < view_h) measured = view_h;
    gui_.end_scroll();
    settings_nav_anchors_ = anchors;
    if (show_nav) {
        // 右侧固定分类导航：不随内容滚动，点击跳到对应分组顶部。
        struct NavItem { const char* id; const wchar_t* label; };
        static const NavItem kNav[] = {
            { "proxy", L"\u66f4\u65b0\u4e0e\u4ee3\u7406" },
            { "connect", L"\u8fde\u63a5\u8bbe\u7f6e" },
            { "inference", L"\u63a8\u7406\u540e\u7aef" },
            { "ui", L"\u754c\u9762\u8bbe\u7f6e" },
            { "startup", L"\u542f\u52a8\u8bbe\u7f6e" },
            { "update", L"\u66f4\u65b0\u8bbe\u7f6e" },
            { "llm", L"\u667a\u80fd\u89c4\u5212" },
        };
        const int nav_n = (int)(sizeof(kNav) / sizeof(kNav[0]));
        const int nav_x = full.right - SET_NAV_W;
        RECT panel{ nav_x, full.top, full.right, (std::min)(full.bottom, full.top + 30 + nav_n * 27 + 8) };
        gui_.round_rect(panel, gui_.theme.card_bg, gui_.theme.border, 4);
        gui_.text(nav_x + 8, full.top + 8, L"\u8bbe\u7f6e\u5206\u7c7b", gui_.theme.dim, gui_.font_small);
        int active = 0;
        const int max_scroll = measured > view_h ? measured - view_h : 0;
        bool keep_clicked = false;
        if (!settings_nav_active_.empty() && settings_nav_target_scroll_ >= 0.0f &&
            std::fabs(sy - settings_nav_target_scroll_) <= 4.0f) {
            for (int i = 0; i < nav_n; ++i) {
                if (settings_nav_active_ == kNav[i].id) {
                    active = i;
                    keep_clicked = true;
                    break;
                }
            }
        }
        if (!keep_clicked) {
            if (!settings_nav_active_.empty() &&
                (settings_nav_target_scroll_ < 0.0f ||
                 std::fabs(sy - settings_nav_target_scroll_) > 4.0f)) {
                settings_nav_active_.clear();
            }
            if (max_scroll > 0 && sy >= (float)max_scroll - 2.0f) {
                active = nav_n - 1;
            } else {
                for (int i = 0; i < nav_n; ++i) {
                    auto it = anchors.find(kNav[i].id);
                    if (it != anchors.end() && sy + 16.0f >= (float)it->second) active = i;
                }
            }
        }
        int ny = full.top + 28;
        for (int i = 0; i < nav_n; ++i) {
            RECT br{ nav_x + 6, ny, full.right - 6, ny + 24 };
            const std::string bid = std::string("set-nav-") + kNav[i].id;
            if (gui_.button(bid.c_str(), br, kNav[i].label, i == active ? 1 : 0)) {
                auto it = anchors.find(kNav[i].id);
                float target = it != anchors.end() ? (float)it->second : 0.0f;
                if (target > (float)max_scroll) target = (float)max_scroll;
                settings_nav_active_ = kNav[i].id;
                settings_nav_target_scroll_ = target;
                scroll_["settings"] = target;
            }
            ny += 27;
        }
    }
}



void AutoHubWindow::action_save_settings() {
    int port = 7890;
    try { port = std::stoi(set_proxy_port_); } catch (...) { port = 7890; }
    std::string mode = set_proxy_mode_ == 1 ? "http" : set_proxy_mode_ == 2 ? "socks5" : "none";
    bool enabled = set_llm_enabled_;
    std::string url = set_llm_url_, key = set_llm_key_, model = set_llm_model_;
    std::string host = set_proxy_host_, user = set_proxy_user_, pass = set_proxy_pass_;
    std::string cdk = set_cdk_;
    std::string theme = set_theme_;
    bool auto_start = set_auto_start_, start_min = set_start_min_, start_run = set_start_run_;
    bool upd_check = set_upd_check_, upd_sched = set_upd_sched_, upd_dl = set_upd_dl_,
         upd_install = set_upd_install_;
    int upd_channel = set_upd_channel_, upd_source = set_upd_source_;
    std::string gh_token = set_gh_token_;
    std::string inf_maa = set_inf_maa_ == 1 ? "cpu" : set_inf_maa_ == 2 ? "directml"
                       : set_inf_maa_ == 3 ? "webgpu" : "auto";
    std::string inf_maaend = set_inf_maaend_ == 1 ? "cpu" : set_inf_maaend_ == 2 ? "directml"
                          : set_inf_maaend_ == 3 ? "webgpu" : "auto";
    post_action([this, mode, host, port, user, pass, cdk, enabled, url, key, model, theme,
                 auto_start, start_min, start_run,
                 upd_check, upd_sched, upd_dl, upd_install, upd_channel, upd_source, gh_token,
                 inf_maa, inf_maaend] {
        // update 返回真实落盘结果；LLM 配置保存后立即生效
        AppSettings prev = hub_->app_settings();
        bool ok = hub_->settings().update([&](AppSettings& s) {
            s.proxy_mode = mode;
            s.proxy_host = host;
            s.proxy_port = port;
            s.proxy_user = user;
            s.proxy_pass = pass;
            s.mirrorchyan_cdk = cdk;
            s.llm_enabled = enabled;
            s.llm_base_url = url;
            s.llm_api_key = key;
            s.llm_model = model;
            s.theme = theme;
            s.auto_start = auto_start;
            s.start_minimized = start_min;
            s.start_run = start_run;
            s.update_check_on_start = upd_check;
            s.update_check_on_schedule = upd_sched;
            s.update_auto_download = upd_dl;
            s.update_auto_install = upd_install;
            s.update_version_type = upd_channel == 1 ? "beta"
                                  : upd_channel == 2 ? "nightly" : "stable";
            s.update_source = upd_source == 1 ? "github"
                            : upd_source == 2 ? "mirrorchyan" : "auto";
            s.github_token = gh_token;
            s.inference_maa = inf_maa;
            s.inference_maaend = inf_maaend;
        });
        if (ok) {
            sync_auto_start_registry(auto_start);
            hub_->reload_llm_config();
            const bool maa_changed = prev.inference_maa != inf_maa;
            const bool end_changed = prev.inference_maaend != inf_maaend;
            const std::string new_chan = upd_channel == 1 ? "beta"
                                       : upd_channel == 2 ? "nightly" : "stable";
            if (prev.update_version_type != new_chan) {
                {
                    std::lock_guard<std::mutex> lk(upd_mtx_);
                    update_infos_.erase("maa");
                    update_infos_.erase("maaend");
                    update_info_ = UpdateInfo{};
                }
                startup_checked_ = false;
            }
            if (maa_changed) hub_->apply_inference_backend("maa");
            if (end_changed) hub_->apply_inference_backend("maaend");
            set_notice(maa_changed || end_changed ? "设置已保存，推理后端已应用"
                                                  : "设置已保存");
        } else {
            // 写盘失败通常因为 state 目录被占用/只读（杀软、同步盘）
            set_notice("设置保存失败：无法写入 " + util::data_sub("state") + "\\settings.json");
        }
    }, "保存设置");
}

std::string AutoHubWindow::browse_file_dialog(const wchar_t* title, const wchar_t* filter) {
    wchar_t buf[MAX_PATH * 2] = { 0 };
    OPENFILENAMEW ofn = { 0 };
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrTitle = title;
    ofn.lpstrFilter = filter ? filter : L"JSON\0*.json\0All Files\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = (DWORD)(sizeof(buf) / sizeof(buf[0]));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) return util::wide_to_utf8(buf);
    return "";
}

std::string AutoHubWindow::browse_folder_or_config_dialog() {
    std::string path;
    IFileDialog* dlg = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&dlg));
    if (SUCCEEDED(hr)) {
        DWORD opts = 0;
        dlg->GetOptions(&opts);
        dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_PATHMUSTEXIST);
        dlg->SetTitle(L"\u9009\u62e9 MAA / MaaEnd / StarRailCopilot \u5b89\u88c5\u76ee\u5f55");
        if (!import_path_.empty()) {
            std::wstring wpath = util::utf8_to_wide(import_path_);
            IShellItem* si = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(wpath.c_str(), nullptr,
                                                      IID_PPV_ARGS(&si)))) {
                dlg->SetDefaultFolder(si);
                si->Release();
            }
        }
        hr = dlg->Show(hwnd_);
        if (SUCCEEDED(hr)) {
            IShellItem* res = nullptr;
            if (SUCCEEDED(dlg->GetResult(&res))) {
                PWSTR wpath = nullptr;
                if (SUCCEEDED(res->GetDisplayName(SIGDN_FILESYSPATH, &wpath))) {
                    path = util::wide_to_utf8(wpath);
                    CoTaskMemFree(wpath);
                }
                res->Release();
            }
        }
        dlg->Release();
    }
    return path;
}

std::string AutoHubWindow::read_clipboard_utf8(HWND owner) {
    std::string out;
    if (!OpenClipboard(owner)) return out;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const wchar_t* p = (const wchar_t*)GlobalLock(h);
        if (p) {
            out = util::wide_to_utf8(p);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

void AutoHubWindow::action_import_config() {
    std::string path = browse_folder_or_config_dialog();
    if (path.empty()) return;
    import_path_ = path;        // 记住本次位置

    HWND hwnd = hwnd_;
    post_action([this, hwnd, path] {
        // 路径解析（安装目录 -> config\xxx.json）+ 解析/写库全在 backend 线程
        mj::Value rep = import_config::import_from_path(path, *hub_);
        hub_->flush_task_params();   // 批量写入绕过 800ms 节流，防退出丢尾

        // 任务队列由 UI 线程原子替换内存态后统一落盘。导入器会省略空队列，
        // 这里按本次实际创建/复用的执行器补上空数组，确保“全部取消”可恢复。
        {
            std::lock_guard<std::mutex> lk(import_mtx_);
            mj::Value lists = rep.find("task_lists") && rep.find("task_lists")->is_object()
                            ? *rep.find("task_lists") : mj::Value::object();
            std::string kind = rep.get_str("format", "");
            for (const char* report_key : { "executors_created", "executors_reused" }) {
                auto* labels = rep.find(report_key);
                if (!labels || !labels->is_array()) continue;
                for (auto& label : labels->items()) {
                    if (!label.is_string()) continue;
                    for (auto& executor : hub_->executors()) {
                        if (executor.kind != kind || executor.label != label.as_string()) continue;
                        if (!lists.has(executor.id)) lists.set(executor.id, mj::Value::array());
                        break;
                    }
                }
            }
            import_task_lists_ = std::move(lists);
        }
        // 定时计划合并进 Hub 调度器（按 exec_id+source 去重，保留 last_run_date）
        if (auto* sch = rep.find("schedules"); sch && sch->is_array()
            && !sch->items().empty()) {
            hub_->merge_schedules(*sch);
        }
        PostMessageW(hwnd, WM_APP_IMPORT, 0, 0);

        set_notice(import_config::report_message(rep));
    }, "\u5bfc\u5165\u914d\u7f6e");
}

} // namespace hub
