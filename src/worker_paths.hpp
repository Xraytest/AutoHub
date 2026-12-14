#pragma once
#include "json.hpp"
#include "util.hpp"

namespace util {

inline mj::Value resolve_worker_paths(mj::Value cfg, const std::string& base) {
    const auto resolve = [&](mj::Value& obj, const char* key, bool allow_command) {
        const auto text = obj.get_str(key, "");
        if (text.empty()) return;
        // Absolute and drive-relative paths retain Windows path semantics.
        const bool rooted = text.front() == '\\' || text.front() == '/' ||
                            (text.size() >= 2 && text[1] == ':');
        const auto resolved = absolute_path(rooted || base.empty() ? text : base + "\\" + text);
        if (allow_command && !rooted && text.find_first_of("\\/") == std::string::npos &&
            !file_exists(resolved)) return; // PATH lookup for a bare command
        obj.set(key, resolved);
    };
    resolve(cfg, "install_dir", false);
    for (const char* section : { "connect", "adb" }) {
        const auto* current = cfg.find(section);
        if (!current || !current->is_object()) continue;
        auto obj = *current;
        resolve(obj, "adb_path", true);
        if (std::string(section) == "connect") resolve(obj, "emulator_path", false);
        cfg.set(section, std::move(obj));
    }
    return cfg;
}

} // namespace util
