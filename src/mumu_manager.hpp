// Local Core only. Never discover a desktop installation or run a vendor installer.
#pragma once
#include <windows.h>
#include <string>
#include <ws2ipdef.h> // IN6_ADDR enables the IPv6 TCP table declarations below.
#include <iphlpapi.h>
#pragma comment(lib, "iphlpapi.lib")
#include <vector>
#include <filesystem>
#include <algorithm>
#include <cctype>
#include <sstream>
#include "json.hpp"
#include "util.hpp"
#include "mumu_display.hpp"
#include "gpu_info.hpp"
#include "startup_retry.hpp"
#include <atomic>
#include <optional>
#include <functional>

namespace hub {
namespace mumu_detail {
struct ProcResult {
    bool launched = false;
    DWORD exit_code = (DWORD)-1;
    bool timed_out = false;
    std::string out;
};

inline ProcResult run_ex(const std::wstring& cmdline, DWORD timeout_ms,
                         size_t output_limit = 1024 * 1024, const std::atomic<bool>* cancel = nullptr) {
    ProcResult r;
    SECURITY_ATTRIBUTES sa{ sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };
    HANDLE out_r = nullptr, out_w = nullptr;
    if (!CreatePipe(&out_r, &out_w, &sa, 1 << 16)) return r;
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.StartupInfo.wShowWindow = SW_HIDE;
    si.StartupInfo.hStdOutput = out_w;
    si.StartupInfo.hStdError = out_w;
    si.StartupInfo.hStdInput = nullptr;
    HANDLE inherit[1] = { out_w };
    bool used_list = false;
    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<unsigned char> attr_buf(attr_size);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
    if (InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size)) {
        if (UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                      inherit, sizeof(inherit), nullptr, nullptr)) {
            si.lpAttributeList = attrs;
            used_list = true;
        }
    }
    PROCESS_INFORMATION pi{};
    std::wstring cmd = cmdline;   // CreateProcessW 可能改写缓冲区
    const BOOL ok = CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW | (used_list ? EXTENDED_STARTUPINFO_PRESENT : 0),
                                   nullptr, nullptr, &si.StartupInfo, &pi);
    if (used_list) DeleteProcThreadAttributeList(attrs);
    CloseHandle(out_w);
    if (!ok) {
        CloseHandle(out_r);
        return r;
    }
    r.launched = true;
    CloseHandle(pi.hThread);
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    char buf[4096];
    // Bound both the streaming and final drain paths, even if a child inherits the writer.
    bool exited = false;
    for (;;) {
        if ((cancel && cancel->load()) || GetTickCount64() >= deadline || r.out.size() >= output_limit) {
            r.timed_out = true;
            if (!exited) {
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 3000);
            }
            r.exit_code = (DWORD)-2;
            break;
        }
        DWORD avail = 0;
        if (PeekNamedPipe(out_r, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            DWORD chunk = avail < sizeof(buf) ? avail : (DWORD)sizeof(buf);
            DWORD n = 0;
            if (ReadFile(out_r, buf, chunk, &n, nullptr) && n > 0) {
                r.out.append(buf, n);
                continue;
            }
        }
        if (exited) {
            GetExitCodeProcess(pi.hProcess, &r.exit_code);
            break;
        }
        exited = WaitForSingleObject(pi.hProcess, 30) == WAIT_OBJECT_0;
    }
    CloseHandle(pi.hProcess);
    CloseHandle(out_r);
    return r;
}
} // namespace mumu_detail

