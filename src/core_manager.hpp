// 核心管理：MAA / MaaEnd / StarRailCopilot 核心的登记、版本探测、检查更新、拉取与更新
// - 核心 = 一个可用的 MAA/MaaEnd/StarRailCopilot 程序目录
// - 支持三种来源：adopt（收养本机已有安装）/ download（从官方源拉取）/ manual（手动登记）
// - 下载走 WinHTTP，多源回退（直连 GitHub → gh-proxy → ghfast → moeyy → Mirror酱）
// - 解包使用 Windows 自带 tar.exe（支持 zip），零第三方依赖
#pragma once
#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "json.hpp"
#include "settings.hpp"
#include "util.hpp"

namespace hub {

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

struct CoreInfo {
    std::string id;           // core-xxxx
    std::string kind;         // maa | maaend
    std::string name;         // 显示名，如 "MAA 官服核心"
    std::string path;         // 程序目录
    std::string version;      // 发行包/资源版本（MAA: MaaCore 版本; MaaEnd: interface.json 版本）
    std::string core_ver;     // 底层核心 DLL 版本（MaaCore Ver / MaaEnd Core Ver）
    std::string source;       // adopt | download | manual
    std::string release_tag;  // 来源 release tag（下载安装时记录，版本比较以此为准）
    double created_at = 0;
    double updated_at = 0;
    bool is_default = false;  // 该类型的默认核心（新建执行器时使用）

    mj::Value to_json() const {
        mj::Value v = mj::Value::object();
        v.set("id", id);
        v.set("kind", kind);
        v.set("name", name);
        v.set("path", path);
        v.set("version", version);
        v.set("core_ver", core_ver);
        v.set("source", source);
        v.set("release_tag", release_tag);
        v.set("created_at", created_at);
        v.set("updated_at", updated_at);
        v.set("is_default", is_default);
        return v;
    }
    static CoreInfo from_json(const mj::Value& v) {
        CoreInfo c;
        c.id = v.get_str("id", "");
        c.kind = v.get_str("kind", "");
        c.name = util::fix_mojibake(v.get_str("name", ""));
        c.path = v.get_str("path", "");
        c.version = v.get_str("version", "");
        c.core_ver = v.get_str("core_ver", "");
        c.source = v.get_str("source", "manual");
        c.release_tag = v.get_str("release_tag", "");
        c.created_at = v.get_int("created_at", 0);
        c.updated_at = v.get_int("updated_at", 0);
        c.is_default = v.get_bool("is_default", false);
        return c;
    }
};

struct UpdateInfo {
    bool ok = false;
    std::string error;
    std::string kind;            // maa | maaend | src（由调用方填充）
    std::string current;         // 当前版本（探测值）
    std::string current_tag;     // 当前核心记录的 release tag（可空）
    std::string latest;          // 上游版本名（tag_name / Mirror酱 version_name）
    std::string latest_tag;      // 上游 release tag
    std::string download_url;
    std::string asset_name;      // 选中的资产文件名
    long long asset_size = 0;    // 资产字节数（0 = 未知）
    std::string asset_sha256;    // 上游给出的 sha256（可空，空则不校验）
    std::string source_name;
    bool has_update = false;
    // 当前核心没有 tag 且版本口径与上游不同（如 MaaEnd tag=v3.0.0 / interface=5.15.0-beta.1）
    // 此时无法可靠判定新旧，置位让 UI 提示「口径不一致，建议按上游 tag 安装」
    bool tag_mismatch = false;
};

class CoreManager {
public:
    // state_dir: 登记表目录（<exe_dir>\state）
    // cores_root: 核心实际存放根目录（<exe_dir>\cores），由 AutoHub 内部管理
    CoreManager(std::string state_dir, std::string cores_root)
        : dir_(std::move(state_dir)), cores_root_(std::move(cores_root)) {
        util::ensure_dir(cores_root_);
        if (!load()) rebuild_from_cores_dir();
        dedup_and_enrich();
    }

    // 核心根目录（UI 展示用）
    const std::string& cores_root() const { return cores_root_; }

    // 内部核心根目录：<exe_dir>\cores
    static std::string default_cores_root() {
        return util::data_sub("cores");
    }

