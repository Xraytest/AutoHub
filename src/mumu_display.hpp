#pragma once
#include <string>
#include <cctype>
#include <windows.h>

namespace hub {
inline bool valid_mumu_vm_id(const std::string& id) {
    if (id.size() != 36) return false;
    for (size_t i = 0; i < id.size(); ++i) {
        const bool separator = i == 8 || i == 13 || i == 18 || i == 23;
        if (separator ? id[i] != '-' : !std::isxdigit(static_cast<unsigned char>(id[i]))) return false;
    }
    return id != "00000000-0000-0000-0000-000000000000";
}
// Separate process: one short-lived local RPC interface per boot. No window or message loop.
int serve_mumu_display(const std::string& instance, int index, DWORD parent_pid, const std::string& uuid);
class BootDisplay {
    HANDLE process_ = nullptr;
public:
    BootDisplay() = default;
    BootDisplay(const BootDisplay&) = delete;
    BootDisplay& operator=(const BootDisplay&) = delete;
    ~BootDisplay();
    bool begin(const std::string& root, const std::string& instance, int index, const std::string& uuid,
               bool force_dedicated, std::string& error);
    bool delivered() const;
};
}
