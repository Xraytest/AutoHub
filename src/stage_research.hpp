// AutoHub PRTS Wiki 数据获取与 LLM 关卡解法研究
// 数据源：PRTS Wiki（通过 r.jina.ai 读取，绕过站点的反爬 JS 挑战；本地缓存）
#pragma once
#include <windows.h>
#include <winhttp.h>
#include <string>
#include <vector>
#include <set>
#include <algorithm>
#include "util.hpp"
#include "json.hpp"
#include "settings.hpp"
#include "planner.hpp"

namespace hub {
namespace stage_research {

inline std::string url_encode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
            || c == '-' || c == '_' || c == '.' || c == '~') {
            out += (char)c;
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

inline std::string hash_key(const std::string& s) {
    // FNV-1a 64bit，避免路径使用中文
    unsigned long long h = 1469598103934665603ULL;
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ULL; }
    char buf[32];
    snprintf(buf, sizeof(buf), "%016llx", h);
    return std::string(buf);
}

inline std::string sr_http_get(const std::string& url, const AppSettings& st, int timeout_ms,
                               std::string* err = nullptr) {
    auto fail = [&](const std::string& m) -> std::string {
        if (err) *err = m;
        return {};
    };
    std::string u = url;
    bool https = true;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
    if (u.rfind("https://", 0) == 0) u = u.substr(8);
    else if (u.rfind("http://", 0) == 0) { u = u.substr(7); https = false; port = INTERNET_DEFAULT_HTTP_PORT; }
    size_t slash = u.find('/');
    std::string hostpart = slash == std::string::npos ? u : u.substr(0, slash);
    std::string path = slash == std::string::npos ? "/" : u.substr(slash);
    size_t colon = hostpart.find(':');
    if (colon != std::string::npos) port = (INTERNET_PORT)atoi(hostpart.substr(colon + 1).c_str());
    std::wstring host = util::utf8_to_wide(colon == std::string::npos ? hostpart : hostpart.substr(0, colon));
    std::wstring wpath = util::utf8_to_wide(path);

    std::wstring proxy, bypass;
    DWORD access = WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
    if (st.proxy_mode != "none" && !st.proxy_host.empty() && st.proxy_port > 0) {
        proxy = st.winhttp_proxy();
        bypass = st.winhttp_bypass();
        access = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
    }
    HINTERNET session = WinHttpOpen(L"AutoHub/1.0", access,
                                    proxy.empty() ? WINHTTP_NO_PROXY_NAME : proxy.c_str(),
                                    bypass.empty() ? WINHTTP_NO_PROXY_BYPASS : bypass.c_str(), 0);
    if (!session) return fail("WinHttpOpen failed");
    WinHttpSetTimeouts(session, timeout_ms, timeout_ms, timeout_ms, timeout_ms);
    if (!st.proxy_user.empty()) {
        std::wstring pu = util::utf8_to_wide(st.proxy_user);
        std::wstring pp = util::utf8_to_wide(st.proxy_pass);
        WinHttpSetOption(session, WINHTTP_OPTION_PROXY_USERNAME, (LPVOID)pu.c_str(), (DWORD)(pu.size() + 1) * 2);
        WinHttpSetOption(session, WINHTTP_OPTION_PROXY_PASSWORD, (LPVOID)pp.c_str(), (DWORD)(pp.size() + 1) * 2);
    }
    HINTERNET conn = WinHttpConnect(session, host.c_str(), port, 0);
    if (!conn) { WinHttpCloseHandle(session); return fail("WinHttpConnect failed"); }
    HINTERNET req = WinHttpOpenRequest(conn, L"GET", wpath.c_str(), nullptr, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0);
    if (!req) { WinHttpCloseHandle(conn); WinHttpCloseHandle(session); return fail("WinHttpOpenRequest failed"); }
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
    if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0)
        || !WinHttpReceiveResponse(req, nullptr)) {
        std::string e = "request failed err=" + std::to_string(GetLastError());
        WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
        return fail(e);
    }
    DWORD status = 0, sz = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
    std::string resp;
    char buf[16384];
    DWORD n = 0;
    while (WinHttpReadData(req, buf, sizeof(buf), &n) && n > 0) resp.append(buf, n);
    WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(session);
    if (status && (status < 200 || status >= 300)) return fail("HTTP " + std::to_string(status));
    return resp;
}

