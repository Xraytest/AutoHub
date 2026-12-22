#pragma once
#include "mumu_manager.hpp"
#include "mumu_template.hpp"
#include "core_manager.hpp"
#include <objbase.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <winsvc.h>
#pragma comment(lib, "Shell32.lib")
#pragma comment(lib, "Uuid.lib")
#include <array>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <iterator>
#include <utility>
#include <fstream>
#include <stdexcept>
#pragma comment(lib, "Ole32.lib")
#pragma comment(lib, "Advapi32.lib")

namespace hub::mumu_provision {
namespace detail {
namespace fs = std::filesystem;
inline const fs::path vendor = LR"(C:\Program Files\Netease\MuMuPlayer-12.0\nx_device\12.0)";
inline const auto base = vendor / L"vms" / L"MuMuPlayer-12.0-base";
inline const char* renderer_sha = "d472cd6b4315a5d744676dff2b45f8448775ecc3841953c1d12b843fc8744946";
inline const char* manage_sha = "dd5233152a8dc1dfc6f6766012c247bda4eb11361a8adc6d6d233ffb714601ad";
inline const char* system_sha = "0d89030837bf104e5388c3c0066e0ffe3085c65e5fa997e2cef6e954cd5988ff";
inline const char* data_sha = "0f859b7f5ee757fe99a625cfa599767d1a8f4f8c2b8c6beaa0e600e45d3bbdc2";
inline const char* ota_sha = "5c37507fd515f6cda1c10dd7c80861ef10e23af63a48fd2594a247a730c468fd";
inline constexpr const wchar_t* devices[] = {L"d3dcompiler_47.dll", L"d3dcompiler_dxc_bridge.dll",
    L"dxcompiler.dll", L"libEGL.dll", L"libExternal.dll", L"libGLESv2.dll", L"libMediaCodec.dll",
    L"libRenderer.dll", L"nrd_renderer_ipc.dll", L"VaddressDevice.dll", L"vcomp140.dll"};
inline constexpr const wchar_t* adb_files[] = {L"adb.exe", L"AdbWinApi.dll", L"AdbWinUsbApi.dll"};

[[noreturn]] inline void fail(const std::string& msg, const fs::path& path = {}) {
    throw std::runtime_error(path.empty() ? msg : msg + ": " + path.u8string());
}
inline DWORD attrs(const fs::path& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    if (a == INVALID_FILE_ATTRIBUTES) {
        const auto e = GetLastError();
        if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND)
            fail("Cannot inspect path (Win32 " + std::to_string(e) + ")", path);
    } else if (a & FILE_ATTRIBUTE_REPARSE_POINT) fail("Refusing reparse point", path);
    return a;
}
inline void ancestors(const fs::path& path) {
    if (path.has_relative_path() && !path.parent_path().empty()) ancestors(path.parent_path());
    const DWORD a = attrs(path);
    if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) fail("Expected directory", path);
}
inline bool file(const fs::path& path) {
    ancestors(path.parent_path());
    const DWORD a = attrs(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY) && fs::file_size(path) != 0;
}
inline void require_file(const fs::path& path) {
    if (!file(path)) fail("Missing or empty runtime file", path);
}
inline void hash_check(const fs::path& path, const char* expected) {
    require_file(path);
    if (CoreManager::sha256_file(path.u8string()) != expected) fail("Unsupported MuMu runtime or template version", path);
}
inline void copy_new(const fs::path& src, const fs::path& dst) {
    require_file(src);
    ancestors(dst.parent_path());
    if (attrs(dst) != INVALID_FILE_ATTRIBUTES) fail("Refusing to overwrite", dst);
    if (!CopyFileW(src.c_str(), dst.c_str(), TRUE)) fail("Could not copy runtime file (Win32 " +
        std::to_string(GetLastError()) + ")", src);
}
inline fs::path root() {
    // Do not canonicalize through reparse points via MumuCore::core_root().
    const auto exe = fs::path(util::exe_path());
    if (!exe.is_absolute() || exe.parent_path().empty()) fail("Cannot resolve AutoHub executable directory");
    return exe.parent_path() / L"AutoHubData" / L"emulators" / L"mumu-core";
}
inline GUID guid() {
    GUID g{};
    if (FAILED(CoCreateGuid(&g))) fail("Could not generate a MuMu UUID");
    return g;
}
inline std::string uuid(const GUID& g) {
    char text[37];
    std::snprintf(text, sizeof(text), "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        static_cast<unsigned long>(g.Data1), unsigned(g.Data2), unsigned(g.Data3), unsigned(g.Data4[0]),
        unsigned(g.Data4[1]), unsigned(g.Data4[2]), unsigned(g.Data4[3]), unsigned(g.Data4[4]),
        unsigned(g.Data4[5]), unsigned(g.Data4[6]), unsigned(g.Data4[7]));
    return text;
}
// Own only the unique directory we successfully created. Do not replace any final path.
struct Stage {
    fs::path path;
    bool owned = false;
    explicit Stage(const fs::path& dst) : path(dst.parent_path() / (L".mumu-stage-" + fs::u8path(uuid(guid())).wstring())) {
        ancestors(path.parent_path());
        if (!CreateDirectoryW(path.c_str(), nullptr)) fail("Cannot create staging directory", path);
        owned = true;
    }
    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;
    ~Stage() {
        if (!owned) return;
        try {
            ancestors(path);
            std::error_code ec;
            fs::remove_all(path, ec);
        } catch (...) {} // fail closed if staging path was replaced by a reparse point
    }
    void commit(const fs::path& dst) {
        ancestors(path);
        ancestors(dst.parent_path());
        if (attrs(dst) != INVALID_FILE_ATTRIBUTES || !MoveFileExW(path.c_str(), dst.c_str(), MOVEFILE_WRITE_THROUGH))
            fail("Cannot publish MuMu directory without overwriting", dst);
        owned = false;
    }
};
// CopyFileW preserves file attributes; only a new copy in our private stage may be made writable.
inline void copy_writable_vdi(const fs::path& src, const Stage& stage, const wchar_t* name) {
    const auto dst = stage.path / name;
    copy_new(src, dst);
    const auto a = attrs(dst);
    if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY)) fail("Missing staged VDI", dst);
    if (a & FILE_ATTRIBUTE_READONLY) {
        // NORMAL is only valid by itself; use it when clearing the only attribute.
        const DWORD writable = a & ~FILE_ATTRIBUTE_READONLY;
        if (!SetFileAttributesW(dst.c_str(), writable ? writable : FILE_ATTRIBUTE_NORMAL))
            fail("Could not make staged VDI writable (Win32 " + std::to_string(GetLastError()) + ")", dst);
    }
}
inline void vmm_check() {
    // Validate the local backend without running it, installing anything or starting its driver.
    const fs::path vmm = LR"(C:\Program Files\MuMuVMMVbox\Hypervisor)";
    for (const auto n : {L"MuMuVMMManage.exe", L"MuMuVMMHeadless.exe", L"MuMuVMMSVC.exe", L"MuMuVMMVMM.dll"})
        require_file(vmm / n);
    hash_check(vmm / L"MuMuVMMManage.exe", manage_sha);
    auto scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) fail("Cannot check the installed MuMu VMM driver");
    auto driver = OpenServiceW(scm, L"MuMuVMMDrv", SERVICE_QUERY_STATUS);
    SERVICE_STATUS status{};
    const bool ok = driver && QueryServiceStatus(driver, &status) &&
                    (status.dwServiceType & SERVICE_KERNEL_DRIVER) != 0;
    if (driver) CloseServiceHandle(driver);
    CloseServiceHandle(scm);
    if (!ok) fail("MuMuVMMDrv kernel driver is missing or cannot be queried; install the compatible MuMuVMM first");
}
inline bool adb_complete(const fs::path& p) {
    for (auto n : adb_files) if (!file(p / n)) return false;
    return true;
}
inline void adb_setup(const fs::path& emulators) {
    const auto dst = emulators / L"sdk" / L"platform-tools";
    if (adb_complete(dst)) return;
    if (attrs(dst) != INVALID_FILE_ATTRIBUTES) fail("Existing Android platform-tools are incomplete; repair without overwriting", dst);
    std::vector<fs::path> sources;
    // Obtain the current user's actual SDK location from Windows, not PATH or a caller-supplied executable.
    PWSTR local = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &local))) {
        const fs::path sdk(local);
        CoTaskMemFree(local);
        sources.push_back(sdk / L"Android" / L"Sdk" / L"platform-tools");
    }
    sources.push_back(LR"(C:\Program Files\Android\android-sdk\platform-tools)");
    sources.push_back(emulators.parent_path() / L"tools" / L"scrcpy");
    for (const auto& src : sources) if (adb_complete(src)) {
        ancestors(dst.parent_path());
        fs::create_directories(dst.parent_path());
        Stage s(dst);
        for (auto n : adb_files) copy_new(src / n, s.path / n);
        s.commit(dst);
        return;
    }
    fail("No complete trusted local adb.exe + AdbWinApi.dll + AdbWinUsbApi.dll; supply Android SDK platform-tools", dst);
}
inline uint32_t le32(const unsigned char* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
inline GUID vdi_uuid(const fs::path& path, const GUID* replacement = nullptr) {
    require_file(path);
    std::fstream disk(path, std::ios::binary | std::ios::in | (replacement ? std::ios::out : std::ios::openmode{}));
    std::array<unsigned char, 456> h{};
    constexpr size_t media = 392, modify = 408, parent = 424;
    if (!disk.read(reinterpret_cast<char*>(h.data()), h.size()) || le32(h.data() + 64) != 0xbeda107fu ||
        le32(h.data() + 68) != 0x10001u || le32(h.data() + 72) < 384u ||
        (le32(h.data() + 76) != 1 && le32(h.data() + 76) != 2) ||
        std::any_of(h.begin() + parent, h.end(), [](unsigned char b) { return b != 0; }))
        fail("Expected standalone VDI v1.1 (no snapshot or parent)", path);
    GUID id{};
    static_assert(sizeof(GUID) == 16, "On-disk VDI UUID size");
    std::memcpy(&id, h.data() + media, sizeof(id));
    if (!valid_mumu_vm_id(uuid(id))) fail("Missing VDI media UUID", path);
    if (replacement) {
        const auto revision = guid();
        disk.seekp(media);
        disk.write(reinterpret_cast<const char*>(replacement), sizeof(id));
        disk.seekp(modify);
        disk.write(reinterpret_cast<const char*>(&revision), sizeof(revision));
        disk.close();
        if (!disk) fail("Could not assign unique VDI media and modification UUIDs", path);
        id = *replacement;
    }
    return id;
}
struct VdiInfo {
    uint32_t image_type = 0;
    GUID uuid{};
    GUID modify{};
    GUID parent{};
    GUID parent_modify{};
};
inline VdiInfo vdi_info(const fs::path& path) {
    require_file(path);
    std::ifstream disk(path, std::ios::binary | std::ios::in);
    std::array<unsigned char, 456> h{};
    if (!disk.read(reinterpret_cast<char*>(h.data()), h.size()) ||
        le32(h.data() + 64) != 0xbeda107fu || le32(h.data() + 68) != 0x10001u ||
        le32(h.data() + 72) < 384u)
        fail("Invalid VDI header", path);
    VdiInfo info;
    info.image_type = le32(h.data() + 76);
    std::memcpy(&info.uuid, h.data() + 392, sizeof(GUID));
    std::memcpy(&info.modify, h.data() + 408, sizeof(GUID));
    std::memcpy(&info.parent, h.data() + 424, sizeof(GUID));
    std::memcpy(&info.parent_modify, h.data() + 440, sizeof(GUID));
    return info;
}
inline const wchar_t* manage_exe() {
    return LR"(C:\Program Files\MuMuVMMVbox\Hypervisor\MuMuVMMManage.exe)";
}
// 运行 VBoxManage 命令并按退出码判断（closemedium 成功时无任何输出，不能只看 stdout）。
inline bool vmm_run(const std::wstring& args, std::string& out, DWORD timeout_ms) {
    out.clear();
    util::ProcHandle proc;
    const auto temp = util::utf8_to_wide(util::runtime_temp_dir());
    const auto env = util::make_env_block(L"", temp);
    const std::wstring cmd = L"\"" + std::wstring(manage_exe()) + L"\" " + args;
    if (env.empty() || !util::spawn_process(cmd, L"", env, proc, true)) return false;
    if (proc.stdin_write) { CloseHandle(proc.stdin_write); proc.stdin_write = nullptr; }
    std::string err;
    auto read_all = [](HANDLE h, std::string& sink) {
        char buf[1024];
        DWORD n = 0;
        while (h && ReadFile(h, buf, sizeof(buf), &n, nullptr) && n > 0) sink.append(buf, n);
    };
    std::thread t_out(read_all, proc.stdout_read, std::ref(out));
    std::thread t_err(read_all, proc.stderr_read, std::ref(err));
    DWORD code = 1;
    if (WaitForSingleObject(proc.process, timeout_ms) == WAIT_TIMEOUT) TerminateProcess(proc.process, 1);
    if (WaitForSingleObject(proc.process, 2000) == WAIT_OBJECT_0) GetExitCodeProcess(proc.process, &code);
    t_out.join();
    t_err.join();
    proc.close();
    if (!err.empty()) {
        if (!out.empty()) out += "\n";
        out += err;
    }
    return code == 0;
}
// 用 MuMu 自带 VBoxManage 创建 VDI 差异盘：父盘只读共享，子盘只保存增量块。
inline void create_diff_disk(const fs::path& parent, const fs::path& child) {
    require_file(parent);
    if (attrs(child) != INVALID_FILE_ATTRIBUTES) fail("Refusing to overwrite", child);
    const VdiInfo parent_info = vdi_info(parent);
    if (parent_info.image_type != 1 && parent_info.image_type != 2)
        fail("Base image disk is not standalone VDI", parent);
    std::string out;
    if (!vmm_run(L"createmedium disk --filename \"" + child.wstring() + L"\" --diffparent \"" +
                 parent.wstring() + L"\" --format VDI", out, 120000))
        fail("Could not create differencing disk: " + util::trim_ascii(out), child);
    const VdiInfo child_info = vdi_info(child);
    if (child_info.image_type != 4 ||
        std::memcmp(&child_info.parent, &parent_info.uuid, sizeof(GUID)) != 0 ||
        std::memcmp(&child_info.parent_modify, &parent_info.modify, sizeof(GUID)) != 0)
        fail("Differencing disk parent mismatch", child);
    // createmedium 把临时 staging 路径登记进 VBox 媒体表；改名后必须以同一 UUID 释放，
    // 否则 registervm 会报“相同 UUID 磁盘已存在于 staging 路径”。closemedium 成功时无输出。
    std::string detached;
    if (!vmm_run(L"closemedium disk \"" + util::utf8_to_wide(uuid(child_info.uuid)) + L"\"",
                 detached, 30000))
        fail("Could not detach differencing disk from media registry: " + util::trim_ascii(detached), child);
}
inline std::string diff_registry_xml(const fs::path& parent_vdi, const fs::path& child_vdi) {
    const VdiInfo parent_info = vdi_info(parent_vdi);
    const VdiInfo child_info = vdi_info(child_vdi);
    std::string parent_loc = parent_vdi.generic_u8string();
    // xml_attr is declared below; escape minimal XML here.
    std::string escaped;
    for (char ch : parent_loc) {
        switch (ch) {
        case '&': escaped += "&amp;"; break;
        case '<': escaped += "&lt;"; break;
        case '>': escaped += "&gt;"; break;
        case '"': escaped += "&quot;"; break;
        case '\'': escaped += "&apos;"; break;
        default: escaped += ch;
        }
    }
    return std::string("<HardDisk uuid=\"{") + uuid(parent_info.uuid) + "}\" location=\"" + escaped +
           "\" format=\"VDI\" type=\"Normal\">\n          <HardDisk uuid=\"{" +
           uuid(child_info.uuid) + "}\" location=\"" + child_vdi.filename().u8string() +
           "\" format=\"VDI\" type=\"Normal\"/>\n        </HardDisk>";
}
inline std::string normal_disk_registry_xml(const GUID& disk_uuid, const char* location) {
    return "<HardDisk uuid=\"{" + uuid(disk_uuid) + "}\" location=\"" + location +
           "\" format=\"VDI\" type=\"Normal\"/>";
}
inline void runtime_check(const fs::path& r) {
    ancestors(r / L"vms");
    if (attrs(r / L"vms") == INVALID_FILE_ATTRIBUTES) fail("Missing VM directory", r / L"vms");
    for (const auto p : {L"nx_main", L"shell", L"qml", L"CefView", L"rcc", L"device\\shell"})
        if (attrs(r / p) != INVALID_FILE_ATTRIBUTES) fail("Existing runtime contains unsupported vendor shell files", r / p);
    for (const auto n : devices) require_file(r / L"device" / n);
    hash_check(r / L"device" / L"libRenderer.dll", renderer_sha);
    vdi_uuid(r / L"system.vdi");
}
inline void templates_check(const fs::path& p) {
    hash_check(p / L"data.vdi", data_sha);
    hash_check(p / L"ota.vdi", ota_sha);
    vdi_uuid(p / L"data.vdi");
    vdi_uuid(p / L"ota.vdi");
}
inline void templates_copy(const fs::path& p) {
    for (auto name : {L"data.vdi", L"ota.vdi"}) copy_new(base / name, p / name);
    templates_check(p);
}
inline std::string xml_attr(const std::string& str) {
    std::string out;
    for (const auto ch : str) switch (ch) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&apos;"; break;
        default: out += ch;
    }
    return out;
}
inline void write_text(const fs::path& p, const std::string& text) {
    if (attrs(p) != INVALID_FILE_ATTRIBUTES) fail("Refusing to overwrite", p);
    std::ofstream out(p, std::ios::binary);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.close();
    if (!out) fail("Could not write VM configuration", p);
}
// 生成指定磁盘布局的 VM 配置（创建与迁移共用）：index 决定 AutoHub-MuMu-<index> 名称和 ADB 端口。
inline std::string render_vm_xml(int index, int width, int height, const GUID& vm, const GUID& mac_id,
                                 const GUID& data, const GUID& ota, const std::string& data_registry,
                                 const std::string& ota_registry, int cpu_cores = 4, int ram_mb = 5120) {
    const auto r = root();
    const std::string name = "AutoHub-MuMu-" + std::to_string(index);
    const auto port = std::to_string(16484 + index);
    const auto instance = "ginstance" + std::to_string((uint64_t(vm.Data1) << 32) |
        (uint64_t(vm.Data2) << 16) | uint64_t(vm.Data3));
    std::string mac = "02";
    constexpr char hex[] = "0123456789ABCDEF";
    for (int i = 3; i < 8; ++i) {
        mac += hex[mac_id.Data4[i] >> 4];
        mac += hex[mac_id.Data4[i] & 15];
    }
    auto system_path = (r / L"system.vdi").generic_u8string();
    const auto device_path = (r / L"device" / L"VaddressDevice.dll").u8string();
    const std::pair<std::string, std::string> values[] = {
        {"@VM@", uuid(vm)}, {"@SYSTEM@", uuid(vdi_uuid(r / L"system.vdi"))},
        {"@DATA@", uuid(data)}, {"@OTA@", uuid(ota)},
        {"@DATA_REGISTRY@", data_registry}, {"@OTA_REGISTRY@", ota_registry},
        {"@NAME@", name}, {"@INSTANCE@", instance}, {"@MAC@", mac}, {"@PORT@", port},
        {"@CPU_CORES@", std::to_string(cpu_cores)}, {"@RAM_MB@", std::to_string(ram_mb)},
        {"@SYSTEM_PATH@", xml_attr(system_path)}, {"@DEVICE@", xml_attr(device_path)}};
    const std::string xml(vm_xml);
    std::string config;
    size_t pos = 0;
    for (;;) {
        const auto begin = xml.find('@', pos);
        config.append(xml, pos, begin == std::string::npos ? begin : begin - pos);
        if (begin == std::string::npos) break;
        const auto end = xml.find('@', begin + 1);
        if (end == std::string::npos) fail("Invalid MuMu template token");
        const auto token = xml.substr(begin, end - begin + 1);
        const auto it = std::find_if(std::begin(values), std::end(values), [&](const auto& entry) { return entry.first == token; });
        if (it == std::end(values)) fail("Unknown MuMu template token");
        config += it->second;
        pos = end + 1;
    }
    return config;
}
inline void write_vm_files(const fs::path& dir, int index, int width, int height,
                           const GUID& data, const GUID& ota, const std::string& data_registry,
                           const std::string& ota_registry, GUID& out_vm_uuid, bool overwrite,
                           int cpu_cores = 4, int ram_mb = 5120) {
    const GUID vm = guid(), mac_id = guid();
    out_vm_uuid = vm;
    const std::string config = render_vm_xml(index, width, height, vm, mac_id, data, ota,
                                             data_registry, ota_registry, cpu_cores, ram_mb);
    const std::string name = "AutoHub-MuMu-" + std::to_string(index);
    const fs::path nemu = dir / fs::u8path(name + ".nemu");
    const fs::path disp = dir / L"display-size.txt";
    if (overwrite) {
        if (!util::write_file(nemu.u8string(), config)) fail("Could not write VM configuration", nemu);
        if (attrs(disp) == INVALID_FILE_ATTRIBUTES)
            write_text(disp, std::to_string(width) + " " + std::to_string(height) + "\n");
    } else {
        write_text(nemu, config);
        write_text(disp, std::to_string(width) + " " + std::to_string(height) + "\n");
    }
}
} // namespace detail

