#define NOMINMAX
#include "mumu_display.hpp"
#include "core_manager.hpp"
#include "../build/mumu_display.h"
#include <atomic>
#include <cstdlib>
#include <cctype>
#pragma comment(lib, "Rpcrt4.lib")

namespace {
std::string config;
std::atomic<bool> sent{false};
bool valid_instance(const std::string& s) {
    return s.size() > 9 && s.size() <= 32 && s.compare(0, 9, "ginstance") == 0 &&
           s.find_first_not_of("0123456789", 9) == std::string::npos;
}
std::wstring ready_name(DWORD pid) {
    return L"Local\\MaaHub.DisplayReady." + std::to_wstring(pid);
}
std::string make_config(const std::string& instance, int index, const std::string& uuid) {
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
    field("nemud.resolution_x"); field("1080");
    field("nemud.resolution_y"); field("1920");
    field("nemud.system_writable"); field("0");
    // 0x3450 = Vulkan. HWND_MESSAGE (-3) is a Win32 sentinel, not an application window.
    return R"({"instance":")" + instance + R"(","platform":13392,)"
           R"("resolution_width":1080,"resolution_height":1920,"rotation":90,"screen_scale":1.0,)"
           R"("top_bar":0,"dpi":280,"fps_limit":30,"fps_limit_low":15,"main_canvas_parent":-3,)"
           R"("ip_config":"<string name=\"IpAssignment\">DHCP</string>",)"
           R"("force_dedicated_gpu":1,"vulkan_enabled":1,"audio_out_hardware_off":1,)"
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
    HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, parent_pid);
    HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, ready_name(parent_pid).c_str());
    if (!ready || !parent) return 3;
    config = make_config(instance, index, uuid);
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
bool BootDisplay::begin(const std::string& root, const std::string& instance, int index, const std::string& uuid, std::string& error) {
    if (!valid_instance(instance) || !valid_mumu_vm_id(uuid) || CoreManager::sha256_file(root + "\\device\\libRenderer.dll") !=
        "d472cd6b4315a5d744676dff2b45f8448775ecc3841953c1d12b843fc8744946") {
        error = "Unsupported MuMu renderer (expected NEMUX 12, renderer 0.0.318) or missing instance ID";
        return false;
    }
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
    if (CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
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
