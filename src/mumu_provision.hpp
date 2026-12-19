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
    if (!exe.is_absolute() || exe.parent_path().empty()) fail("Cannot resolve MaaHub executable directory");
    return exe.parent_path() / L"MaaHubData" / L"emulators" / L"mumu-core";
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
// base_vm_dir 非空时从冻结基础镜像的 VM 目录复制 data.vdi/ota.vdi（克隆），否则从原厂模板创建。
inline bool create(int index, int width, int height, std::string& err,
                   const std::string& base_vm_dir = {}) {
    using namespace detail;
    err.clear();
    if (index < 0 || index > 255 || width < 1 || width > 8192 || height < 1 || height > 8192) {
        err = "Invalid MuMu index or resolution"; return false;
    }
    try {
        const auto r = root();
        const std::string name = "MaaHub-MuMu-" + std::to_string(index);
        const auto dst = r / L"vms" / fs::u8path(name);
        ancestors(dst.parent_path());
        if (attrs(dst) != INVALID_FILE_ATTRIBUTES) fail("VM directory already exists", dst);
        const auto vm = guid(), data = guid(), ota = guid(), mac_id = guid();
        const auto port = std::to_string(16484 + index);
        const auto instance = "ginstance" + std::to_string((uint64_t(vm.Data1) << 32) |
            (uint64_t(vm.Data2) << 16) | uint64_t(vm.Data3));
        // Locally administered unicast, independent of VM and medium IDs.
        std::string mac = "02";
        constexpr char hex[] = "0123456789ABCDEF";
        for (int i = 3; i < 8; ++i) {
            mac += hex[mac_id.Data4[i] >> 4];
            mac += hex[mac_id.Data4[i] & 15];
        }
        Stage s(dst);
        if (base_vm_dir.empty()) {
            copy_writable_vdi(r / L"templates" / L"data.vdi", s, L"data.vdi");
            copy_writable_vdi(r / L"templates" / L"ota.vdi", s, L"ota.vdi");
            templates_check(s.path);
        } else {
            const fs::path base_dir = fs::u8path(base_vm_dir);
            require_file(base_dir / L"data.vdi");
            require_file(base_dir / L"ota.vdi");
            copy_writable_vdi(base_dir / L"data.vdi", s, L"data.vdi");
            copy_writable_vdi(base_dir / L"ota.vdi", s, L"ota.vdi");
            // 基础镜像盘必须是独立 VDI（vdi_uuid 校验 standalone/无 parent）；克隆不得共享可写盘。
            vdi_uuid(s.path / L"data.vdi");
            vdi_uuid(s.path / L"ota.vdi");
        }
        vdi_uuid(s.path / L"data.vdi", &data);
        vdi_uuid(s.path / L"ota.vdi", &ota);
        auto system_path = (r / L"system.vdi").generic_u8string();
        const auto device_path = (r / L"device" / L"VaddressDevice.dll").u8string();
        const std::pair<std::string, std::string> values[] = {{"@VM@", uuid(vm)}, {"@SYSTEM@", uuid(vdi_uuid(r / L"system.vdi"))},
            {"@DATA@", uuid(data)}, {"@OTA@", uuid(ota)}, {"@NAME@", name}, {"@INSTANCE@", instance},
            {"@MAC@", mac}, {"@PORT@", port}, {"@SYSTEM_PATH@", xml_attr(system_path)}, {"@DEVICE@", xml_attr(device_path)}};
        // Expand template once, so a literal token in a valid path is never recursively interpolated.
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
        write_text(s.path / fs::u8path(name + ".nemu"), config);
        write_text(s.path / L"display-size.txt", std::to_string(width) + " " + std::to_string(height) + "\n");
        s.commit(dst);
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
} // namespace hub::mumu_provision
