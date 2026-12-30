#pragma once
#include "json.hpp"
#include <charconv>
#include <map>
#include <string_view>

namespace hub::arknights_resources {
inline constexpr const char* version_url = "https://ak-conf.hypergryph.com/config/prod/official/Android/version";
inline constexpr const char* bundles = "/sdcard/Android/data/com.hypergryph.arknights/files/Bundles";
inline constexpr const char* catalog_root = "https://ak.hycdn.cn/assetbundle/official/Android/assets/";
inline constexpr const char* hot_list = "hot_update_list.json";
inline constexpr const char* local_list = "persistent_res_list.json";
inline constexpr size_t manifest_limit = 8 * 1024 * 1024;
using Files = std::map<std::string, uint64_t>;
struct Version { std::string client, resources; };
inline bool version_token(const std::string& s, const char* allowed) {
    return !s.empty() && s.size() <= 64 && s.find_first_not_of(allowed) == std::string::npos &&
           s.front() >= '0' && s.front() <= '9';
}
inline bool parse_version(const std::string& text, Version& out) {
    mj::Value v;
    if (text.size() > 4096 || !mj::try_parse(text, v) || !v.is_object()) return false;
    Version next{v.get_str("clientVersion"), v.get_str("resVersion")};
    if (!version_token(next.client, "0123456789.") || !version_token(next.resources, "0123456789-")) return false;
    out = std::move(next);
    return true;
}
inline bool resource_path(const std::string& name) {
    if (name.size() > 240 || name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_./-[]#'") != std::string::npos)
        return false;
    for (size_t start = 0;;) {
        const auto end = name.find('/', start);
        const auto part = name.substr(start, end == std::string::npos ? end : end - start);
        if (part.empty() || part.front() == '.' || part.front() == '-' || part.back() == '.' ||
            part == "cookies" || part == "shared_prefs" || part == "sdk" || part == "logs" || part == "httpcache")
            return false;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    auto suffix = [&](std::string_view ext) {
        return name.size() > ext.size() && name.compare(name.size() - ext.size(), ext.size(), ext) == 0;
    };
    return suffix(".ab") || suffix(".usm") || (name.rfind("anon/", 0) == 0 && suffix(".bin")) ||
           (name.find('/') == std::string::npos && suffix(".idx"));
}
// The installed list is a subset of the CDN catalog: uninstalled optional files are normal.
inline bool expected_files(const std::string& hot, const std::string& local,
                           const std::string& revision, Files& out) {
    mj::Value h, p;
    if (hot.size() > manifest_limit || local.size() > manifest_limit ||
        !mj::try_parse(hot, h) || !mj::try_parse(local, p) || !h.is_object() || !p.is_object() ||
        revision.empty() || h.get_str("versionId") != revision) return false;
    const auto index = h.get_str("manifestName");
    if (index.size() != 36 || index.substr(32) != ".idx" ||
        index.substr(0, 32).find_first_not_of("0123456789abcdef") != std::string::npos ||
        p.get_str("manifestName") != index) return false;
    const auto* remote = h.find("abInfos");
    const auto* installed = p.find("abInfos");
    if (!remote || !remote->is_array() || remote->items().size() > 100000 || !installed || !installed->is_array() ||
        installed->items().empty() || installed->items().size() > remote->items().size()) return false;
    std::map<std::string, const mj::Value*> catalog;
    for (const auto& e : remote->items()) {
        const auto name = e.get_str("name");
        if (!name.empty() && !catalog.emplace(name, &e).second) return false;
    }
    Files next{{hot_list, hot.size()}, {local_list, local.size()}};
    uint64_t total = 0;
    for (const auto& e : installed->items()) {
        const auto name = e.get_str("name");
        const auto* size = e.find("abSize");
        const auto ref = catalog.find(name);
        if (!resource_path(name) || !size || !size->is_int() || size->as_int() <= 0 ||
            size->as_int() > 4LL * 1024 * 1024 * 1024 || ref == catalog.end() ||
            ref->second->get_int("abSize", -1) != size->as_int() ||
            ref->second->get_str("hash") != e.get_str("hash") || ref->second->get_str("md5") != e.get_str("md5") ||
            (name == index && e.get_str("hash") != revision) ||
            !next.emplace(name, static_cast<uint64_t>(size->as_int())).second) return false;
        total += static_cast<uint64_t>(size->as_int());
        if (total > 64ULL * 1024 * 1024 * 1024) return false;
    }
    if (!next.count(index)) return false;
    out = std::move(next);
    return true;
}
inline bool matches_inventory(std::string_view text, const Files& expected) {
    Files actual;
    while (!text.empty()) {
        const auto end = text.find('\n');
        auto line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const auto space = line.find(' ');
        if (space == std::string_view::npos || line.substr(space, 3) != " ./") return false;
        uint64_t size = 0;
        const auto r = std::from_chars(line.data(), line.data() + space, size);
        const std::string name(line.substr(space + 3));
        const auto item = expected.find(name);
        if (r.ec != std::errc{} || r.ptr != line.data() + space || item == expected.end() ||
            item->second != size || !actual.emplace(name, size).second) return false;
    }
    return actual == expected;
}
} // namespace hub::arknights_resources
