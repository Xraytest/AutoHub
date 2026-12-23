#define NOMINMAX
#include "mumu_display.hpp"
#include "mumu_manager.hpp"
#include "core_manager.hpp"
#include "../build/mumu_display.h"
#include <atomic>
#include <cstdlib>
#include <algorithm>
#include <charconv>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <vector>
#pragma comment(lib, "Rpcrt4.lib")

namespace {
std::string config;
std::atomic<bool> sent{false};
bool valid_instance(const std::string& s) {
    return s.size() > 9 && s.size() <= 32 && s.compare(0, 9, "ginstance") == 0 &&
           s.find_first_not_of("0123456789", 9) == std::string::npos;
}
std::wstring ready_name(DWORD pid) {
    return L"Local\\AutoHub.DisplayReady." + std::to_wstring(pid);
}
struct DisplaySize {
    int width = 1080;
    int height = 1920;
    int rotation = 90;
};
constexpr wchar_t size_env[] = L"AUTOHUB_BOOT_DISPLAY_SIZE";
constexpr wchar_t gpu_env[] = L"AUTOHUB_BOOT_FORCE_DEDICATED_GPU";
constexpr size_t max_size_text = 64;

bool parse_size(std::string_view text, DisplaySize& size) {
    constexpr std::string_view whitespace = " \t\r\n";
    auto number = [&](int& value) {
        const auto first = text.find_first_not_of(whitespace);
        if (first == text.npos) return false;
        text.remove_prefix(first);
        const auto end = text.find_first_of(whitespace);
        const auto token = text.substr(0, end);
        if (token.find_first_not_of("0123456789") != text.npos) return false;
        const auto result = std::from_chars(token.data(), token.data() + token.size(), value);
        if (result.ec != std::errc{} || value < 1 || value > 8192) return false;
        text.remove_prefix(token.size());
        return true;
    };
    // The sidecar dimensions are already in the requested orientation.
    DisplaySize parsed;
    if (!number(parsed.width) || !number(parsed.height) ||
        text.find_first_not_of(whitespace) != text.npos) return false;
    parsed.rotation = 0;
    size = parsed;
    return true;
}

bool read_size(const std::filesystem::path& path, std::wstring& value, std::string& error) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto entry = fs::symlink_status(path, ec);
    if (entry.type() == fs::file_type::not_found &&
        (!ec || ec == std::errc::no_such_file_or_directory)) {
        value = L"legacy";
        return true;
    }
    if (!ec && fs::is_regular_file(entry)) {
        std::ifstream in(path, std::ios::binary);
        char buffer[max_size_text + 1];
        if (in.is_open()) {
            in.read(buffer, sizeof(buffer));
            DisplaySize size;
            if (in.eof() && !in.bad() && in.gcount() <= max_size_text &&
                parse_size({buffer, static_cast<size_t>(in.gcount())}, size)) {
                value = std::to_wstring(size.width) + L" " + std::to_wstring(size.height);
                return true;
            }
        }
    }
    error = "Invalid or unreadable display-size.txt (expected width height, each 1..8192)";
    return false;
}

std::wstring display_environment(const std::wstring& value, bool force_dedicated) {
    LPWCH old = GetEnvironmentStringsW();
    if (!old) return {};
    const auto key = std::wstring(size_env) + L"=";
    const auto gpu_key = std::wstring(gpu_env) + L"=";
    std::vector<std::wstring> entries;
    for (const wchar_t* p = old; *p; p += wcslen(p) + 1) {
        if (_wcsnicmp(p, key.c_str(), key.size()) != 0 &&
            _wcsnicmp(p, gpu_key.c_str(), gpu_key.size()) != 0) entries.emplace_back(p);
    }
    FreeEnvironmentStringsW(old);
    entries.push_back(key + value);
    entries.push_back(gpu_key + (force_dedicated ? L"1" : L"0"));
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
        return _wcsicmp(a.c_str(), b.c_str()) < 0;
    });
    std::wstring env;
    for (const auto& entry : entries) { env += entry; env += L'\0'; }
    env += L'\0';
    return env;
}