// 读 PRTS Wiki 页面（经 r.jina.ai 转 markdown）；带本地缓存，抓取失败时回退缓存
inline std::string fetch_prts(const std::string& title, const AppSettings& st, bool refresh = false,
                              std::string* err = nullptr) {
    std::string cache_dir = util::data_sub("prts-cache");
    util::ensure_dir(cache_dir);
    std::string cp = cache_dir + "\\" + hash_key(title) + ".md";
    if (!refresh && util::file_exists(cp)) {
        std::string out;
        if (util::read_file(cp, out) && out.size() > 200) return out;
    }
    std::string e1, e2;
    std::string url = "https://r.jina.ai/https://prts.wiki/w/" + url_encode(title);
    std::string body = sr_http_get(url, st, 60000, &e1);
    if (body.size() < 200) {
        std::string direct = "https://prts.wiki/w/" + url_encode(title);
        std::string b2 = sr_http_get(direct, st, 30000, &e2);
        if (b2.size() > body.size()) body = b2;
    }
    if (body.size() >= 200) {
        util::write_file(cp, body);
        return body;
    }
    if (util::file_exists(cp)) {
        std::string out;
        if (util::read_file(cp, out) && out.size() > 200) return out;
    }
    if (err) *err = e1.empty() ? (e2.empty() ? "PRTS fetch failed" : e2) : e1;
    return {};
}

// 去掉 markdown 图片与链接，保留可读文本
inline std::string strip_md(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '!' && i + 1 < s.size() && s[i + 1] == '[') {
            size_t rb = s.find("](", i + 2);
            if (rb != std::string::npos) {
                size_t rp = s.find(')', rb + 2);
                if (rp != std::string::npos) { i = rp + 1; continue; }
            }
        }
        if (s[i] == '[') {
            size_t rb = s.find("](", i + 1);
            if (rb != std::string::npos) {
                std::string txt = s.substr(i + 1, rb - (i + 1));
                if (txt.size() < 120 && txt.find('\n') == std::string::npos) {
                    size_t rp = s.find(')', rb + 2);
                    if (rp != std::string::npos) { out += txt; i = rp + 1; continue; }
                }
            }
        }
        out += s[i++];
    }
    // 压缩多余空白行
    std::string clean;
    clean.reserve(out.size());
    int nl = 0;
    for (char c : out) {
        if (c == '\r') continue;
        if (c == '\n') { ++nl; if (nl > 2) continue; }
        else if (c != ' ' && c != '\t') nl = 0;
        clean += c;
    }
    return clean;
}

inline std::string md_section(const std::string& md, const std::string& head) {
    size_t p = md.find(head + "\n");
    if (p == std::string::npos) p = md.find(head);
    if (p == std::string::npos) return {};
    size_t q = md.find("\n## ", p + head.size());
    size_t q3 = md.find("\n### ", p + head.size());
    if (q3 != std::string::npos && (q == std::string::npos || q3 < q)) q = q3;
    return md.substr(p, q == std::string::npos ? std::string::npos : q - p);
}

// 干员参数摘要：特性/属性/天赋/技能（全部来自 PRTS 页面）
inline std::string summarize_operator(const std::string& name, const std::string& md) {
    std::string clean = strip_md(md);
    std::string out = "【干员】" + name + "\n";
    struct Sec { const char* head; size_t lim; };
    const Sec secs[] = { {"## 特性", 400}, {"## 属性", 600}, {"## 天赋", 900}, {"## 技能", 1400} };
    for (const auto& sc : secs) {
        std::string sec = md_section(clean, sc.head);
        if (sec.empty()) continue;
        if (sec.size() > sc.lim) sec = sec.substr(0, sc.lim) + "…";
        out += sec + "\n";
    }
    return out;
}