    // 递归复制目录（用于一次性导入）
    static bool copy_tree(const std::string& src, const std::string& dst) {
        util::ensure_dir(dst);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(util::utf8_to_wide(src + "\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return false;
        bool ok = true;
        do {
            std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            std::string s = src + "\\" + util::wide_to_utf8(name);
            std::string d = dst + "\\" + util::wide_to_utf8(name);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!copy_tree(s, d)) { ok = false; break; }
            } else {
                if (!CopyFileW(util::utf8_to_wide(s).c_str(),
                               util::utf8_to_wide(d).c_str(), FALSE)) {
                    ok = false;
                    break;
                }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        return ok;
    }

    static void remove_tree(const std::string& path) {
        if (path.empty() || !util::dir_exists(path)) return;
        // 先解除顶层目录联接（junction），避免 SHFileOperationW 误删共享目录内容或失败
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(util::utf8_to_wide(path + "\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                std::wstring nm = fd.cFileName;
                if (nm == L"." || nm == L"..") continue;
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                    && (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                    std::wstring sub = util::utf8_to_wide(path) + L"\\" + nm;
                    RemoveDirectoryW(sub.c_str());
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        std::wstring p = util::utf8_to_wide(path);
        // SHFileOperation 需要双 null 结尾
        std::vector<wchar_t> buf(p.begin(), p.end());
        buf.push_back(L'\0');
        buf.push_back(L'\0');
        SHFILEOPSTRUCTW op{};
        op.wFunc = FO_DELETE;
        op.pFrom = buf.data();
        op.fFlags = FOF_NO_UI | FOF_NOCONFIRMATION | FOF_SILENT;
        const int fop_rc = SHFileOperationW(&op);   // r24：失败不再无声吞掉
        if (fop_rc) util::trace("remove_tree rc=" + std::to_string(fop_rc) + " path=" + path);
    }

    static bool create_dir_junction(const std::string& link_path, const std::string& target_path) {
        std::wstring wlink = util::utf8_to_wide(link_path);
        std::wstring wtgt = util::utf8_to_wide(target_path);
        if (util::dir_exists(link_path)) RemoveDirectoryW(wlink.c_str());
        std::wstring cmd = L"cmd.exe /c mklink /J \"" + wlink + L"\" \"" + wtgt + L"\"";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        std::vector<wchar_t> cmdv(cmd.begin(), cmd.end());
        cmdv.push_back(L'\0');
        if (!CreateProcessW(nullptr, cmdv.data(), nullptr, nullptr, FALSE,
                            CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            return false;
        }
        WaitForSingleObject(pi.hProcess, 5000);
        DWORD ec = 1;
        GetExitCodeProcess(pi.hProcess, &ec);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return ec == 0 && util::dir_exists(link_path);
    }

    static bool hardlink_or_copy_tree(const std::string& src, const std::string& dst) {
        util::ensure_dir(dst);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(util::utf8_to_wide(src + "\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return false;
        bool ok = true;
        do {
            std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            std::string s = src + "\\" + util::wide_to_utf8(name);
            std::string d = dst + "\\" + util::wide_to_utf8(name);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!hardlink_or_copy_tree(s, d)) { ok = false; break; }
            } else {
                std::wstring ws = util::utf8_to_wide(s);
                std::wstring wd = util::utf8_to_wide(d);
                DeleteFileW(wd.c_str());
                if (!CreateHardLinkW(wd.c_str(), ws.c_str(), nullptr)) {
                    if (!CopyFileW(ws.c_str(), wd.c_str(), FALSE)) {
                        ok = false;
                        break;
                    }
                }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        return ok;
    }

    void reload() {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            cores_.clear();
            if (!load()) rebuild_from_cores_dir();
        }
        dedup_and_enrich();
    }

    // 严格只保留 MAA Core 与 MaaEnd Core 各 1 份，并补全 version / core_ver
    void dedup_and_enrich() {
        std::vector<CoreInfo> snapshot;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            snapshot = cores_;
        }
        std::vector<CoreInfo> next;
        for (const char* k : { "maa", "maaend", "src" }) {
            CoreInfo chosen;
            for (const auto& c : snapshot) {
                if (c.kind != k) continue;
                if (c.is_default || chosen.id.empty()) chosen = c;
            }
            if (chosen.id.empty()) continue;
            chosen.is_default = true;
            chosen.name = (std::string(k) == "maa") ? "MAA Core"
                        : (std::string(k) == "maaend" ? "MaaEnd Core" : "StarRailCopilot");
            if (std::string(k) == "maaend") {
                std::string fv = read_version_from_files("maaend", chosen.path);
                if (!fv.empty()) chosen.version = fv;
                if (chosen.core_ver.empty()) chosen.core_ver = probe_dll_version("maaend", chosen.path);
            } else if (std::string(k) == "src") {
                if (chosen.version.empty()) chosen.version = read_version_from_files("src", chosen.path);
                if (chosen.core_ver.empty()) chosen.core_ver = chosen.version;
            } else {
                if (chosen.version.empty()) chosen.version = probe_version("maa", chosen.path);
                if (chosen.core_ver.empty()) {
                    chosen.core_ver = chosen.version.empty()
                        ? probe_dll_version("maa", chosen.path) : chosen.version;
                }
            }
            next.push_back(std::move(chosen));
        }
        bool changed = (next.size() != snapshot.size());
        if (!changed) {
            for (size_t i = 0; i < next.size(); ++i) {
                if (next[i].id != snapshot[i].id || next[i].name != snapshot[i].name
                    || next[i].version != snapshot[i].version || next[i].core_ver != snapshot[i].core_ver
                    || next[i].is_default != snapshot[i].is_default) {
                    changed = true;
                    break;
                }
            }
        }
        if (changed) {
            {
                std::lock_guard<std::mutex> lk(mtx_);
                cores_ = std::move(next);
            }
            save();
        }
    }

    // 为执行器同步复制一份最新核心到 <cores_root>\executors\<exec_id>
    // （DLL/agent 目录硬链接或复制隔离；大型资源目录用目录联接共享以省盘且保持每实例独立目录）
    std::string sync_executor_core(const std::string& exec_id, const std::string& kind, bool force = false) {
        CoreInfo c = default_core(kind);
        if (c.id.empty() || c.path.empty() || exec_id.empty()) return "";
        // StarRailCopilot 目录较大（含 toolkit/assets）且配置按执行器命名隔离，
        // 直接共享核心目录，不再为每个执行器复制一份。
        if (kind == "src") return c.path;
        std::string dst = cores_root_ + "\\executors\\" + exec_id;
        std::string marker_path = dst + "\\.core_sync";
        std::string want = c.id + "|" + c.version + "|" + c.core_ver + "|" + c.path;
        std::string cur;
        if (!force && util::read_file(marker_path, cur) && cur == want && valid_core_dir(kind, dst)) {
            return dst;
        }
        if (util::dir_exists(dst)) {
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW(util::utf8_to_wide(dst + "\\*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    std::wstring nm = fd.cFileName;
                    if (nm == L"." || nm == L"..") continue;
                    std::string sub_u8 = util::wide_to_utf8(nm);
                    if (sub_u8 == "cache" || sub_u8 == "debug") continue;
                    std::string full = dst + "\\" + sub_u8;
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                            RemoveDirectoryW(util::utf8_to_wide(full).c_str());
                        } else {
                            remove_tree(full);
                        }
                    } else {
                        DeleteFileW(util::utf8_to_wide(full).c_str());
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }
        util::ensure_dir(dst);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(util::utf8_to_wide(c.path + "\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return c.path;
        do {
            std::wstring nm = fd.cFileName;
            if (nm == L"." || nm == L"..") continue;
            std::string name = util::wide_to_utf8(nm);
            if (name == "cache" || name == "debug" || name == "logs"
                || name == ".tmp" || name == ".core_sync") {
                continue;
            }
            std::string s = c.path + "\\" + name;
            std::string d = dst + "\\" + name;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (name == "maafw" || name == "agent") {
                    hardlink_or_copy_tree(s, d);
                } else {
                    if (!create_dir_junction(d, s)) hardlink_or_copy_tree(s, d);
                }
            } else {
                std::wstring ws = util::utf8_to_wide(s);
                std::wstring wd = util::utf8_to_wide(d);
                DeleteFileW(wd.c_str());
                if (!CreateHardLinkW(wd.c_str(), ws.c_str(), nullptr)) {
                    CopyFileW(ws.c_str(), wd.c_str(), FALSE);
                }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        if (!valid_core_dir(kind, dst)) return c.path;
        util::write_file(marker_path, want);
        return dst;
    }


    // ---------------------------------------------------------------- 查询
    std::vector<CoreInfo> list(const std::string& kind = "") const {
        std::lock_guard<std::mutex> lk(mtx_);
        std::vector<CoreInfo> out;
        for (auto& c : cores_) {
            if (kind.empty() || c.kind == kind) out.push_back(c);
        }
        return out;
    }

    bool get(const std::string& id, CoreInfo& out) const {
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = std::find_if(cores_.begin(), cores_.end(), [&](const CoreInfo& c) { return c.id == id; });
        if (it != cores_.end()) { out = *it; return true; }
        return false;
    }

    CoreInfo default_core(const std::string& kind) const {
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = std::find_if(cores_.begin(), cores_.end(), [&](const CoreInfo& c) {
            return c.kind == kind && c.is_default;
        });
        if (it != cores_.end()) return *it;
        it = std::find_if(cores_.begin(), cores_.end(), [&](const CoreInfo& c) {
            return c.kind == kind;
        });
        return it != cores_.end() ? *it : CoreInfo{};
    }

    // ---------------------------------------------------------------- 导入（一次性迁移）
    // 把系统里已有的安装**复制**进 AutoHub 内部 cores 目录后登记。
    // 仅由 --import-core 显式触发；默认流程不接触系统安装。
    std::string import_core(const std::string& kind, const std::string& src_path) {
        if (!valid_core_dir(kind, src_path)) return "";
        std::string version = probe_version(kind, src_path);
        std::string dest = cores_root_ + "\\" + kind + "-" + (version.empty() ? "unknown" : version);
        // 目标已存在则加后缀
        {
            std::lock_guard<std::mutex> lk(mtx_);
            if (std::any_of(cores_.begin(), cores_.end(), [&](const CoreInfo& x) { return x.path == dest; })) {
                dest = cores_root_ + "\\" + kind + "-" + version + "-" + util::random_hex(4);
            }
        }
        if (!copy_tree(src_path, dest)) return "";
        CoreInfo c;
        c.id = "core-" + util::random_hex(8);
        c.kind = kind;
        c.path = dest;
        c.name = (kind == "maa" ? "MAA Core" : (kind == "maaend" ? "MaaEnd Core" : "StarRailCopilot"));
        c.source = "import";
        c.created_at = util::now_sec();
        c.version = version;
        c.core_ver = (kind == "src") ? version : probe_dll_version(kind, dest);
        c.is_default = true;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            for (auto& x : cores_) {
                if (x.kind == kind) x.is_default = false;
            }
            cores_.push_back(c);
        }
        save();
        dedup_and_enrich();
        return c.id;
    }

    bool remove(const std::string& id) {
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = std::find_if(cores_.begin(), cores_.end(), [&](const CoreInfo& c) { return c.id == id; });
        if (it == cores_.end()) return false;
        std::string kind = it->kind;
        bool was_default = it->is_default;
        cores_.erase(it);
        if (was_default) {
            auto def_it = std::find_if(cores_.begin(), cores_.end(), [&](const CoreInfo& x) { return x.kind == kind; });
            if (def_it != cores_.end()) def_it->is_default = true;
        }
        save();
        return true;
    }

    bool set_default(const std::string& id) {
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = std::find_if(cores_.begin(), cores_.end(), [&](const CoreInfo& c) { return c.id == id; });
        if (it == cores_.end()) return false;
        std::string kind = it->kind;
        for (auto& c : cores_) {
            if (c.kind == kind) c.is_default = (c.id == id);
        }
        save();
        return true;
    }

    // ---------------------------------------------------------------- 版本探测
    // 子进程加载 DLL 查询真实版本（MaaCore Ver / MaaEnd Core Ver），失败返回空串
    static std::string probe_dll_version(const std::string& kind, const std::string& path) {
        const auto exe = util::exe_path();
        if (exe.empty()) return {};
        const auto wd = util::utf8_to_wide(util::runtime_dir());
        const auto temp = util::utf8_to_wide(util::runtime_temp_dir());
        auto env = util::make_env_block(L"", temp);
        if (wd.empty() || temp.empty() || env.empty()) return {};
        std::wstring cmd = L"\"" + exe + L"\" --core-version "
                           + util::utf8_to_wide(kind) + L" \""
                           + util::utf8_to_wide(util::absolute_path(path)) + L"\"";
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE rp = nullptr, wp = nullptr;
        if (CreatePipe(&rp, &wp, &sa, 0)) {
            SetHandleInformation(rp, HANDLE_FLAG_INHERIT, 0);
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
            si.wShowWindow = SW_HIDE;
            si.hStdOutput = wp;
            si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
            PROCESS_INFORMATION pi{};
            std::vector<wchar_t> cmdv(cmd.begin(), cmd.end());
            cmdv.push_back(L'\0');
            if (CreateProcessW(nullptr, cmdv.data(), nullptr, nullptr, TRUE,
                               CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, env.data(),
                               wd.c_str(), &si, &pi)) {
                CloseHandle(wp);
                wp = nullptr;
                std::string out;
                char buf[256];
                DWORD n = 0;
                while (ReadFile(rp, buf, sizeof(buf) - 1, &n, nullptr) && n > 0) {
                    buf[n] = 0;
                    out += buf;
                }
                WaitForSingleObject(pi.hProcess, 20000);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                CloseHandle(rp);
                while (!out.empty() && (out.back() == '\n' || out.back() == '\r'
                                        || out.back() == ' ')) out.pop_back();
                size_t st = out.find_first_not_of(" \r\n");
                if (st != std::string::npos) out = out.substr(st);
                if (out.find_first_of("abcdefghijklmnopqrstuvwxyz0123456789")
                        != std::string::npos) {
                    return out;
                }
            } else if (wp) {
                CloseHandle(wp);
                CloseHandle(rp);
            }
        }
        return "";
    }

    static std::string probe_version(const std::string& kind, const std::string& path) {
        if (kind == "src") return read_version_from_files("src", path);
        if (kind == "maaend") {
            std::string fv = read_version_from_files(kind, path);
            if (!fv.empty()) return fv;
            return probe_dll_version(kind, path);
        }
        std::string dv = probe_dll_version(kind, path);
        if (!dv.empty()) return dv;
        return read_version_from_files(kind, path);
    }

    static std::string read_version_from_files(const std::string& kind, const std::string& path) {
        // StarRailCopilot: 可选 .autohub-src-version，否则从目录/上级路径提取语义化版本号
        if (kind == "src") {
            std::string hint;
            if (util::read_file(path + "\\.autohub-src-version", hint)) {
                hint = util::trim_ascii(hint);
                if (!hint.empty()) return hint;
            }
            auto extract_from = [](const std::string& text) -> std::string {
                for (size_t i = 0; i < text.size(); ++i) {
                    if (text[i] < '0' || text[i] > '9') continue;
                    if (i > 0 && ((text[i - 1] >= '0' && text[i - 1] <= '9') || text[i - 1] == '.')) continue;
                    size_t j = i, dots = 0, digits = 0;
                    while (j < text.size()) {
                        if (text[j] >= '0' && text[j] <= '9') { ++digits; ++j; }
                        else if (text[j] == '.' && dots < 2 && j + 1 < text.size()
                                 && text[j + 1] >= '0' && text[j + 1] <= '9') { ++dots; ++j; }
                        else break;
                    }
                    if (dots == 2 && digits >= 3 && (j >= text.size() || (text[j] < '0' || text[j] > '9'))) {
                        if (j >= text.size() || text[j] != '.') return text.substr(i, j - i);
                    }
                }
                return "";
            };
            // 优先看目录基名（如 src-0.5.8 / StarRailCopilot_0.5.8_full）
            size_t slash = path.find_last_of("\\/");
            std::string base = slash == std::string::npos ? path : path.substr(slash + 1);
            std::string v = extract_from(base);
            if (!v.empty()) return v;
            std::string content;
            if (util::read_file(path + "\\resources\\app.asar", content) && content.size() > 32) {
                size_t pos = content.find("\"version\"");
                if (pos != std::string::npos && pos < 2 * 1024 * 1024) {
                    size_t q = content.find('"', pos + 10);
                    if (q != std::string::npos && q + 1 < content.size()) {
                        size_t r = content.find('"', q + 1);
                        if (r != std::string::npos && r - q - 1 < 32) return content.substr(q + 1, r - q - 1);
                    }
                }
            }
            return "";
        }
        // MaaEnd: interface.json 的 version 字段
        std::string content;
        if (kind == "maaend") {
            if (util::read_file(path + "\\interface.json", content)) {
                mj::Value v;
                if (mj::try_parse(content, v)) return v.get_str("version", "");
            }
        }
        // MAA: cache/version/summary.json 或 config 里的版本
        if (util::read_file(path + "\\cache\\version\\summary.json", content)) {
            mj::Value v;
            if (mj::try_parse(content, v)) {
                for (auto* key : { "version", "core_version", "current" }) {
                    std::string s = v.get_str(key, "");
                    if (!s.empty()) return s;
                }
            }
        }
        return "";
    }

    static bool valid_core_dir(const std::string& kind, const std::string& path) {
        if (kind == "maa") return util::file_exists(path + "\\MaaCore.dll");
        if (kind == "maaend") return util::file_exists(path + "\\maafw\\MaaFramework.dll")
                                  && util::file_exists(path + "\\interface.json");
        if (kind == "src") {
            const bool python_ok = util::file_exists(path + "\\toolkit\\python.exe")
                                || util::file_exists(path + "\\python.exe");
            return util::file_exists(path + "\\src.py")
                && util::file_exists(path + "\\module\\alas.py")
                && python_ok;
        }
        return false;
    }

    // 从 StarRailCopilot 发行名/资产名（如 StarRailCopilot 0.5.8 / StarRailCopilot_0.5.8_fullcn.7z）
    // 提取语义版本号，避免用发布日期 tag(v2026.10.31) 与包内版本(0.5.8) 直接比较。
    static std::string extract_src_version(const std::string& text) {
        for (size_t i = 0; i < text.size(); ++i) {
            if (text[i] < '0' || text[i] > '9') continue;
            if (i > 0 && ((text[i - 1] >= '0' && text[i - 1] <= '9') || text[i - 1] == '.')) continue;
            size_t j = i, dots = 0, digits = 0;
            while (j < text.size()) {
                if (text[j] >= '0' && text[j] <= '9') { ++digits; ++j; }
                else if (text[j] == '.' && dots < 2 && j + 1 < text.size()
                         && text[j + 1] >= '0' && text[j + 1] <= '9') { ++dots; ++j; }
                else break;
            }
            if (dots == 2 && digits >= 3) return text.substr(i, j - i);
        }
        return "";
    }

    // ---------------------------------------------------------------- 更新检查
    // 对齐 MAA 官方 Update 组：VersionType(stable/beta/nightly) / UpdateSource / GitHubToken
    // current: 当前版本（探测值）；current_tag: 当前核心记录的 release tag（可空）
    static UpdateInfo check_update(const std::string& kind, const std::string& current,
                                   const std::string& current_tag = "",
                                   const AppSettings* settings = nullptr) {
        UpdateInfo ui;
        ui.current = current;
        ui.current_tag = current_tag;
        std::string repo = kind == "maa"
            ? "MaaAssistantArknights/MaaAssistantArknights"
            : (kind == "maaend" ? "MaaEnd/MaaEnd" : "LmeSzinc/StarRailCopilot");
        std::string cdk = settings ? settings->mirrorchyan_cdk : "";
        std::string ver_type = settings ? settings->update_channel_for(kind) : "stable";
        std::string src_pref = settings ? settings->update_source : "auto";
        std::string gh_token = settings ? settings->github_token : "";

        std::vector<std::pair<std::string, std::string>> headers;
        if (!gh_token.empty()) headers.push_back({ "Authorization", "Bearer " + gh_token });
        headers.push_back({ "Accept", "application/vnd.github+json" });

        // stable 用 /releases/latest（GitHub 自动跳过 prerelease）；beta/nightly 用列表过滤。
        // StarRailCopilot 只有 stable 发行线（发布 tag 是日期），始终取 latest。
        std::string gh_path = "/releases/latest";
        if (kind != "src" && (ver_type == "beta" || ver_type == "nightly"))
            gh_path = "/releases?per_page=20";

        std::vector<std::pair<std::string, std::string>> sources;
        auto add_mirror = [&]() {
            if (kind == "src" || cdk.empty()) return;
            std::string rid = kind == "maa" ? "MAA" : "MaaEnd";
            std::string ch = ver_type.empty() ? "stable" : ver_type;
            sources.push_back({ "Mirror酱",
                "https://mirrorchyan.com/api/resources/" + rid + "/latest?cdk=" + cdk
                + "&os=win&arch=x64&channel=" + ch });
        };
        auto add_github = [&]() {
            sources.push_back({ "GitHub", "https://api.github.com/repos/" + repo + gh_path });
            sources.push_back({ "gh-proxy", "https://gh-proxy.com/https://api.github.com/repos/" + repo + gh_path });
            sources.push_back({ "ghfast", "https://ghfast.top/https://api.github.com/repos/" + repo + gh_path });
            sources.push_back({ "moeyy", "https://github.moeyy.xyz/https://api.github.com/repos/" + repo + gh_path });
        };
        if (src_pref == "mirrorchyan") { add_mirror(); add_github(); }
        else { add_github(); add_mirror(); }

        for (auto& [name, url] : sources) {
            std::string body = http_get(url, 20000, settings, headers);
            if (body.empty()) continue;
            mj::Value v;
            if (!mj::try_parse(body, v)) continue;
            bool is_mirror = (name == "Mirror酱");
            mj::Value rel_storage;
            mj::Value* rel = nullptr;
            if (is_mirror) {
                // {"code":0,"msg":"success","data":{"url":"...","version_name":"v2.36.0"}}
                if (v.get_int("code", -1) != 0) continue;
                auto* d = v.find("data");
                if (!d) continue;
                ui.latest = d->get_str("version_name", "");
                ui.latest_tag = ui.latest;
                ui.download_url = d->get_str("url", "");
                ui.source_name = name;
            } else {
                if (v.is_array()) {
                    for (auto& r : v.items()) {
                        std::string lower = r.get_str("tag_name", "");
                        std::transform(lower.begin(), lower.end(), lower.begin(),
                                       [](int c) { return (char)::tolower(c); });
                        bool pre = r.get_bool("prerelease", false);
                        bool is_beta = lower.find("beta") != std::string::npos;
                        bool is_nightly = lower.find("nightly") != std::string::npos
                                       || lower.find("alpha") != std::string::npos;
                        bool pick = false;
                        if (ver_type == "nightly") pick = is_nightly || pre;
                        else if (ver_type == "beta") pick = is_beta || (pre && !is_nightly);
                        else pick = !pre;
                        if (pick) { rel_storage = r; rel = &rel_storage; break; }
                    }
                    if (!rel) continue;
                } else {
                    rel_storage = v;
                    rel = &rel_storage;
                }
                ui.latest_tag = rel->get_str("tag_name", "");
                ui.latest = ui.latest_tag;
                ui.source_name = name;
                auto* assets = rel->find("assets");
                if (assets && assets->is_array()) {
                    if (kind == "src") {
                        // 官方提供 fullcn.7z（中文）与 full.7z（英文完整包）；优先 fullcn，兼容未来 zip。
                        const mj::Value* best = nullptr;
                        int best_rank = 99;
                        for (auto& a : assets->items()) {
                            std::string n = a.get_str("name", "");
                            std::string lower = n;
                            std::transform(lower.begin(), lower.end(), lower.begin(),
                                           [](int c) { return (char)::tolower(c); });
                            bool is_7z = lower.size() > 3 && lower.substr(lower.size() - 3) == ".7z";
                            bool is_zip = lower.size() > 4 && lower.substr(lower.size() - 4) == ".zip";
                            if ((!is_7z && !is_zip) || lower.find("source") != std::string::npos) continue;
                            int rank = lower.find("fullcn") != std::string::npos ? 0
                                     : (lower.find("full") != std::string::npos ? 1 : 2);
                            if (rank < best_rank) { best = &a; best_rank = rank; }
                        }
                        if (best) {
                            ui.download_url = best->get_str("browser_download_url", "");
                            ui.asset_name = best->get_str("name", "");
                            ui.asset_size = best->get_int("size", 0);
                            ui.asset_sha256 = best->get_str("digest", "");
                        }
                    } else {
                        for (auto& a : assets->items()) {
                            std::string n = a.get_str("name", "");
                            std::string lower = n;
                            std::transform(lower.begin(), lower.end(), lower.begin(),
                                           [](int c) { return (char)::tolower(c); });
                            // 注意 "x86_64" 不含 "x64" 子串，必须显式枚举；并排除 arm 包
                            bool is_arm = lower.find("aarch64") != std::string::npos
                                       || lower.find("arm64") != std::string::npos;
                            bool is_x64 = lower.find("x86_64") != std::string::npos
                                       || lower.find("x64") != std::string::npos
                                       || lower.find("amd64") != std::string::npos;
                            if (!is_arm && is_x64
                                && lower.find("win") != std::string::npos
                                && lower.size() > 4 && lower.substr(lower.size() - 4) == ".zip") {
                                ui.download_url = a.get_str("browser_download_url", "");
                                ui.asset_name = n;
                                ui.asset_size = a.get_int("size", 0);
                                ui.asset_sha256 = a.get_str("digest", "");
                                break;
                            }
                        }
                        if (ui.download_url.empty()) {
                            for (auto& a : assets->items()) {
                                std::string n = a.get_str("name", "");
                                std::string lower = n;
                                std::transform(lower.begin(), lower.end(), lower.begin(),
                                           [](int c) { return (char)::tolower(c); });
                                // 回退时同样排除 arm 包，避免在 x64 机器上拉到 aarch64 核心
                                bool is_arm = lower.find("aarch64") != std::string::npos
                                           || lower.find("arm64") != std::string::npos;
                                if (!is_arm
                                    && lower.size() > 4 && lower.substr(lower.size() - 4) == ".zip") {
                                    ui.download_url = a.get_str("browser_download_url", "");
                                    ui.asset_name = n;
                                    ui.asset_size = a.get_int("size", 0);
                                    ui.asset_sha256 = a.get_str("digest", "");
                                    break;
                                }
                            }
                        }
                    }
                }
                if (kind == "src") {
                    std::string ver = extract_src_version(rel->get_str("name", ""));
                    if (ver.empty()) ver = extract_src_version(ui.asset_name);
                    if (ver.empty()) ver = ui.latest_tag;
                    ui.latest = ver;
                }
            }
            if (ui.latest.empty()) continue;
            if (ui.download_url.empty()) continue;
            ui.ok = true;
            // 版本比较优先 tag vs tag：MaaEnd 的 release tag(v3.0.0) 与 interface.json 版本
            // (5.15.0-beta.1) 口径不同，用数字比较会永远判「有更新」。
            // StarRailCopilot 的 release tag 是日期(v2026.10.31)、包版本是 0.5.8，按包版本比较。
            if (kind == "src") {
                std::string cur = !current.empty() ? current : current_tag;
                std::string latest_v = extract_src_version(ui.latest);
                if (latest_v.empty()) latest_v = ui.latest;
                ui.has_update = cur.empty() || normalize_ver(cur) != normalize_ver(latest_v);
                ui.tag_mismatch = false;
            } else if (!current_tag.empty()) {
                ui.has_update = normalize_ver(ui.latest_tag) != normalize_ver(current_tag);
            } else {
                ui.has_update = normalize_ver(ui.latest_tag) != normalize_ver(current);
                if (ui.has_update) ui.tag_mismatch = true;
            }
            return ui;
        }
        ui.error = "所有更新源均不可达（GitHub 与镜像均无法连接）";
        return ui;
    }

    static std::string fetch_url(const std::string& url, int timeout_ms = 15000,
                                 const AppSettings* settings = nullptr,
                                 const std::vector<std::pair<std::string, std::string>>& headers = {}) {
        return http_get(url, timeout_ms, settings, headers);
    }

    struct RemoteFileInfo {
        bool ok = false;
        unsigned long status = 0;
        long long size = 0;
        std::string etag;
        std::string last_modified;
        std::string final_url;
        std::string signature() const {
            std::string url = final_url;
            const size_t q = url.find('?');
            if (q != std::string::npos) url.resize(q);
            std::string s = etag + "|" + last_modified + "|" + std::to_string(size);
            if (etag.empty() && last_modified.empty()) s += "|" + url;
            return s;
        }
    };

    // 只读取重定向后的响应头，用于检测官方游戏包是否变化（不下载正文）。
    static RemoteFileInfo probe_remote_file(const std::string& url, int timeout_ms = 10000,
                                            const AppSettings* settings = nullptr) {
        RemoteFileInfo info;
        std::wstring host, path;
        INTERNET_PORT port;
        bool https = true;
        parse_url(url, host, path, port, https);
        HINTERNET session = open_session(timeout_ms, settings);
        if (!session) return info;
        HINTERNET conn = WinHttpConnect(session, host.c_str(), port, 0);
        if (!conn) { WinHttpCloseHandle(session); return info; }
        HINTERNET req = WinHttpOpenRequest(conn, L"GET", path.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           https ? WINHTTP_FLAG_SECURE : 0);
        if (!req) { WinHttpCloseHandle(conn); WinHttpCloseHandle(session); return info; }
        DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
        WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
        const wchar_t* range = L"Range: bytes=0-0\r\n";
        const bool sent = WinHttpSendRequest(req, range, (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                          WinHttpReceiveResponse(req, nullptr);
        if (!sent) { WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session); return info; }
        DWORD code = 0, csz = sizeof(code);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &code, &csz, WINHTTP_NO_HEADER_INDEX);
        info.status = code;
        auto query_text = [&](DWORD flag) -> std::string {
            DWORD sz = 0;
            WinHttpQueryHeaders(req, flag, WINHTTP_HEADER_NAME_BY_INDEX,
                                WINHTTP_NO_OUTPUT_BUFFER, &sz, WINHTTP_NO_HEADER_INDEX);
            if (sz < 2) return {};
            std::vector<wchar_t> buf(sz / sizeof(wchar_t) + 2, L'\0');
            if (!WinHttpQueryHeaders(req, flag, WINHTTP_HEADER_NAME_BY_INDEX,
                                     buf.data(), &sz, WINHTTP_NO_HEADER_INDEX)) return {};
            size_t len = wcslen(buf.data());
            return util::wide_to_utf8(std::wstring(buf.data(), len));
        };
        info.etag = query_text(WINHTTP_QUERY_ETAG);
        info.last_modified = query_text(WINHTTP_QUERY_LAST_MODIFIED);
        const std::string cr = query_text(WINHTTP_QUERY_CONTENT_RANGE);
        const size_t slash = cr.rfind('/');
        if (slash != std::string::npos && slash + 1 < cr.size()) {
            try { info.size = std::stoll(cr.substr(slash + 1)); } catch (...) { info.size = 0; }
        }
        if (info.size <= 0) {
            DWORD len = 0, lsz = sizeof(len);
            if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &len, &lsz, WINHTTP_NO_HEADER_INDEX))
                info.size = len;
        }
        DWORD usz = 0;
        WinHttpQueryOption(req, WINHTTP_OPTION_URL, WINHTTP_NO_OUTPUT_BUFFER, &usz);
        if (usz >= sizeof(wchar_t)) {
            std::vector<wchar_t> ubuf(usz / sizeof(wchar_t) + 2, L'\0');
            DWORD got = usz;
            if (WinHttpQueryOption(req, WINHTTP_OPTION_URL, ubuf.data(), &got))
                info.final_url = util::wide_to_utf8(std::wstring(ubuf.data()));
        }
        info.ok = code >= 200 && code < 300 &&
                  (!info.etag.empty() || !info.last_modified.empty() || !info.final_url.empty());
        WinHttpCloseHandle(req);
        WinHttpCloseHandle(conn);
        WinHttpCloseHandle(session);
        return info;
    }

    // POST JSON：返回 true 表示请求完成并收到响应（任意状态码；与官方评价接口一致），false 表示网络异常。
    static bool post_json(const std::string& url, const std::string& body, std::string& response,
                          int timeout_ms = 15000, const AppSettings* settings = nullptr,
                          const std::vector<std::pair<std::string, std::string>>& headers = {}) {
        return http_post_impl(url, body, response, timeout_ms, settings, headers);
    }

    static bool download_file(const std::string& url, const std::string& dest,
                              std::atomic<int>* progress = nullptr,
                              const AppSettings* settings = nullptr, const std::atomic<bool>* cancel = nullptr) {
        return http_download(url, dest, progress, settings, cancel);
    }

    // StarRailCopilot 官方完整包（full/fullcn.7z）只带 bootstrap、工具链与 .git 对象库，
    // 解包后需用包内自带 Git 执行一次离线 reset --hard，把任务代码（src.py/module 等）检出到工作区。
    static bool materialize_src_tree(const std::string& root) {
        std::vector<std::string> queue{ root };
        for (int depth = 0; depth < 4 && !queue.empty(); ++depth) {
            std::vector<std::string> next;
            for (auto& d : queue) {
                const std::string git = d + "\\toolkit\\Git\\bin\\git.exe";
                if (util::file_exists(git) && util::dir_exists(d + "\\.git")) {
                    std::string out, err;
                    const std::wstring cmd = L"\"" + util::utf8_to_wide(git) + L"\" -C \"" +
                                             util::utf8_to_wide(d) + L"\" reset --hard";
                    (void)util::run_capture(cmd, out, 180000, &err);
                    return valid_core_dir("src", d);
                }
                WIN32_FIND_DATAW fd;
                HANDLE h = FindFirstFileW(util::utf8_to_wide(d + "\\*").c_str(), &fd);
                if (h == INVALID_HANDLE_VALUE) continue;
                do {
                    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                    std::wstring name = fd.cFileName;
                    if (name == L"." || name == L"..") continue;
                    next.push_back(d + "\\" + util::wide_to_utf8(name));
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
            queue = next;
        }
        return false;
    }

    static bool extract_zip(const std::string& zip_path, const std::string& out_dir,
                            DWORD timeout_ms = 600000) {
        util::ensure_dir(out_dir);
        const auto wd = util::utf8_to_wide(util::runtime_dir());
        const auto temp = util::utf8_to_wide(util::runtime_temp_dir());
        auto env = util::make_env_block(L"", temp);
        if (wd.empty() || temp.empty() || env.empty()) return false;
        std::string lower = zip_path;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return (char)::tolower(c); });
        const bool is_7z = lower.size() >= 3 && lower.compare(lower.size() - 3, 3, ".7z") == 0;
        std::wstring extractor = L"tar.exe";
        if (is_7z) {
            // SRC 官方发行包是 .7z；Windows 11 自带 System32\tar.exe（bsdtar/libarchive）可解。
            wchar_t win_dir[MAX_PATH] = { 0 };
            const UINT n = GetWindowsDirectoryW(win_dir, MAX_PATH);
            if (!n || n >= MAX_PATH) return false;
            extractor = std::wstring(win_dir) + L"\\System32\\tar.exe";
            if (!util::file_exists(util::wide_to_utf8(extractor))) return false;
        }
        std::wstring cmd = L"\"" + extractor + L"\" -xf \"" + util::utf8_to_wide(util::absolute_path(zip_path))
                           + L"\" -C \"" + util::utf8_to_wide(util::absolute_path(out_dir)) + L"\"";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        std::vector<wchar_t> cmdv(cmd.begin(), cmd.end());
        cmdv.push_back(L'\0');
        if (!CreateProcessW(nullptr, cmdv.data(), nullptr, nullptr, FALSE,
                            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, env.data(),
                            wd.c_str(), &si, &pi)) {
            return false;
        }
        DWORD wr = WaitForSingleObject(pi.hProcess, timeout_ms);
        DWORD ec = 1;
        if (wr == WAIT_TIMEOUT) {
            TerminateProcess(pi.hProcess, 1);
        } else {
            GetExitCodeProcess(pi.hProcess, &ec);
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return wr == WAIT_OBJECT_0 && ec == 0;
    }

    // ---------------------------------------------------------------- 拉取核心
    // 下载 zip → 校验 sha256 → tar 解包 → 定位程序目录 → 登记为新核心（可设为默认）
    // progress: 0~100；返回核心 id（失败返回空）
    // installed_version: 输出探测到的版本
    // already_latest: 输出「同版本已存在，直接复用」标记（不重复下载占盘）
    static std::string pull_core(const std::string& kind, const std::string& url,
                                 const std::string& display_name,
                                 std::atomic<int>* progress = nullptr,
                                 std::string* stage = nullptr,
                                 const AppSettings* settings = nullptr,
                                 const std::string& release_tag = "",
                                 bool set_default = false,
                                 const std::string& expected_sha256 = "",
                                 std::string* installed_version = nullptr,
                                 bool* already_latest = nullptr,
                                 std::mutex* stage_mtx = nullptr,
                                 const std::string& version_hint = "") {
        auto set_stage = [&](const std::string& s) {
            if (!stage) return;
            if (stage_mtx) {
                std::lock_guard<std::mutex> lk(*stage_mtx);
                *stage = s;
            } else {
                *stage = s;
            }
        };
        set_stage("下载核心");

        std::string tmp = default_cores_root() + "\\.tmp";
        remove_tree(tmp);
        util::ensure_dir(tmp);
        std::string zip = tmp + "\\core.zip";
        // r24：下载中断/哈希失败/tar 失败/找不到核心目录/移入失败等所有提前 return
        // 都会把 GB 级垃圾永久留在 .tmp——作用域守卫兜底，成功路径置 tmp_clean.keep。
        struct TmpClean {
            bool keep = false;
            std::string p;
            ~TmpClean() {
                if (!keep && GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES)
                    remove_tree(p);
            }
        } tmp_clean{ false, tmp };
        if (!http_download(url, zip, progress, settings)) {
            set_stage("下载失败");
            return "";
        }
        // 完整性校验：上游给了 sha256 才校验（GitHub release asset digest）
        if (!expected_sha256.empty()) {
            set_stage("校验哈希");
            std::string want = expected_sha256;
            if (want.rfind("sha256:", 0) == 0) want = want.substr(7);
            std::transform(want.begin(), want.end(), want.begin(), ::tolower);
            std::string got = sha256_file(zip);
            if (got.empty() || got != want) {
                set_stage(got.empty() ? "哈希计算失败" : "哈希校验失败");
                return "";
            }
        }
        set_stage("解压中");
        std::string out_dir = tmp + "\\extract";
        if (!extract_zip(zip, out_dir, kind == "src" ? 900000 : 300000)) {
            set_stage("解压失败");
            return "";
        }

        set_stage("校验中");
        if (kind == "src") {
            set_stage("初始化核心工作区");
            materialize_src_tree(out_dir);
            set_stage("校验中");
        }
        // 在解包目录中查找核心目录（可能在子目录里）
        std::string core_dir = find_core_dir(kind, out_dir);
        if (core_dir.empty()) {
            set_stage("包内未找到核心目录");
            return "";
        }

        // 移入 AutoHub 内部 cores 目录：<cores_root>\<kind>-<version>
        CoreManager self(dir_of_state(), default_cores_root());
        std::string version = probe_version(kind, core_dir);
        // SRC 官方包内目录名固定为 StarRailCopilot，不含版本号；版本由调用方从 release 名称提供。
        if (kind == "src" && !version_hint.empty()) version = version_hint;
        if (installed_version) *installed_version = version;

        // 同版本 / 同 tag 已登记 → 直接复用（不重复占盘）
        std::string reuse_id;
        {
            std::lock_guard<std::mutex> lk(self.mtx_);
            auto it = std::find_if(self.cores_.begin(), self.cores_.end(), [&](const CoreInfo& x) {
                if (x.kind != kind) return false;
                return (!release_tag.empty() && x.release_tag == release_tag)
                    || (!version.empty() && x.version == version);
            });
            if (it != self.cores_.end()) reuse_id = it->id;
        }
        if (!reuse_id.empty()) {
            // 回填 release_tag：MaaEnd 的 release tag(v3.0.0) 与包内 interface.json
            // 版本(5.15.0-beta.1) 口径不同，只有记下 tag 才能做 tag-vs-tag 比较，
            // 否则每次检查都会误报「有更新」。
            if (!release_tag.empty()) {
                {
                    std::lock_guard<std::mutex> lk(self.mtx_);
                    auto it = std::find_if(self.cores_.begin(), self.cores_.end(), [&](const CoreInfo& x) {
                        return x.id == reuse_id;
                    });
                    if (it != self.cores_.end()) it->release_tag = release_tag;
                }
                self.save();
            }
            if (set_default) self.set_default(reuse_id);
            if (already_latest) *already_latest = true;
            if (progress) *progress = 100;
            set_stage("已是最新（复用现有核心）");
            remove_tree(default_cores_root() + "\\.tmp");
            tmp_clean.keep = true;   // 已清理，守卫不再重复动手
            return reuse_id;
        }

        std::string dest = self.cores_root_ + "\\" + kind + "-"
                           + (version.empty() ? "unknown" : version);
        {
            std::lock_guard<std::mutex> lk(self.mtx_);
            if (std::any_of(self.cores_.begin(), self.cores_.end(), [&](const CoreInfo& x) { return x.path == dest; })) {
                dest = self.cores_root_ + "\\" + kind + "-"
                       + (version.empty() ? "unknown" : version) + "-" + util::random_hex(4);
            }
        }
        // 先清理可能残留的同名目标
        remove_tree(dest);
        // MoveFileEx 支持跨卷（MOVEFILE_COPY_ALLOWED）
        if (!MoveFileExW(util::utf8_to_wide(core_dir).c_str(),
                         util::utf8_to_wide(dest).c_str(),
                         MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH)) {
            set_stage("移入核心目录失败");
            return "";
        }
        CoreInfo c;
        c.id = "core-" + util::random_hex(8);
        c.kind = kind;
        c.path = dest;
        c.name = display_name.empty()
            ? (kind == "maa" ? std::string("MAA Core")
               : (kind == "maaend" ? std::string("MaaEnd Core") : std::string("StarRailCopilot")))
            : display_name;
        c.source = "download";
        c.release_tag = release_tag;
        c.created_at = util::now_sec();
        c.version = version;
        c.core_ver = kind == "src" ? version : probe_dll_version(kind, dest);
        if (kind == "src" && !version.empty())
            util::write_file(dest + "\\.autohub-src-version", version);
        {
            std::lock_guard<std::mutex> lk(self.mtx_);
            self.cores_.push_back(c);
        }
        self.save();
        if (set_default) self.set_default(c.id);
        self.dedup_and_enrich();
        if (progress) *progress = 100;
        set_stage("完成");
        // 清掉 .tmp（zip + 解包副本，通常 >1GB），避免白占磁盘
        remove_tree(default_cores_root() + "\\.tmp");
        tmp_clean.keep = true;   // 已清理，守卫不再重复动手
        return c.id;
    }


    // ---------------------------------------------------------------- 工具
    // 文件 SHA-256（小写 hex）；失败返回空串
    static std::string sha256_file(const std::string& path) {
        // 诊断开关：设置 AUTOHUB_DEBUG_SHA=1 时把每一步的失败原因打到 stderr
        const bool dbg = getenv("AUTOHUB_DEBUG_SHA") != nullptr;
        // 刚下载完的大包常被杀软/索引器短暂占用，open 失败要重试而不是直接判失败
        HANDLE f = INVALID_HANDLE_VALUE;
        DWORD last_err = 0;
        for (int i = 0; i < 8; ++i) {
            f = CreateFileW(util::utf8_to_wide(path).c_str(), GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (f != INVALID_HANDLE_VALUE) break;
            last_err = GetLastError();
            Sleep(250);
        }
        if (f == INVALID_HANDLE_VALUE) {
            if (dbg) fprintf(stderr, "[sha] open failed err=%lu path=%s\n",
                             last_err, path.c_str());
            return "";
        }
        BCRYPT_ALG_HANDLE alg = nullptr;
        NTSTATUS st = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
        if (st != 0) {
            if (dbg) fprintf(stderr, "[sha] open alg failed st=0x%08lx\n", (unsigned long)st);
            CloseHandle(f);
            return "";
        }
        DWORD hash_len = 0, cb = 0;
        BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, (PUCHAR)&hash_len, sizeof(hash_len), &cb, 0);
        BCRYPT_HASH_HANDLE h = nullptr;
        st = BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0);
        if (st != 0) {
            if (dbg) fprintf(stderr, "[sha] create hash failed st=0x%08lx\n", (unsigned long)st);
            BCryptCloseAlgorithmProvider(alg, 0);
            CloseHandle(f);
            return "";
        }
        {
            std::vector<BYTE> buf(1 << 20);
            DWORD n = 0;
            while (ReadFile(f, buf.data(), (DWORD)buf.size(), &n, nullptr) && n > 0)
                BCryptHashData(h, buf.data(), n, 0);
            std::vector<BYTE> digest(hash_len ? hash_len : 32);
            st = BCryptFinishHash(h, digest.data(), (ULONG)digest.size(), 0);
            if (st == 0) {
                std::string out;
                char hex[4];
                for (BYTE b : digest) {
                    sprintf_s(hex, "%02x", b);
                    out += hex;
                }
                BCryptDestroyHash(h);
                BCryptCloseAlgorithmProvider(alg, 0);
                CloseHandle(f);
                return out;
            }
            if (dbg) fprintf(stderr, "[sha] finish failed st=0x%08lx\n", (unsigned long)st);
            BCryptDestroyHash(h);
        }
        BCryptCloseAlgorithmProvider(alg, 0);
        CloseHandle(f);
        return "";
    }

    static std::string normalize_ver(const std::string& v) {
        std::string out;
        for (char ch : v) {
            if ((ch >= '0' && ch <= '9') || ch == '.') out += ch;
        }
        while (!out.empty() && out.back() == '.') out.pop_back();
        return out;
    }

private:
    static std::string dir_of_state() {
        return util::data_sub("state");
    }

    static std::string find_core_dir(const std::string& kind, const std::string& root) {
        // BFS 找包含核心标志文件的目录（最多 3 层）
        std::vector<std::string> queue{ root };
        for (int depth = 0; depth < 4 && !queue.empty(); ++depth) {
            std::vector<std::string> next;
            for (auto& d : queue) {
                if (valid_core_dir(kind, d)) return d;
                WIN32_FIND_DATAW fd;
                HANDLE h = FindFirstFileW(util::utf8_to_wide(d + "\\*").c_str(), &fd);
                if (h == INVALID_HANDLE_VALUE) continue;
                do {
                    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                    std::wstring name = fd.cFileName;
                    if (name == L"." || name == L"..") continue;
                    next.push_back(d + "\\" + util::wide_to_utf8(name));
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
            queue = next;
        }
        return "";
    }

    // 返回 false 代表登记表本身丢了（文件缺失/损坏），需要按磁盘重建
    bool load() {
        std::string content;
        if (!util::read_file(dir_ + "\\cores.json", content)) return false;
        mj::Value v;
        if (!mj::try_parse(content, v)) return false;
        bool healed = false;
        if (auto* arr = v.find("cores"); arr && arr->is_array()) {
            for (auto& c : arr->items()) {
                CoreInfo ci = CoreInfo::from_json(c);
                if (ci.name != c.get_str("name", "")) healed = true;
                // Only heal the specific prefix used by our old install layout.
                // Do not touch external imports or a still usable legacy path.
                const auto old_root = util::utf8_to_wide(util::exe_dir() + "\\cores\\");
                auto old_path = util::utf8_to_wide(ci.path);
                std::replace(old_path.begin(), old_path.end(), L'/', L'\\');
                if (old_path.size() > old_root.size() &&
                    _wcsnicmp(old_path.c_str(), old_root.c_str(), old_root.size()) == 0 &&
                    !valid_core_dir(ci.kind, ci.path)) {
                    const auto suffix = old_path.substr(old_root.size());
                    const auto new_root = util::utf8_to_wide(cores_root_ + "\\");
                    const auto candidate = util::absolute_path(util::wide_to_utf8(new_root + suffix));
                    const auto wide_candidate = util::utf8_to_wide(candidate);
                    if (wide_candidate.size() > new_root.size() &&
                        _wcsnicmp(wide_candidate.c_str(), new_root.c_str(), new_root.size()) == 0 &&
                        valid_core_dir(ci.kind, candidate)) {
                        ci.path = candidate;
                        healed = true;
                    }
                }
                cores_.push_back(std::move(ci));
            }
        }
        if (healed) save();
        return true;
    }

    // cores 目录里的文件是主体，登记表只是索引；丢了索引不该让已下载的核心变成孤儿。
    // 只在 cores.json 读不出来时调用：文件存在但登记为空代表用户主动删除，尊重它。
    void rebuild_from_cores_dir() {
        std::vector<std::string> names;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(util::utf8_to_wide(cores_root_ + "\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            names.push_back(util::wide_to_utf8(name));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        std::sort(names.begin(), names.end());
        for (auto& name : names) {
            // 目录名固定是 <kind>-<version>；先判 maaend，"maa-" 前缀才不会抢走它
            std::string kind;
            for (const char* k : { "maaend", "maa", "src" }) {
                size_t n = strlen(k);
                if (name.size() > n + 1 && name.compare(0, n, k) == 0 && name[n] == '-') {
                    kind = k;
                    break;
                }
            }
            if (kind.empty()) continue;
            std::string path = cores_root_ + "\\" + name;
            if (!valid_core_dir(kind, path)) continue;
            CoreInfo c;
            c.id = "core-" + util::random_hex(8);
            c.kind = kind;
            c.path = path;
            c.version = probe_version(kind, path);
            c.name = std::string(kind == "maa" ? "MAA 核心" : (kind == "maaend" ? "MaaEnd 核心" : "StarRailCopilot"))
                   + (c.version.empty() ? "" : " " + c.version);
            c.source = "import";
            c.created_at = util::now_sec();
            bool has_same_kind = std::any_of(cores_.begin(), cores_.end(), [&](const CoreInfo& x) {
                return x.kind == kind;
            });
            c.is_default = !has_same_kind;
            if (kind == "src" && c.core_ver.empty()) c.core_ver = c.version;
            cores_.push_back(c);
        }
        if (!cores_.empty()) save();
    }

    void save() {
        mj::Value v = mj::Value::object();
        mj::Value arr = mj::Value::array();
        for (auto& c : cores_) arr.push(c.to_json());
        v.set("cores", std::move(arr));
        v.set("updated_at", util::now_sec());
        util::write_file(dir_ + "\\cores.json", mj::Value::dump_pretty(v));
    }

    // ---------------------------------------------------------------- HTTP
    // URL 拆分（scheme / host:port / path）。原先 http_get 与 http_download 各自内联了
    // 逐字节相同的 13 行块，合并到此处（r7）。原块的 `slash == std::wstring::npos`
    // 笔误已在 r13 规范化为 `std::string::npos`：两者同为 (size_t)-1、`slash` 是 size_t，
    // 可证等价，并用 parse_url_diff（19 URL 含空主机/无协议/端口越界等边界）差分确认。
    static void parse_url(const std::string& url, std::wstring& host, std::wstring& path,
                          INTERNET_PORT& port, bool& https) {
        port = INTERNET_DEFAULT_HTTPS_PORT;
        https = true;
        std::string u = url;
        if (u.rfind("https://", 0) == 0) u = u.substr(8);
        else if (u.rfind("http://", 0) == 0) { u = u.substr(7); https = false; port = INTERNET_DEFAULT_HTTP_PORT; }
        size_t slash = u.find('/');
        std::string hostpart = slash == std::string::npos ? u : u.substr(0, slash);
        path = util::utf8_to_wide(slash == std::string::npos ? "/" : u.substr(slash));
        size_t colon = hostpart.find(':');
        if (colon != std::string::npos) {
            host = util::utf8_to_wide(hostpart.substr(0, colon));
            port = (INTERNET_PORT)atoi(hostpart.substr(colon + 1).c_str());
        } else {
            host = util::utf8_to_wide(hostpart);
        }
    }

    // 按设置打开 WinHTTP 会话：none=自动探测；http/socks5=命名代理
    static HINTERNET open_session(int timeout_ms, const AppSettings* settings) {
        std::wstring proxy, bypass;
        DWORD access = WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
        if (settings && settings->proxy_mode != "none"
            && !settings->proxy_host.empty() && settings->proxy_port > 0) {
            proxy = settings->winhttp_proxy();
            bypass = settings->winhttp_bypass();
            access = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
        }
        HINTERNET session = WinHttpOpen(L"AutoHub/1.0", access,
                                        proxy.empty() ? WINHTTP_NO_PROXY_NAME : proxy.c_str(),
                                        bypass.empty() ? WINHTTP_NO_PROXY_BYPASS : bypass.c_str(),
                                        0);
        if (!session) return nullptr;
        WinHttpSetTimeouts(session, timeout_ms, timeout_ms, timeout_ms, timeout_ms);
        // 代理认证（如有）
        if (settings && !settings->proxy_user.empty()) {
            std::wstring u = util::utf8_to_wide(settings->proxy_user);
            std::wstring p = util::utf8_to_wide(settings->proxy_pass);
            WinHttpSetOption(session, WINHTTP_OPTION_PROXY_USERNAME,
                             (LPVOID)u.c_str(), (DWORD)(u.size() + 1) * 2);
            WinHttpSetOption(session, WINHTTP_OPTION_PROXY_PASSWORD,
                             (LPVOID)p.c_str(), (DWORD)(p.size() + 1) * 2);
        }
        return session;
    }
    static std::string http_get(const std::string& url, int timeout_ms,
                                const AppSettings* settings = nullptr,
                                const std::vector<std::pair<std::string, std::string>>& headers = {}) {
        std::wstring host, path;
        INTERNET_PORT port;
        bool https;
        parse_url(url, host, path, port, https);
        HINTERNET session = open_session(timeout_ms, settings);
        if (!session) return "";
        HINTERNET conn = WinHttpConnect(session, host.c_str(), port, 0);
        if (!conn) { WinHttpCloseHandle(session); return ""; }
        HINTERNET req = WinHttpOpenRequest(conn, L"GET", path.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           https ? WINHTTP_FLAG_SECURE : 0);
        if (!req) { WinHttpCloseHandle(conn); WinHttpCloseHandle(session); return ""; }
        DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
        WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
        std::wstring header_block;
        for (auto& [hk, hv] : headers)
            header_block += util::utf8_to_wide(hk) + L": " + util::utf8_to_wide(hv) + L"\r\n";
        if (!WinHttpSendRequest(req,
                                header_block.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : header_block.c_str(),
                                header_block.empty() ? 0 : (DWORD)-1L,
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
            WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
            return "";
        }
        if (!WinHttpReceiveResponse(req, nullptr)) {
            WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
            return "";
        }
        // 状态码
        DWORD code = 0, sz = sizeof(code);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX);
        if (code != 200) {
            WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
            return "";
        }
        std::string out;
        char buf[16384];
        DWORD n = 0;
        while (WinHttpReadData(req, buf, sizeof(buf), &n) && n > 0) out.append(buf, n);
        WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
        return out;
    }

    static bool http_post_impl(const std::string& url, const std::string& body, std::string& response,
                               int timeout_ms, const AppSettings* settings,
                               const std::vector<std::pair<std::string, std::string>>& headers) {
        response.clear();
        std::wstring host, path;
        INTERNET_PORT port;
        bool https;
        parse_url(url, host, path, port, https);
        HINTERNET session = open_session(timeout_ms, settings);
        if (!session) return false;
        HINTERNET conn = WinHttpConnect(session, host.c_str(), port, 0);
        if (!conn) { WinHttpCloseHandle(session); return false; }
        HINTERNET req = WinHttpOpenRequest(conn, L"POST", path.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           https ? WINHTTP_FLAG_SECURE : 0);
        if (!req) { WinHttpCloseHandle(conn); WinHttpCloseHandle(session); return false; }
        DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
        WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
        std::wstring header_block;
        bool has_ct = false, has_accept = false;
        for (auto& [hk, hv] : headers) {
            std::string low = hk;
            for (char& ch : low) if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
            if (low == "content-type") has_ct = true;
            if (low == "accept") has_accept = true;
            header_block += util::utf8_to_wide(hk) + L": " + util::utf8_to_wide(hv) + L"\r\n";
        }
        if (!has_ct) header_block += L"Content-Type: application/json\r\n";
        if (!has_accept) header_block += L"Accept: application/json\r\n";
        if (!WinHttpSendRequest(req, header_block.c_str(), (DWORD)-1L,
                                (LPVOID)body.data(), (DWORD)body.size(),
                                (DWORD)body.size(), 0)) {
            WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
            return false;
        }
        if (!WinHttpReceiveResponse(req, nullptr)) {
            WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
            return false;
        }
        char buf[16384];
        DWORD n = 0;
        while (WinHttpReadData(req, buf, sizeof(buf), &n) && n > 0) response.append(buf, n);
        WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
        return true;
    }

    static bool http_download(const std::string& url, const std::string& dest,
                              std::atomic<int>* progress,
                              const AppSettings* settings = nullptr, const std::atomic<bool>* cancel = nullptr) {
        std::wstring host, path;
        INTERNET_PORT port;
        bool https;
        parse_url(url, host, path, port, https);
        HINTERNET session = open_session(120000, settings);
        if (!session) return false;
        // 下载用更短的超时：资产 CDN 不可达时要在半分钟内失败，而不是把后台线程
        // 永久挂住（ENG01 上实测 objects.githubusercontent.com 不通，旧代码会挂死）
        WinHttpSetTimeouts(session, 10000, 20000, 30000, 30000);
        HINTERNET conn = WinHttpConnect(session, host.c_str(), port, 0);
        if (!conn) { WinHttpCloseHandle(session); return false; }
        HINTERNET req = WinHttpOpenRequest(conn, L"GET", path.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           https ? WINHTTP_FLAG_SECURE : 0);
        if (!req) { WinHttpCloseHandle(conn); WinHttpCloseHandle(session); return false; }
        DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
        WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
        if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
            || !WinHttpReceiveResponse(req, nullptr)) {
            WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
            return false;
        }
        DWORD code = 0, sz = sizeof(code);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX);
        if (code != 200) {
            WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
            return false;
        }
        uint64_t total = 0;
        wchar_t lenbuf[64];
        DWORD lensz = sizeof(lenbuf);
        if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                                lenbuf, &lensz, WINHTTP_NO_HEADER_INDEX)) {
            total = _wtoi64(lenbuf);
        }
        HANDLE f = CreateFileW(util::utf8_to_wide(dest).c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) {
            WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
            return false;
        }
        uint64_t got = 0;
        char buf[16384];
        DWORD n = 0;
        bool complete = false;
        while (!(cancel && cancel->load()) && WinHttpReadData(req, buf, sizeof(buf), &n)) {
            if (n == 0) { complete = true; break; }
            DWORD w = 0;
            if (!WriteFile(f, buf, n, &w, nullptr) || w != n) break;
            got += w;
            if (progress && total) *progress = (int)(got * 100 / total);
        }
        CloseHandle(f);
        WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
        if (progress) *progress = 100;
        return complete && got > 0 && (total == 0 || got == total);
    }

    std::string dir_;
    std::string cores_root_;
    mutable std::mutex mtx_;
    std::vector<CoreInfo> cores_;
};

} // namespace hub