class MumuCore {
public:
    static std::string core_root() {
        const auto local = util::data_sub("emulators") + "\\mumu-core";
        std::error_code ec;
        auto real = std::filesystem::canonical(std::filesystem::u8path(local), ec);
        return ec ? local : real.u8string();
    }
    const std::string root = core_root();
    const std::string adb = util::data_sub("emulators") + "\\sdk\\platform-tools\\adb.exe";
    const std::string vmm = R"(C:\Program Files\MuMuVMMVbox\Hypervisor\)";
    const std::string manage = vmm + "MuMuVMMManage.exe";
    std::string config, name, addr, instance;
    std::string gpu_preference;       // 来自 emulator 登记：空=自动，或设备名/别名
    std::string preferred_gpu_name;   // 解析后的 Vulkan deviceName（ANGLE_PREFERRED_DEVICE）
    bool force_dedicated_gpu = true;
    bool gpu_ready = false;
    int vm_index = -1;

    bool prepare_gpu(std::string& err) {
        if (gpu_ready) return true;
        if (!gpu_info::resolve(gpu_preference, preferred_gpu_name, force_dedicated_gpu, err)) return false;
        gpu_ready = true;
        return true;
    }

    static bool run(const std::string& exe, const std::string& args, std::string& out, DWORD ms = 15000) {
        auto r = mumu_detail::run_ex(util::utf8_to_wide("\"" + exe + "\" " + args), ms);
        out = util::trim_ascii(r.out);
        if (r.timed_out) out = "timeout: " + exe;
        if (!r.launched) out = "cannot launch: " + exe;
        return r.launched && !r.timed_out && r.exit_code == 0;
    }
    static int number(const std::string& s, int maximum) {
        if (s.empty() || s.size() > 5 || s.find_first_not_of("0123456789") != std::string::npos) return -1;
        const int n = atoi(s.c_str());
        return n <= maximum ? n : -1;
    }
    bool installed() const {
        for (const auto& p : {manage, vmm + "MuMuVMMHeadless.exe", vmm + "MuMuVMMSVC.exe", adb,
                              root + "\\device\\VaddressDevice.dll", root + "\\device\\libRenderer.dll",
                              root + "\\system.vdi"})
            if (!util::file_exists(p)) return false;
        for (auto dir : {"nx_main", "shell", "qml", "CefView", "rcc", "device\\shell"})
            if (util::dir_exists(root + "\\" + dir)) return false;
        return util::dir_exists(root + "\\vms");
    }
    std::string uuid;
    static std::string vm_name(int index) {
        const auto vms = core_root() + "\\vms\\";
        const auto current = "AutoHub-MuMu-" + std::to_string(index);
        const auto old = "MaaHub-MuMu-" + std::to_string(index);
        return !util::dir_exists(vms + current) && util::dir_exists(vms + old) ? old : current;
    }
    bool select(int index, bool stopping = false) {
        uuid.clear(); addr.clear(); instance.clear(); vm_index = -1;
        if (index < 0 || index > 255) return false;
        name = vm_name(index);
        const auto dir = root + "\\vms\\" + name + "\\";
        config = dir + name + ".nemu";
        std::string xml;
        if (!util::read_file(config, xml)) return false;
        const auto machine = xml.find("<Machine ");
        if (machine == std::string::npos) return false;
        const auto end_tag = xml.find('>', machine);
        const auto u = xml.find(" uuid=\"{", machine);
        if (u == std::string::npos || end_tag == std::string::npos || u + 46 > end_tag ||
            xml.compare(u + 44, 2, "}\"") != 0) return false;
        const auto machine_name = xml.find(" name=\"" + name + "\"", machine);
        if (machine_name == std::string::npos || machine_name >= end_tag) return false;
        uuid = xml.substr(u + 8, 36);
        if (!valid_mumu_vm_id(uuid)) return false;
        for (auto& ch : uuid) if (ch >= 'A' && ch <= 'F') ch += 'a' - 'A';
        vm_index = index;
        if (stopping) return true;
        const std::string key = "/Config/instance_name\" value=\"";
        const auto pos = xml.find(key);
        if (pos == std::string::npos) return false;
        const auto value = pos + key.size();
        const auto value_end = xml.find('"', value);
        if (value_end == std::string::npos || value_end == value) return false;
        instance = xml.substr(value, value_end - value);
        if (!util::file_exists(dir + "data.vdi") || !util::file_exists(dir + "ota.vdi")) return false;
        auto a = xml.find("<Forwarding ");
        if (a == std::string::npos) return false;
        const auto rule_end = xml.find('>', a);
        if (rule_end == std::string::npos) return false;
        const auto rule = xml.substr(a, rule_end - a);
        auto b = rule.find("hostport=\"");
        if (b == std::string::npos || rule.find("hostip=\"127.0.0.1\"") == std::string::npos ||
            rule.find("proto=\"1\"") == std::string::npos ||
            rule.find("name=\"ADB_PORT\"") == std::string::npos || rule.find("guestport=\"5555\"") == std::string::npos ||
            xml.find("<Forwarding ", a + 1) != std::string::npos) return false;
        b += 10;
        int port = number(rule.substr(b, rule.find('"', b) - b), 65535);
        if (port < 1024) return false;
        addr = "127.0.0.1:" + std::to_string(port);
        return true;
    }
    struct Registration { std::string name, uuid; };
    bool registrations(std::vector<Registration>& entries, std::string& err) const {
        entries.clear();
        std::string out;
        if (!run(manage, "list vms", out)) { err = out; return false; }
        std::istringstream lines(out);
        for (std::string line; std::getline(lines, line);) {
            line = util::trim_ascii(line);
            if (line.empty()) continue;
            const auto delim = line.rfind("\" {");
            if (line.front() != '"' || line.back() != '}' || delim == std::string::npos ||
                delim == 0 || line.size() != delim + 40) {
                err = "无法确认 MuMu 注册列表: " + line;
                return false;
            }
            Registration item{line.substr(1, delim - 1), line.substr(delim + 3, 36)};
            if (!valid_mumu_vm_id(item.uuid)) { err = "MuMu 注册列表包含无效 UUID"; return false; }
            for (auto& ch : item.uuid) if (ch >= 'A' && ch <= 'F') ch += 'a' - 'A';
            entries.push_back(std::move(item));
        }
        return true;
    }
    static bool same_name(const std::string& lhs, const std::string& rhs) {
        const auto a = util::utf8_to_wide(lhs), b = util::utf8_to_wide(rhs);
        return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()),
                                    b.c_str(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
    }
    // Reject aliases and foreign same-name VMs before taking any action.
    bool state(std::string& status, std::string& err) const {
        status.clear();
        if (!valid_mumu_vm_id(uuid)) { err = "Invalid VM UUID"; return false; }
        std::vector<Registration> entries;
        if (!registrations(entries, err)) return false;
        bool found = false;
        for (const auto& vm : entries) {
            const bool name_matches = same_name(vm.name, name), uuid_matches = vm.uuid == uuid;
            if (!name_matches && !uuid_matches) continue;
            if (!name_matches || !uuid_matches || found) { err = "VM name or UUID mismatch"; return false; }
            found = true;
        }
        if (!found) { status = "unregistered"; return true; }
        std::string out;
        if (!run(manage, "showvminfo " + uuid + " --machinereadable", out)) { err = out; return false; }
        std::string path;
        for (char ch : config) { if (ch == '\\') path += ch; path += ch; }
        bool path_matches = false;
        std::istringstream lines(out);
        for (std::string line; std::getline(lines, line);) {
            line = util::trim_ascii(line);
            if (line.rfind("CfgFile=", 0) == 0) {
                if (path_matches || (line != "CfgFile=\"" + path + "\"" &&
                                     line != "CfgFile=\"" + config + "\"")) {
                    err = "VM belongs to another directory"; return false;
                }
                path_matches = true;
            } else if (line.rfind("VMState=", 0) == 0) {
                if (!status.empty() || line.size() <= 10 || line[8] != '"' || line.back() != '"') {
                    err = "Unknown VM state"; return false;
                }
                status = line.substr(9, line.size() - 10);
            }
        }
        if (!path_matches || status.empty()) { err = "Unknown VM path or state"; return false; }
        return true;
    }
    // Caller holds the UUID lock for the entire removal transaction.
    bool unregister_stopped(std::string& err) const {
        std::string s;
        if (!state(s, err)) return false;
        if (s != "poweroff" && s != "unregistered") { err = "VM not powered off: " + s; return false; }
        const auto port = number(addr.size() > 10 ? addr.substr(10) : "", 65535);
        const DWORD holder = listener_on(port, true);
        if (holder == MAXDWORD) { err = "Cannot query ADB port ownership: " + addr; return false; }
        if (holder != 0) { err = "ADB port occupied or unavailable: " + addr; return false; }
        if (s == "poweroff" && !run(manage, "unregistervm " + uuid, err)) return false;
        if (!state(s, err)) return false;
        const DWORD after = listener_on(port, true);
        if (s != "unregistered" || after == MAXDWORD || after != 0) {
            err = "Could not verify unregistered VM and free ADB port"; return false;
        }
        return true;
    }
    static DWORD listener_on(int port, bool all_addresses = false) {
        if (port < 1024 || port > 65535) return MAXDWORD;
        auto get = [](ULONG family, std::vector<unsigned char>& buf) {
            DWORD size = 0;
            if (GetExtendedTcpTable(nullptr, &size, FALSE, family, TCP_TABLE_OWNER_PID_LISTENER, 0)
                    != ERROR_INSUFFICIENT_BUFFER) return false;
            buf.resize(size);
            return GetExtendedTcpTable(buf.data(), &size, FALSE, family, TCP_TABLE_OWNER_PID_LISTENER, 0) == NO_ERROR;
        };
        std::vector<unsigned char> buf;
        if (!get(AF_INET, buf)) return MAXDWORD;
        const auto* t = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buf.data());
        for (DWORD i = 0; i < t->dwNumEntries; ++i) {
            const auto& row = t->table[i];
            if ((all_addresses || row.dwLocalAddr == 0 || row.dwLocalAddr == 0x0100007f) &&
                (int)_byteswap_ushort((USHORT)row.dwLocalPort) == port) return row.dwOwningPid ? row.dwOwningPid : MAXDWORD;
        }
        if (!all_addresses) return 0;
        if (!get(AF_INET6, buf)) return MAXDWORD;
        const auto* t6 = reinterpret_cast<const MIB_TCP6TABLE_OWNER_PID*>(buf.data());
        for (DWORD i = 0; i < t6->dwNumEntries; ++i) {
            const auto& row = t6->table[i];
            if ((int)_byteswap_ushort((USHORT)row.dwLocalPort) == port) return row.dwOwningPid ? row.dwOwningPid : MAXDWORD;
        }
        return 0;
    }
    DWORD listener() const {
        return listener_on(addr.rfind("127.0.0.1:", 0) == 0 ? number(addr.substr(10), 65535) : -1);
    }
    bool owns(DWORD pid) const {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!h) return false;
        wchar_t path[32768];
        DWORD n = _countof(path);
        bool ok = QueryFullProcessImageNameW(h, 0, path, &n) &&
            _wcsicmp(path, util::utf8_to_wide(vmm + "MuMuVMMHeadless.exe").c_str()) == 0;
        CloseHandle(h);
        if (!ok) return false;
        // The current VMM log belongs to this instance; never infer identity from an ADB port alone.
        std::string log;
        if (!util::read_file(util::parent_dir(config) + "\\Logs\\VBox.log", log)) return false;
        const auto a = log.find("Process ID: ");
        return a != std::string::npos && strtoul(log.c_str() + a + 12, nullptr, 10) == pid;
    }
    // A boot record is valid only while the same VMM process owns this VM's ADB port.
    // PID plus creation time prevents an old record matching a reused PID.
    static std::string gpu_boot_identity(DWORD pid) {
        if (!pid || pid == MAXDWORD) return {};
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!process) return {};
        FILETIME birth{}, exit{}, kernel{}, user{};
        const bool ok = GetProcessTimes(process, &birth, &exit, &kernel, &user) != FALSE;
        CloseHandle(process);
        if (!ok) return {};
        return std::to_string(pid) + ":" + std::to_string((uint64_t(birth.dwHighDateTime) << 32) | birth.dwLowDateTime);
    }
    static std::optional<std::string> parse_gpu_boot(const std::string& bytes, const std::string& uuid,
                                                     const std::string& boot, bool* estimated = nullptr) {
        if (estimated) *estimated = false;
        mj::Value doc;
        if (boot.empty() || !mj::try_parse(bytes, doc) || doc.get_str("vm", "") != uuid ||
            doc.get_str("boot", "") != boot) return std::nullopt;
        const auto* gpu = doc.find("gpu");
        if (!gpu || !gpu->is_string()) return std::nullopt;
        auto preference = gpu->as_string();
        if (!preference.empty() && !gpu_info::safe_device_name(preference)) return std::nullopt;
        if (estimated) *estimated = doc.get_bool("estimated", false);
        return preference;
    }
    std::string gpu_boot_path() const {
        const auto dir = util::runtime_dir();
        if (dir.empty() || vm_index < 0 || !valid_mumu_vm_id(uuid)) return {};
        return dir + "\\mumu-gpu-" + std::to_string(vm_index) + ".json";
    }
    std::optional<std::string> gpu_for_boot(const std::string& boot, bool* estimated) const {
        if (estimated) *estimated = false;
        if (boot.empty()) return std::nullopt;
        const auto path = gpu_boot_path();
        if (path.empty()) return std::nullopt;
        HANDLE file = CreateFileW(util::utf8_to_wide(path).c_str(), GENERIC_READ,
                                  FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file == INVALID_HANDLE_VALUE) return std::nullopt;
        char bytes[1025];
        DWORD n = 0;
        const bool ok = util::ordinary_file_handle(file) && ReadFile(file, bytes, sizeof(bytes), &n, nullptr);
        CloseHandle(file);
        if (!ok || !n || n == sizeof(bytes)) return std::nullopt;
        return parse_gpu_boot(std::string(bytes, n), uuid, boot, estimated);
    }
    // Call only under VmLock. This is advisory runtime data, not VM configuration.
    bool remember_gpu_for_boot(const std::string& boot, const std::string& gpu, bool estimated = false) const {
        if (boot.empty()) return false;
        const auto path = gpu_boot_path();
        if (path.empty()) return false;
        auto doc = mj::Value::object();
        doc.set("vm", uuid); doc.set("boot", boot); doc.set("gpu", gpu);
        if (estimated) doc.set("estimated", true);
        return util::write_file(path, mj::Value::dump(doc));
    }

    // Cross-process guard: a CLI and a scheduled connection must not start/rollback the same VM concurrently.
    // wait_ms == 0 keeps the non-blocking try-lock used by best-effort refresh paths.
    struct VmLock {
        HANDLE handle;
        bool acquired;
        explicit VmLock(const std::string& id, DWORD wait_ms = 0) : handle(CreateMutexW(nullptr, FALSE,
            util::utf8_to_wide("Global\\AutoHub.Core." + id).c_str())), acquired(false) {
            DWORD wait = handle ? WaitForSingleObject(handle, wait_ms) : WAIT_FAILED;
            acquired = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
        }
        VmLock(const VmLock&) = delete;
        VmLock& operator=(const VmLock&) = delete;
        ~VmLock() { if (acquired) ReleaseMutex(handle); if (handle) CloseHandle(handle); }
    };
    static bool transitional_state(const std::string& s) {
        return s == "starting" || s == "stopping" || s == "saving" || s == "restoring";
    }
    bool stop(std::string& err, bool remove_registration = true) const {
        VmLock lock(uuid, 15000);
        if (!lock.acquired) { err = "VM operation in progress"; return false; }
        MumuCore current;
        if (!current.select(vm_index, true) || current.uuid != uuid || current.config != config) {
            err = "VM identity changed before stop"; return false;
        }
        std::string s;
        if (!state(s, err)) return false;
        if (s == "unregistered") return true;
        if (s != "poweroff" && s != "aborted") {
            // poweroff covers running, paused, saved and transitional VMs alike.
            std::string out;
            if (!run(manage, "controlvm " + uuid + " poweroff", out)) {
                std::string now;
                if (state(now, err) && now != "poweroff" && now != "aborted") { err = out; return false; }
            }
            // controlvm returns before the VM settles; unregistervm needs a powered-off VM.
            const ULONGLONG until = GetTickCount64() + 15000;
            for (;;) {
                if (!state(s, err)) return false;
                if (s == "poweroff" || s == "aborted") break;
                if (GetTickCount64() >= until) { err = "VM did not stop: " + s; return false; }
                Sleep(250);
            }
        }
        return !remove_registration || run(manage, "unregistervm " + uuid, err);
    }
    // 启动失败自动重试：对瞬态失败（VM 启动中断/ADB 未就绪等）在有界时间预算内
    // 最多尝试 3 次，不等待不退避（失败后立即重试）；配置/身份/GPU 不存在等永久错误立即返回。
    using BeforeRegister = std::function<bool(std::string&)>;
    bool start(int seconds, std::string& err, bool allow_start = true, const BeforeRegister& check = {}) {
        const StartupRetryPolicy policy;
        const ULONGLONG total_ms = (ULONGLONG)(std::max)(seconds, 1) * 1000ULL;
        const ULONGLONG deadline = GetTickCount64() + total_ms;
        std::string last;
        for (int attempt = 1; attempt <= policy.max_attempts; ++attempt) {
            const int64_t left_ms = (int64_t)deadline - (int64_t)GetTickCount64();
            if (attempt > 1 && left_ms < 800) break;
            const int attempt_seconds = attempt == 1 ? (std::max)(seconds, 1)
                : (int)(std::max<int64_t>)(1, left_ms / 1000);
            std::string e;
            const ULONGLONG t0 = GetTickCount64();
            if (start_once(attempt_seconds, e, allow_start, check)) {
                if (attempt > 1)
                    util::trace("[emu] start retry succeeded attempt=" + std::to_string(attempt)
                                + "/" + std::to_string(policy.max_attempts)
                                + " elapsed=" + std::to_string(GetTickCount64() - t0) + "ms");
                err.clear();
                return true;
            }
            last = e;
            util::trace("[emu] start attempt " + std::to_string(attempt) + "/"
                        + std::to_string(policy.max_attempts) + " failed ("
                        + std::to_string(GetTickCount64() - t0) + "ms): " + e);
            if (startup_error_permanent(e) || !allow_start || attempt >= policy.max_attempts) break;
            if ((int64_t)deadline - (int64_t)GetTickCount64() <= 500) break;
            // 启动失败不退避：立即进行下一次尝试。
        }
        err = last;
        return false;
    }

    bool start_once(int seconds, std::string& err, bool allow_start = true, const BeforeRegister& check = {}) {
        VmLock lock(uuid, 15000);
        if (!lock.acquired) { err = "VM operation in progress"; return false; }
        MumuCore current;
        if (!current.select(vm_index) || current.uuid != uuid || current.config != config || current.addr != addr ||
            current.instance != instance) { err = "VM identity changed before start"; return false; }
        std::string s, out;
        if (!state(s, err)) return false;
        // A VM still finishing a previous transition is not a launch error: let it settle briefly.
        if (transitional_state(s)) {
            const ULONGLONG until = GetTickCount64() + 20000;
            while (transitional_state(s) && GetTickCount64() < until) {
                Sleep(250);
                if (!state(s, err)) return false;
            }
        }
        if (s != "running" && !allow_start) { err = "Core restart cooldown"; return false; }
        if (s != "running") {
            const DWORD holder = listener();
            if (holder == MAXDWORD) { err = "Cannot query ADB port ownership: " + addr; return false; }
            if (holder != 0) { err = "ADB port occupied or unavailable: " + addr; return false; }
        }
        if (s == "unregistered" || s == "poweroff" || s == "aborted") {
            if (!prepare_gpu(err)) return false;
        }
        const bool added = s == "unregistered";
        bool started = false;
        BootDisplay display;
        auto rollback = [&]() {
            if (!added && !started) return false;
            std::string current;
            const auto until = GetTickCount64() + 8000;
            for (;;) {
                if (!state(current, out)) { err += "; cannot verify cleanup target: " + out; return false; }
                if (current == "unregistered") return false;
                if (!transitional_state(current)) break;
                if (GetTickCount64() >= until) break;
                Sleep(250);
            }
            if (!started && current != "poweroff" && current != "aborted") {
                err += "; refusing to stop externally started VM";
                return false;
            }
            if (!stop(out, added)) err += "; cleanup failed: " + out;
            else if (!state(current, out) || (added ? current != "unregistered" :
                    (current != "poweroff" && current != "aborted"))) err += "; cleanup not verified";
            return false;
        };
        if (added) {
            if (check && !check(err)) return false;
            if (!run(manage, "registervm \"" + config + "\"", err))
                return err.rfind("timeout: ", 0) == 0 ? rollback() : false;
            if (!state(s, err)) return rollback();
        }
        if (s == "poweroff" || s == "aborted") {
            if (!display.begin(root, instance, vm_index, uuid, force_dedicated_gpu, err)) return rollback();
            started = true;
            std::string start_args = "startvm " + uuid + " --type headless";
            if (!preferred_gpu_name.empty())
                start_args += " --putenv \"ANGLE_PREFERRED_DEVICE=" + preferred_gpu_name + "\"";
            if (!run(manage, start_args, err, 45000)) return rollback();
        } else if (s != "running") { err = "cannot start VM: " + s; return rollback(); }
        const auto end = GetTickCount64() + seconds * 1000ULL;
        const std::string device = "-s " + addr + " shell ";
        ULONGLONG last_reset = 0;
        ULONGLONG last_state_check = 0;
        bool seen_running = (s == "running");
        while (GetTickCount64() < end) {
            const DWORD pid = listener();
            if (!pid || pid == MAXDWORD) { Sleep(500); continue; }   // query failure is retryable, not a foreign owner
            if (!owns(pid)) { err = "ADB listener belongs to a different process"; return rollback(); }
            // 启动期 VM 崩溃（aborted/异常 poweroff）快速失败，避免白等完整超时并交给外层重试。
            if (GetTickCount64() - last_state_check >= 1200) {
                last_state_check = GetTickCount64();
                std::string cur_state, state_err;
                if (state(cur_state, state_err)) {
                    if (cur_state == "running") seen_running = true;
                    else if (cur_state == "aborted" || (seen_running && cur_state == "poweroff")) {
                        err = "VM aborted during startup (" + cur_state + ")";
                        util::trace("[emu] " + err);
                        return rollback();
                    }
                }
            }
            // An existing transport stuck in 'offline' ignores `adb connect`; drop it and reconnect (rate-limited).
            std::string st;
            if (!(run(adb, "-s " + addr + " get-state", st, 1500) && st == "device")) {
                if (GetTickCount64() - last_reset >= 3000) {
                    last_reset = GetTickCount64();
                    run(adb, "disconnect " + addr, st, 1500);
                    run(adb, "connect " + addr, out, 2500);
                }
                Sleep(800);
                continue;
            }
            if (run(adb, device + "getprop sys.boot_completed", out, 2500) && out == "1" &&
                run(adb, device + "service check SurfaceFlinger", out, 2500) && out == "Service SurfaceFlinger: found" &&
                run(adb, device + "service check activity", out, 2500) && out == "Service activity: found" &&
                (!started || display.delivered()) && listener() == pid && state(s, err) && s == "running") {
                if (started && !remember_gpu_for_boot(gpu_boot_identity(pid), gpu_preference))
                    util::trace("[emu] GPU boot record unavailable for " + name);
                return true;
            }
            Sleep(800);
        }
        err = started && !display.delivered() ? "Renderer did not obtain local display configuration" :
              "Android not ready (ADB/boot_completed/SurfaceFlinger/activity); check network and graphics_log";
        return rollback();
    }