inline std::string summarize_stage(const std::string& md, size_t max_len = 7000) {
    std::string clean = strip_md(md);
    std::string out = clean.substr(0, std::min<size_t>(clean.size(), 900));
    for (const char* h : { "## 敌方情报", "## 地图预览", "## 矩阵指标一览", "## 地图装置" }) {
        std::string sec = md_section(clean, h);
        if (!sec.empty()) out += "\n" + sec;
    }
    if (out.size() > max_len) out = out.substr(0, max_len) + "\n…(截断)";
    return out;
}

inline std::string summarize_mode(const std::string& md) {
    std::string clean = strip_md(md);
    size_t p = clean.find("## 简述");
    if (p == std::string::npos) p = 0;
    std::string out = clean.substr(p);
    if (out.size() > 3500) out = out.substr(0, 3500) + "\n…(截断)";
    return out;
}

inline std::vector<std::string> split_csv(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    auto flush = [&] {
        // trim
        size_t a = cur.find_first_not_of(" \t\r\n,，、;；");
        size_t b = cur.find_last_not_of(" \t\r\n,，、;；");
        if (a != std::string::npos) out.push_back(cur.substr(a, b - a + 1));
        cur.clear();
    };
    for (size_t i = 0; i < s.size();) {
        if (s[i] == ',' || s[i] == ';') { flush(); ++i; }
        else if (s.compare(i, 3, "，") == 0 || s.compare(i, 3, "；") == 0 || s.compare(i, 3, "、") == 0) { flush(); i += 3; }
        else cur += s[i++];
    }
    flush();
    return out;
}

inline const std::vector<std::string>& default_operators() {
    static const std::vector<std::string> ops = {
        "能天使", "银灰", "艾雅法拉", "塞雷娅", "夜莺", "桃金娘", "史尔特尔", "浊心斯卡蒂", "凯尔希"
    };
    return ops;
}

struct ResearchOutput {
    bool ok = false;
    std::string error;
    std::string stage;
    std::string mode;
    std::string model;
    std::string llm_raw;
    std::vector<std::string> operators;
    mj::Value report;
    double fetched_at = 0;
};

inline std::string system_prompt() {
    return "你是明日方舟「全息作战矩阵」关卡攻略研究员。你会收到从 PRTS Wiki 获取的关卡情报、矩阵规则和干员参数。"
           "请基于这些真实数据设计通关解法（目标分数以请求中的目标为准，本任务为 18 分），必须输出严格 JSON，不要 Markdown 代码块。\n"
           "JSON 结构：{\"stage\":\"关卡名\",\"mode\":\"全息作战矩阵\",\"summary\":\"一句话解法概述\","
           "\"indicators\":{\"base\":[{\"group\":\"分组\",\"choice\":\"选择的基础指标\",\"reason\":\"原因\"}],"
           "\"extra\":[{\"name\":\"附加指标\",\"points\":\"分值\",\"reason\":\"原因\"}]},"
           "\"squad\":[{\"operator\":\"干员名\",\"skill\":\"技能\",\"role\":\"职责\",\"reason\":\"原因\"}],"
           "\"deployment\":[{\"order\":1,\"operator\":\"干员\",\"timing\":\"部署时机/费用\",\"position\":\"位置与朝向\",\"skill_timing\":\"技能释放时机\"}],"
           "\"strategy\":[\"步骤要点\"],\"risks\":[\"注意事项\"]}\n"
           "规则：1) 只使用提供的干员；2) 必须引用关卡中的真实敌人数据与机制，禁止编造；3) 位置无法精确确定时用高台/地面/方向描述；"
           "4) 若关卡数据缺少指标列表，基于全息作战矩阵规则给出建议并在 risks 中注明；5) 输出必须是合法 JSON。";
}