std::string make_config(const std::string& instance, int index, const std::string& uuid,
                        const DisplaySize& size, bool force_dedicated) {
    // Each Android property consists of two hex-length-prefixed ASCII strings.
    std::string props;
    auto field = [&](const std::string& s) {
        char len[3]; sprintf_s(len, "%02x", static_cast<unsigned>(s.size()));
        props += len; props += s;
    };
    // Android Wi-Fi needs a stable player ID. Use this import's own new VM UUID.
    field("nemud.player_uuid"); field(uuid);
    field("nemud.player_architecture"); field("x86_64");
    field("nemu.ro.sf.lcd_density"); field("280");
    field("nemud.player_engine"); field("NEMUX");
    field("nemud.player_index"); field(std::to_string(index));
    const auto width = std::to_string(size.width), height = std::to_string(size.height);
    field("nemud.resolution_x"); field(width);
    field("nemud.resolution_y"); field(height);
    field("nemud.system_writable"); field("0");
    // 0x3450 = Vulkan. HWND_MESSAGE (-3) is a Win32 sentinel, not an application window.
    return R"({"instance":")" + instance + R"(","platform":13392,)"
           R"("resolution_width":)" + width + R"(,"resolution_height":)" + height +
           R"(,"rotation":)" + std::to_string(size.rotation) + R"(,"screen_scale":1.0,)"
           R"("top_bar":0,"dpi":280,"fps_limit":30,"fps_limit_low":15,"main_canvas_parent":-3,)"
           R"("ip_config":"<string name=\"IpAssignment\">DHCP</string>",)"
           R"("force_dedicated_gpu":)" + std::string(force_dedicated ? "1" : "0") +
           R"(,"vulkan_enabled":1,"audio_out_hardware_off":1,)"
           R"("system_init_properties":")" + props + R"("})";
}
}
extern "C" void* __RPC_USER midl_user_allocate(size_t n) { return calloc(1, n); }
extern "C" void __RPC_USER midl_user_free(void* p) { free(p); }
void MaaDisplayReserved(handle_t) { RpcRaiseException(RPC_S_PROCNUM_OUT_OF_RANGE); }
void MaaQueryDisplay(handle_t, long capacity, long* bytes, byte* payload) {
    *bytes = static_cast<long>(config.size() + 1);
    if (!capacity) return;
    if (capacity != *bytes || !payload) RpcRaiseException(RPC_S_INVALID_ARG);
    memcpy(payload, config.c_str(), *bytes);
    sent.store(true);
}
namespace hub {
int serve_mumu_display(const std::string& instance, int index, DWORD parent_pid, const std::string& uuid) {
    if (!valid_instance(instance) || !valid_mumu_vm_id(uuid) || index < 0 || index > 255 || !parent_pid) return 2;
    DisplaySize size;
    wchar_t value[max_size_text + 1];
    const DWORD capacity = static_cast<DWORD>(sizeof(value) / sizeof(value[0]));
    const DWORD length = GetEnvironmentVariableW(size_env, value, capacity);
    if (length >= capacity) return 2;
    if (length && std::wstring_view(value, length) != L"legacy" &&
        !parse_size(util::wide_to_utf8(std::wstring(value, length)), size)) return 2;
    HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, parent_pid);
    HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, ready_name(parent_pid).c_str());
    if (!ready || !parent) return 3;
    bool force_dedicated = true;
    wchar_t gpu_value[8];
    const DWORD gpu_length = GetEnvironmentVariableW(gpu_env, gpu_value, 8);
    if (gpu_length == 1 && gpu_value[0] == L'0') force_dedicated = false;
    config = make_config(instance, index, uuid, size, force_dedicated);
    const std::string endpoint = instance + "!!client";
    RPC_STATUS rc = RpcServerUseProtseqEpA((RPC_CSTR)"ncalrpc", 4, (RPC_CSTR)endpoint.c_str(), nullptr);
    if (!rc) rc = RpcServerRegisterIfEx(MaaDisplayConfig_v1_0_s_ifspec, nullptr, nullptr,
                                         RPC_IF_ALLOW_LOCAL_ONLY, 4, nullptr);
    if (!rc) rc = RpcServerListen(1, 4, TRUE);
    if (rc) return 4;
    SetEvent(ready);
    CloseHandle(ready);
    const auto end = GetTickCount64() + 45000;
    while (!sent.load() && GetTickCount64() < end && WaitForSingleObject(parent, 100) == WAIT_TIMEOUT) {}
    RpcMgmtStopServerListening(nullptr);
    RpcServerUnregisterIf(nullptr, nullptr, TRUE);
    CloseHandle(parent);
    return sent.load() ? 0 : 5;
}
bool BootDisplay::begin(const std::string& root, const std::string& instance, int index, const std::string& uuid,
                        bool force_dedicated, std::string& error) {
    if (!valid_instance(instance) || !valid_mumu_vm_id(uuid) || CoreManager::sha256_file(root + "\\device\\libRenderer.dll") !=
        "d472cd6b4315a5d744676dff2b45f8448775ecc3841953c1d12b843fc8744946") {
        error = "Unsupported MuMu renderer (expected NEMUX 12, renderer 0.0.318) or missing instance ID";
        return false;
    }
    if (index < 0 || index > 255) { error = "Invalid MuMu instance index"; return false; }
    const auto path = std::filesystem::path(util::utf8_to_wide(root)) / L"vms" /
                      util::utf8_to_wide(hub::MumuCore::vm_name(index)) / L"display-size.txt";
    std::wstring size;
    if (!read_size(path, size, error)) return false;
    auto env = display_environment(size, force_dedicated);
    if (env.empty()) { error = "Cannot prepare local display configuration environment"; return false; }
    DWORD pid = GetCurrentProcessId();
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, ready_name(pid).c_str());
    if (!ready || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (ready) CloseHandle(ready);
        error = "Display initialization busy"; return false;
    }
    wchar_t exe[32768];
    DWORD len = GetModuleFileNameW(nullptr, exe, 32768);
    if (!len || len >= 32768) { CloseHandle(ready); error = "Missing executable path"; return false; }
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --mumu-display " + util::utf8_to_wide(instance) +
                       L" " + std::to_wstring(index) + L" " + std::to_wstring(pid) + L" " + util::utf8_to_wide(uuid);
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    bool ok = false;
    if (CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                       env.data(), nullptr, &si, &pi)) {
        CloseHandle(pi.hThread); process_ = pi.hProcess;
        HANDLE events[] = {ready, process_};
        ok = WaitForMultipleObjects(2, events, FALSE, 5000) == WAIT_OBJECT_0;
    }
    CloseHandle(ready);
    if (!ok) error = "Cannot start local display configuration service";
    return ok;
}
bool BootDisplay::delivered() const {
    DWORD rc = 1;
    return process_ && GetExitCodeProcess(process_, &rc) && rc == 0;
}
BootDisplay::~BootDisplay() {
    if (!process_) return;
    if (WaitForSingleObject(process_, 250) == WAIT_TIMEOUT) {
        TerminateProcess(process_, 6); WaitForSingleObject(process_, 2000);
    }
    CloseHandle(process_);
}
} // namespace hub
