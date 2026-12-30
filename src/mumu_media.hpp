#pragma once
#include "mumu_provision.hpp"
#include <xmllite.h>
#include <shlwapi.h>
#include <wrl/client.h>
#pragma comment(lib, "xmllite.lib")
#pragma comment(lib, "shlwapi.lib")

namespace hub::mumu_media {
// Only repair a missing declaration, never change an attachment or a VDI.
inline bool ensure_system(std::string& xml, const std::filesystem::path& disk,
                          const std::string& vm, std::string& err) {
    using namespace mumu_provision::detail;
    using Microsoft::WRL::ComPtr;
    err = "Invalid MuMu media registry: conflicting system disk or unsupported layout";
    if (!valid_mumu_vm_id(vm) || xml.empty() || xml.size() > 1024 * 1024) return false;
    std::string id;
    try { id = "{" + uuid(vdi_uuid(disk)) + "}"; }
    catch (const std::exception& e) { err = std::string("Invalid system.vdi: ") + e.what(); return false; }
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(xml.data()), static_cast<UINT>(xml.size())));
    ComPtr<IXmlReader> r;
    if (!stream || FAILED(CreateXmlReader(__uuidof(IXmlReader), reinterpret_cast<void**>(r.GetAddressOf()), nullptr)) ||
        FAILED(r->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit)) ||
        FAILED(r->SetInput(stream.Get()))) return false;
    auto attr = [&](const wchar_t* key) -> std::string {
        if (r->MoveToAttributeByName(key, nullptr) != S_OK) return {};
        const wchar_t* raw = nullptr; std::string value;
        if (r->GetValue(&raw, nullptr) == S_OK && raw) value = util::wide_to_utf8(raw);
        r->MoveToElement(); return value;
    };
    const auto path = disk.generic_u8string();
    bool machine = false, registry = false, registered = false, port = false, attached = false, image = false;
    std::vector<std::wstring> chain;
    XmlNodeType type{}; HRESULT hr;
    while ((hr = r->Read(&type)) == S_OK) {
        if (type != XmlNodeType_Element) continue;
        UINT d = 0; const wchar_t* name = nullptr;
        if (FAILED(r->GetDepth(&d)) || d > 64 || FAILED(r->GetQualifiedName(&name, nullptr))) return false;
        chain.resize(d); chain.emplace_back(name);
        const auto& tag = chain.back();
        if (tag == L"Machine") {
            if (machine || d != 1 || chain[0] != L"VirtualBox" ||
                _stricmp(attr(L"uuid").c_str(), ("{" + vm + "}").c_str())) return false;
            machine = true;
        } else if (tag == L"HardDisks") {
            if (!machine || registry || d != 3 || chain[1] != L"Machine" || chain[2] != L"MediaRegistry") return false;
            registry = true;
        } else if (tag == L"HardDisk") {
            if (!registry || d < 4 || chain[3] != L"HardDisks") return false;
            auto loc = attr(L"location"); std::replace(loc.begin(), loc.end(), char(92), char(47));
            const bool same = !_stricmp(attr(L"uuid").c_str(), id.c_str());
            const auto filename = loc.substr(loc.find_last_of(char(47)) + 1);
            if (same || !_stricmp(filename.c_str(), "system.vdi")) {
                if (registered || !same || d != 4 || _stricmp(loc.c_str(), path.c_str()) ||
                    attr(L"format") != "VDI" || _stricmp(attr(L"type").c_str(), "Readonly")) return false;
                registered = true;
            }
        } else if (tag == L"AttachedDevice") {
            port = attr(L"port") == "0";
            if (port && (attached || d != 5 || chain[2] != L"Hardware" || chain[3] != L"StorageControllers" ||
                         chain[4] != L"StorageController" || attr(L"type") != "HardDisk" || attr(L"device") != "0")) return false;
            if (port) attached = true;
        } else if (tag == L"Image") {
            if (d != 6 || chain[5] != L"AttachedDevice") return false;
            const bool same = !_stricmp(attr(L"uuid").c_str(), id.c_str());
            if (port != same || (same && image)) return false;
            if (same) image = true;
        }
    }
    if (hr != S_FALSE || !machine || !registry || !attached || !image) return false;
    const auto at = xml.find("<HardDisks>");
    if (at == std::string::npos || at != xml.rfind("<HardDisks>") || xml.find("</HardDisks>") == std::string::npos) return false;
    if (!registered) {
        const std::string nl = xml.find("\r\n") == std::string::npos ? "\n" : "\r\n";
        xml.insert(at + sizeof("<HardDisks>") - 1, nl + R"(        <HardDisk uuid=")" + id +
                   R"(" location=")" + xml_attr(path) + R"(" format="VDI" type="Readonly"/>)");
    }
    err.clear(); return true;
}

// No in-place fallback. Called under the per-VM lock.
inline bool commit(const std::string& path, const std::string& before, const std::string& after) {
    if (before == after) return true;
    if (after.empty() || after.size() > 1024 * 1024) return false;
    const auto target = util::utf8_to_wide(path);
    const auto temp = target + L"." + util::utf8_to_wide(util::random_hex(12)) + L".tmp";
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(file, after.data(), static_cast<DWORD>(after.size()), &written, nullptr) &&
              written == after.size() && FlushFileBuffers(file);
    CloseHandle(file);
    std::string current;
    if (ok && util::read_file(path, current) && current == before &&
        MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(temp.c_str()); return false;
}
} // namespace hub::mumu_media