public:
    static bool start_address(const std::string& address, std::string& err, bool allow_start, int wait) {
        MumuCore c;
        if (c.installed()) for (int i = 0; i < 256; ++i)
            if (c.select(i) && c.addr == address) return c.start(wait, err, allow_start);
        err = "no local Core VM for " + address;
        return false;
    }
    static bool managed(const std::string& address, bool stop_vm, std::string& err) {
        MumuCore c;
        if (c.installed()) for (int i=0; i<256; ++i) {
            if (!c.select(i) || c.addr != address) continue;
            if (stop_vm) return c.stop(err);
            DWORD pid = c.listener();
            std::string s;
            return pid && pid != MAXDWORD && c.owns(pid) && c.state(s,err) && s == "running";
        }
        err = "No configured MuMu Core for " + address;
        return false;
    }
    static int cli(const std::vector<std::string>& args) {
        MumuCore c;
        const auto sub = args.size() > 1 ? args[1] : "status";
        const bool ready = c.installed();
        mj::Value result = mj::Value::object();
        result.set("installed", ready);
        result.set("root", c.root);
        result.set("mode", "core-only");
        std::string err, state;
        if (sub == "status" || sub == "detect") {
            result.set("adb", c.adb);
            result.set("vmm", c.manage);
        } else if (sub == "list") {
            auto items = mj::Value::array();
            for (int i = 0; ready && i < 256; ++i) if (c.select(i)) {
                auto item = mj::Value::object();
                item.set("index", (int64_t)i);
                item.set("name", c.name);
                item.set("address", c.addr);
                if (!c.state(state, err)) { fprintf(stderr, "%s\n", err.c_str()); return 1; }
                item.set("state", state);
                items.push(std::move(item));
            }
            result.set("instances", std::move(items));
        } else if (sub == "start" || sub == "stop" || sub == "adb") {
            int i = args.size() > 2 ? number(args[2], 255) : 0;
            int wait = 60;
            for (size_t k = 3; k < args.size(); ++k) {
                if (args[k] == "--json") continue;
                if (sub != "start" || args[k] != "--wait" || ++k == args.size()) return 2;
                wait = number(args[k], 300);
            }
            if (i < 0 || wait < 1) return 2;
            if ((sub != "stop" && !ready) || !c.select(i, sub == "stop")) {
                fprintf(stderr, "local MuMu Core instance not found\n"); return 1;
            }
            if ((sub == "start" && !c.start(wait, err)) || (sub == "stop" && !c.stop(err))) {
                fprintf(stderr, "%s: %s\n", sub.c_str(), err.c_str()); return 1;
            }
            result.set("index", (int64_t)i);
            if (!c.addr.empty()) result.set("address", c.addr);
            if (sub == "start") result.set("android_started", true);
        } else {
            fprintf(stderr, "Core only: mumu status|list|adb|start|stop [index] [--wait seconds]. Import with tools/import-mumu-core.ps1.\n");
            return 2;
        }
        printf("%s\n", mj::Value::dump_pretty(result).c_str());
        return (ready || sub == "stop") ? 0 : 1;
    }
};
} // namespace hub