inline ResearchOutput run(const std::string& stage, const std::string& operators_csv,
                          const AppSettings& st, const std::string& context_json,
                          bool refresh = false) {
    ResearchOutput out;
    out.stage = stage;
    out.fetched_at = util::now_sec();
    if (stage.empty()) { out.error = "请填写关卡名"; return out; }
    if (st.llm_base_url.empty() || st.llm_model.empty()) { out.error = "LLM 未配置（请在 设置 → 智能规划（LLM） 配置）"; return out; }

    std::string perr;
    std::string stage_md = fetch_prts(stage, st, refresh, &perr);
    if (stage_md.empty()) { out.error = "PRTS 关卡页获取失败：" + perr; return out; }
    std::string mode_md;
    out.mode = "全息作战矩阵";
    if (stage.find("全息") != std::string::npos || stage.find("矩阵") != std::string::npos) {
        mode_md = fetch_prts("全息作战矩阵", st, false);
    }

    std::vector<std::string> ops = split_csv(operators_csv);
    if (ops.empty()) ops = default_operators();
    out.operators = ops;
    std::string ops_text;
    for (const auto& op : ops) {
        std::string em;
        std::string md = fetch_prts(op, st, false, &em);
        if (md.empty()) {
            ops_text += "【干员】" + op + "\n（PRTS 页面获取失败：" + em + "）\n";
        } else {
            ops_text += summarize_operator(op, md) + "\n";
        }
    }

    mj::Value req = mj::Value::object();
    req.set("stage", stage);
    req.set("mode", out.mode);
    req.set("context", context_json);
    req.set("stage_data", summarize_stage(stage_md));
    req.set("mode_rules", summarize_mode(mode_md));
    req.set("operator_params", ops_text);
    req.set("instruction", "请只输出一个 JSON 对象（不要 Markdown 代码块，不要额外解释）。必须包含字段：stage、mode、summary、indicators（base 与 extra 数组，每项含 name/choice/points/reason）、squad（本次实战可用干员列表）、actions（MAA Copilot 风格的作战指令数组：每一项是对象，字段为 type，Deploy/Skill/Retreat 用 name（干员或装置名，不要用 op 字段）、direction（Left/Right/Down/Up/None）、location（[x,y]=[列,行]，0 起始，行 0 在最上方）以及 kills 或 costs 或 pre_delay 等触发条件；SpeedUp、SkillDaemon 不带多余字段）、deployment（按顺序给出干员、位置、朝向、部署时机、技能时机）、strategy（步骤要点数组）、risks。只能依据上面 stage_data、mode_rules、context 中提供的真实关卡数据与可部署格信息推理，数据缺失时在 risks 中注明，禁止编造地图、格子或敌人数据；禁止引用任何现成作业编号。本号练度（仅作练度参考，可用干员以 squad 为准）：凛御银灰 Lv84、逻各斯 Lv90、维什戴尔 Lv90、圣聆初雪 Lv90、乌尔比安 Lv90、余 Lv90、凯尔希·思衡托 Lv90、艾雅法拉 Lv70、伊内丝 Lv70、遥 Lv90、歌蕾蒂娅 Lv60。目标分数以请求中的目标为准（本任务为 18 分）。");
    std::string user = mj::Value::dump(req);

    LlmPlanner::Config cfg;
    cfg.base_url = st.llm_base_url;
    cfg.api_key = st.llm_api_key.empty() ? "auto-hub" : st.llm_api_key;
    cfg.model = st.llm_model;
    cfg.temperature = 0.2;
    cfg.max_tokens = 8192;
    cfg.timeout_sec = 300;
    LlmPlanner planner(cfg, HeuristicPlanner{}, &st);
    std::string raw = planner.complete(system_prompt(), user);
    if (raw.empty()) {
        out.error = "LLM 调用失败：" + planner.last_error();
        return out;
    }
    out.llm_raw = raw;
    out.model = st.llm_model;
    // 去代码围栏后解析 JSON
    std::string js = raw;
    size_t fence = js.find("```");
    if (fence != std::string::npos) {
        size_t nl = js.find('\n', fence);
        size_t endf = js.rfind("```");
        if (nl != std::string::npos && endf != std::string::npos && endf > nl) js = js.substr(nl + 1, endf - nl - 1);
    }
    size_t lb = js.find('{'), rb = js.rfind('}');
    if (lb != std::string::npos && rb != std::string::npos && rb > lb) js = js.substr(lb, rb - lb + 1);
    mj::Value parsed;
    if (mj::try_parse(js, parsed) && parsed.is_object()) {
        out.report = std::move(parsed);
        out.ok = true;
    } else {
        out.error = "LLM 输出不是合法 JSON";
        out.report = mj::Value::object();
        out.report.set("raw", raw);
    }
    return out;
}

}  // namespace stage_research
}  // namespace hub