inline bool deploy(std::string& err) {
    using namespace detail;
    err.clear();
    try {
        const auto r = root();
        ancestors(r);
        vmm_check();
        const auto templates = r / L"templates";
        if (attrs(r) != INVALID_FILE_ATTRIBUTES) {
            runtime_check(r);
            if (attrs(templates) != INVALID_FILE_ATTRIBUTES) {
                templates_check(templates);
                adb_setup(r.parent_path());
            } else {
                // Existing imports are kept intact; only add a separately committed clean template directory.
                Stage s(templates);
                templates_copy(s.path);
                adb_setup(r.parent_path());
                s.commit(templates);
            }
        } else {
            fs::create_directories(r.parent_path());
            Stage s(r);
            fs::create_directory(s.path / L"device");
            fs::create_directory(s.path / L"vms");
            fs::create_directory(s.path / L"templates");
            // Verify the actual bytes to be rewritten; never re-sign an imported or published disk.
            const auto system = s.path / L"system.vdi";
            copy_writable_vdi(base / L"system.vdi", s, L"system.vdi");
            hash_check(system, system_sha);
            const auto system_id = guid();
            vdi_uuid(system, &system_id);
            for (auto n : devices) copy_new(vendor / L"device" / n, s.path / L"device" / n);
            runtime_check(s.path);
            templates_copy(s.path / L"templates");
            adb_setup(r.parent_path());
            s.commit(r);
        }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

// Precondition: the caller has successfully deployed the runtime under its registry lock.
// This function creates a VM only; it never installs or repairs runtime files.
// base_vm_dir 非空时从冻结基础镜像生成 VDI 差异子盘（共享父盘游戏本体），否则从原厂模板创建。
inline bool create(int index, int width, int height, std::string& err,
                   const std::string& base_vm_dir = {}, int cpu_cores = 4, int ram_mb = 5120) {
    using namespace detail;
    err.clear();
    if (index < 0 || index > 255 || width < 1 || width > 8192 || height < 1 || height > 8192 ||
        cpu_cores < 1 || cpu_cores > 16 || ram_mb < 1024 || ram_mb > 32768) {
        err = "Invalid MuMu index, resolution or performance"; return false;
    }
    try {
        const auto r = root();
        const std::string name = "AutoHub-MuMu-" + std::to_string(index);
        const auto dst = r / L"vms" / fs::u8path(name);
        ancestors(dst.parent_path());
        if (attrs(dst) != INVALID_FILE_ATTRIBUTES) fail("VM directory already exists", dst);
        GUID data = guid(), ota = guid(), vm_uuid{};
        Stage s(dst);
        std::string data_registry, ota_registry;
        if (base_vm_dir.empty()) {
            copy_writable_vdi(r / L"templates" / L"data.vdi", s, L"data.vdi");
            copy_writable_vdi(r / L"templates" / L"ota.vdi", s, L"ota.vdi");
            templates_check(s.path);
            vdi_uuid(s.path / L"data.vdi", &data);
            vdi_uuid(s.path / L"ota.vdi", &ota);
            data_registry = normal_disk_registry_xml(data, "data.vdi");
            ota_registry = normal_disk_registry_xml(ota, "ota.vdi");
        } else {
            const fs::path base_dir = fs::u8path(base_vm_dir);
            // 游戏本体/热更新只在冻结基础镜像的父盘；克隆实例仅生成差异盘保存账号与个人增量数据。
            create_diff_disk(base_dir / L"data.vdi", s.path / L"data.vdi");
            create_diff_disk(base_dir / L"ota.vdi", s.path / L"ota.vdi");
            data = vdi_info(s.path / L"data.vdi").uuid;
            ota = vdi_info(s.path / L"ota.vdi").uuid;
            data_registry = diff_registry_xml(base_dir / L"data.vdi", s.path / L"data.vdi");
            ota_registry = diff_registry_xml(base_dir / L"ota.vdi", s.path / L"ota.vdi");
        }
        write_vm_files(s.path, index, width, height, data, ota, data_registry, ota_registry, vm_uuid, false,
                       cpu_cores, ram_mb);
        s.commit(dst);
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
// ---- 迁移通道：为调用方生成差分盘/机器配置（不触碰 Vmm 之外的注册表） ----
inline bool inspect_vdi(const std::string& path, uint32_t& type, GUID& disk_uuid, GUID& modify_uuid,
                        std::string& err) {
    err.clear();
    try {
        const detail::VdiInfo info = detail::vdi_info(std::filesystem::u8path(path));
        type = info.image_type;
        disk_uuid = info.uuid;
        modify_uuid = info.modify;
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
inline bool make_diff_disk(const std::string& parent, const std::string& child, std::string& err) {
    err.clear();
    try {
        detail::create_diff_disk(std::filesystem::u8path(parent), std::filesystem::u8path(child));
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
inline std::string normal_registry_xml(const GUID& disk_uuid, const char* location) {
    return detail::normal_disk_registry_xml(disk_uuid, location);
}
// 尽力从 VMM 全局媒体表移除指定 UUID 的磁盘（VM 删除/回滚后清理陈旧登记，失败不致命）。
inline bool close_medium(const GUID& disk_uuid, std::string& err) {
    err.clear();
    return detail::vmm_run(L"closemedium disk \"" + util::utf8_to_wide(detail::uuid(disk_uuid)) + L"\"",
                           err, 30000);
}
inline std::string diff_registry_xml(const std::string& parent, const std::string& child) {
    return detail::diff_registry_xml(std::filesystem::u8path(parent), std::filesystem::u8path(child));
}
inline bool write_machine_files(const std::string& dir, int index, int width, int height,
                                const GUID& data, const GUID& ota, const std::string& data_registry,
                                const std::string& ota_registry, GUID& out_vm_uuid, bool overwrite,
                                std::string& err, int cpu_cores = 4, int ram_mb = 5120) {
    err.clear();
    try {
        detail::write_vm_files(std::filesystem::u8path(dir), index, width, height, data, ota,
                               data_registry, ota_registry, out_vm_uuid, overwrite, cpu_cores, ram_mb);
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
} // namespace hub::mumu_provision
