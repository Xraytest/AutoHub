// 定时器「智能代理」：按游戏关注数值与周期自动决定何时执行任务序列。
// 纯规则层，不依赖 Hub/GUI，便于单测与隔离验证。
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include <windows.h>

#include "json.hpp"
#include "util.hpp"

namespace hub {
namespace smart {

struct Profile {
    std::string kind;
    int reset_hour = 4;
    int sanity_default_max = 0;
    int sanity_regen_sec = 360;
    int periodic_interval_sec = 0;
    std::vector<std::string> sanity_tasks;      // 会消耗理智/体力的任务
    std::vector<std::string> periodic_tasks;    // 需要周期巡检的任务
    std::vector<std::string> daily_tasks;       // 每日重置类任务
    std::vector<std::string> ticket_tasks;      // 调度券相关任务
    int64_t ticket_overflow = 0;                // 调度券溢出阈值（0=不启用）
    std::string periodic_label;
    std::string watch_label;
};

inline Profile profile_for(const std::string& kind) {
    Profile p;
    p.kind = kind;
    p.reset_hour = 4;
    if (kind == "maaend") {
        // 终末地：MaaEnd 任务名；理智上限 360（HUD 观测），页面巡检 12 小时
        p.sanity_default_max = 360;
        p.sanity_regen_sec = 360;
        p.sanity_tasks = { "ProtocolSpace", "AutoEssence" };
        p.periodic_tasks = { "AutoEcoFarm", "AutoCollect", "ResourceRecycleStation",
                             "DijiangRewards", "VisitFriends" };
        p.periodic_interval_sec = 12 * 3600;
        p.daily_tasks = { "DailyRewards", "CreditShoppingN2" };
        p.ticket_tasks = { "AutoSell", "SellProduct" };
        p.ticket_overflow = 30000000;   // 对应 MaaEnd 内置阈值
        p.periodic_label = "采集/生产巡检";
        p.watch_label = "理智、每日重置、采集/生产巡检、调度券溢出";
        return p;
    }
    // 明日方舟（MAA）：理智上限由 SanityBeforeStage 回调给出，回退 210（本机实测）
    p.sanity_default_max = 210;
    p.sanity_regen_sec = 360;   // 每 6 分钟 1 点
    p.sanity_tasks = { "Fight" };
    p.periodic_tasks = { "Infrast", "Recruit" };
    p.periodic_interval_sec = 8 * 3600;
    p.daily_tasks = { "Award", "Mall", "Recruit", "Infrast" };
    p.periodic_label = "基建/公募巡检";
    p.watch_label = "理智、每日重置、基建/公募巡检";
    return p;
}

inline bool is_leap(int y) {
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}
inline int days_in_month(int y, int m) {
    static const int d[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m == 2 && is_leap(y)) return 29;
    if (m < 1 || m > 12) return 30;
    return d[m - 1];
}
inline void prev_day(int& y, int& m, int& d) {
    if (--d >= 1) return;
    if (--m >= 1) { d = days_in_month(y, m); return; }
    m = 12; --y; d = 31;
}
inline void next_day(int& y, int& m, int& d) {
    if (++d <= days_in_month(y, m)) return;
    d = 1;
    if (++m <= 12) return;
    m = 1; ++y;
}

// 游戏日：本地 04:00 换日。返回 YYYY-MM-DD。
inline std::string game_day_key(const SYSTEMTIME& now, int reset_hour) {
    int y = (int)now.wYear, m = (int)now.wMonth, d = (int)now.wDay;
    if ((int)now.wHour < reset_hour) prev_day(y, m, d);
    char buf[16];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d", y, m, d);
    return buf;
}

// 本地 SYSTEMTIME -> Unix epoch 秒（按本机时区/DST）。
inline bool local_to_epoch(const SYSTEMTIME& local, double& out) {
    SYSTEMTIME utc{};
    if (!TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc)) return false;
    FILETIME ft{};
    if (!SystemTimeToFileTime(&utc, &ft)) return false;
    ULARGE_INTEGER u{};
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    out = ((double)u.QuadPart - 116444736000000000.0) / 10000000.0;
    return true;
}

inline double next_reset_epoch(const SYSTEMTIME& now, int reset_hour) {
    int y = (int)now.wYear, m = (int)now.wMonth, d = (int)now.wDay;
    // 重置时刻恰为 reset_hour:00:00；到点即算已过，下一次取次日
    bool passed = (int)now.wHour >= reset_hour;
    if (passed) next_day(y, m, d);
    SYSTEMTIME r{};
    r.wYear = (WORD)y; r.wMonth = (WORD)m; r.wDay = (WORD)d;
    r.wHour = (WORD)reset_hour; r.wMinute = 0; r.wSecond = 0;
    double e = 0;
    if (!local_to_epoch(r, e)) return 0;
    return e;
}

inline std::string to_lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
inline bool contains_ci(const std::string& hay, const char* needle) {
    return to_lower(hay).find(to_lower(needle)) != std::string::npos;
}
inline std::string base_task(const std::string& t) {
    size_t p = t.find('#');
    return p == std::string::npos ? t : t.substr(0, p);
}
inline bool has_task(const std::vector<std::string>& tasks, const std::vector<std::string>& bases) {
    for (const auto& t : tasks) {
        std::string b = base_task(t);
        for (const auto& x : bases) if (b == x) return true;
    }
    return false;
}

inline double num_of(const mj::Value& v, const char* k, double def = 0.0) {
    auto* p = v.find(k);
    return (p && p->is_number()) ? p->as_double(def) : def;
}
inline std::string ints_csv(const std::vector<int64_t>& v) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) out += ",";
        out += std::to_string(v[i]);
    }
    return out;
}

// 从 OCR 文本中提取所有数字段。支持 "360/360" 与 "12,345,678"。
inline std::vector<int64_t> extract_numbers(const std::string& s) {
    std::vector<int64_t> out;
    std::string cur;
    auto flush = [&]() {
        if (cur.empty()) return;
        try {
            long long v = std::stoll(cur);
            if (v >= 0 && v <= 1000000000000LL) out.push_back((int64_t)v);
        } catch (...) {}
        cur.clear();
    };
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c >= '0' && c <= '9') {
            cur.push_back((char)c);
        } else if (c == ',' && !cur.empty() && i + 1 < s.size()
                   && s[i + 1] >= '0' && s[i + 1] <= '9') {
            // 千分位分隔符：不结束当前数字
        } else {
            flush();
        }
    }
    flush();
    return out;
}

inline void collect_texts(const mj::Value& v, std::vector<std::string>& out, int depth = 0) {
    if (depth > 8) return;
    if (v.is_object()) {
        if (auto* t = v.find("text")) if (t->is_string()) out.push_back(t->as_string());
        for (const auto& kv : v.members()) {
            if (kv.first == "text") continue;
            collect_texts(kv.second, out, depth + 1);
        }
    } else if (v.is_array()) {
        for (const auto& x : v.items()) collect_texts(x, out, depth + 1);
    }
}

inline bool maaend_sanity_readout(const std::string& name) {
    return name == "CommonSanityText" || name == "__SanityExtractorInjectPanelSanity";
}

inline bool is_sanity_fraction(const std::string& text) {
    size_t i = 0;
    auto spaces = [&] {
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
    };
    auto digits = [&] {
        const auto start = i;
        while (i < text.size() && text[i] >= '0' && text[i] <= '9') ++i;
        return i > start;
    };
    spaces();
    if (!digits()) return false;
    spaces();
    if (i == text.size() || text[i++] != '/') return false;
    spaces();
    if (!digits()) return false;
    spaces();
    return i == text.size();
}

// 合并一次游戏事件到执行器的智能状态。返回是否有改动。
// MAA: SanityBeforeStage / StageDrops；MaaEnd: Node.Recognition.Succeeded 的 OCR 值。
inline bool apply_event(mj::Value& st, const std::string& kind, const std::string& what,
                        const mj::Value& ev_details, double now_ts) {
    if (!st.is_object()) return false;
    auto p = profile_for(kind);
    bool changed = false;

    if (kind == "maa") {
        if (what == "SanityBeforeStage") {
            const mj::Value* d = &ev_details;
            if (auto* inner = ev_details.find("details"); inner && inner->is_object()) d = inner;
            int64_t cur = d->get_int("current_sanity", -1);
            int64_t maxs = d->get_int("max_sanity", -1);
            if (cur >= 0 && cur <= 100000 && maxs > 0 && maxs <= 100000) {
                st.set("sanity_current", cur);
                st.set("sanity_max", maxs);
                st.set("sanity_ts", now_ts);
                st.set("sanity_source", std::string("maa:SanityBeforeStage"));
                changed = true;
            }
        } else if (what == "StageDrops") {
            const mj::Value* d = &ev_details;
            if (auto* inner = ev_details.find("details"); inner && inner->is_object()) d = inner;
            if (auto* ap = d->find("annihilation_weekly_process"); ap && ap->is_array()
                && ap->items().size() >= 2) {
                mj::Value extra = st.has("extra") && st["extra"].is_object() ? st["extra"] : mj::Value::object();
                extra.set("annihilation_done", ap->items()[0].as_int(0));
                extra.set("annihilation_max", ap->items()[1].as_int(0));
                st.set("extra", std::move(extra));
                changed = true;
            }
        }
        if (changed) st.set("values_updated_at", now_ts);
        return changed;
    }

    if (kind == "maaend" && what == "Node.Recognition.Succeeded") {
        std::string name = ev_details.get_str("name", "");
        std::string lname = to_lower(name);
        if (lname.empty()) return false;
        // 只用明确带 sanity 的 OCR 节点；MapMind 图标节点等可能带无关数字
        bool want_sanity = lname.find("sanity") != std::string::npos;
        bool want_ticket = lname.find("ticket") != std::string::npos
                        && (lname.find("count") != std::string::npos
                            || lname.find("own") != std::string::npos);
        bool want_activity = lname.find("activity") != std::string::npos;
        if (!want_sanity && !want_ticket && !want_activity) return false;
        std::vector<std::string> texts;
        if (auto* rd = ev_details.find("reco_details")) collect_texts(*rd, texts);
        else if (auto* r2 = ev_details.find("detail")) collect_texts(*r2, texts);
        if (texts.empty()) collect_texts(ev_details, texts);

        if (want_sanity) {
            for (const auto& t : texts) {
                auto nums = extract_numbers(t);
                if (nums.empty()) continue;
                int64_t cur = nums[0];
                if (cur < 0 || cur > 100000) continue;
                const bool measured_cap = maaend_sanity_readout(name) && nums.size() == 2 &&
                    is_sanity_fraction(t) && cur <= nums[1] && nums[1] > 0 && nums[1] <= 100000 &&
                    std::all_of(texts.begin(), texts.end(), [&](const std::string& other) {
                        return other == t || extract_numbers(other).empty();
                    });
                int64_t maxs = nums.size() >= 2 && nums[1] > 0 ? nums[1] : 0;
                if (maxs <= 0) {
                    maxs = st.get_int("sanity_max", 0);
                    if (maxs <= 0) maxs = p.sanity_default_max;
                }
                if (maxs <= 0) continue;
                // 单值 OCR 高于当前上限时，视为观测到更高的上限
                if (cur > maxs) maxs = cur;
                st.set("sanity_current", cur);
                st.set("sanity_max", maxs);
                st.set("sanity_ts", now_ts);
                st.set("sanity_source", std::string("maaend:") + name);
                st.set("sanity_cap_measured", measured_cap);
                changed = true;
                break;
            }
        }
        if (want_ticket) {
            for (const auto& t : texts) {
                auto nums = extract_numbers(t);
                if (nums.empty()) continue;
                mj::Value extra = st.has("extra") && st["extra"].is_object() ? st["extra"] : mj::Value::object();
                extra.set("tickets", nums[0]);
                st.set("extra", std::move(extra));
                changed = true;
                break;
            }
        }
        if (want_activity) {
            for (const auto& t : texts) {
                if (t.find("上限") != std::string::npos || contains_ci(t, "maxed")
                    || contains_ci(t, "maximum") || t.find("已满") != std::string::npos) {
                    mj::Value extra = st.has("extra") && st["extra"].is_object() ? st["extra"] : mj::Value::object();
                    extra.set("activity_full", true);
                    st.set("extra", std::move(extra));
                    changed = true;
                    break;
                }
            }
        }
        if (changed) st.set("values_updated_at", now_ts);
        return changed;
    }
    return false;
}

struct Decision {
    bool due = false;
    std::string trigger;      // daily | sanity | periodic | tickets
    std::string reason;       // 展示用原因
    double next_at = 0;       // 下次触发 epoch
    std::string next_reason;
    std::string summary;
    int64_t sanity_current = -1;
    int64_t sanity_projected = -1;
    int64_t sanity_max = 0;
    double sanity_full_at = 0;
    bool cooldown = false;
};

// 纯规则评估：当前是否应触发；以及下一次注意时刻（用于界面展示）。
inline Decision evaluate(const std::string& kind, const std::vector<std::string>& tasks,
                         const mj::Value& state, const SYSTEMTIME& now, double now_ts) {
    Decision d;
    if (kind != "maa" && kind != "maaend") {
        d.summary = "未知游戏类型";
        return d;
    }
    Profile p = profile_for(kind);
    bool has_tasks = !tasks.empty();

    // 1) 每日重置（04:00 游戏日）
    std::string gday = game_day_key(now, p.reset_hour);
    std::string last_day = state.get_str("last_daily_game_day", "");
    bool daily_due = has_tasks && last_day != gday;

    // 2) 理智回满
    bool has_sanity = has_task(tasks, p.sanity_tasks);
    int maxs = (int)state.get_int("sanity_max", 0);
    if (maxs <= 0) maxs = p.sanity_default_max;
    int cur = (int)state.get_int("sanity_current", -1);
    double sts = num_of(state, "sanity_ts", 0.0);
    int projected = -1;
    double full_at = 0;
    if (has_sanity && cur >= 0 && sts > 0 && maxs > 0 && p.sanity_regen_sec > 0) {
        double elapsed = now_ts > sts ? (now_ts - sts) : 0.0;
        long long add = (long long)std::floor(elapsed / (double)p.sanity_regen_sec);
        long long proj = (long long)cur + add;
        if (proj > maxs) proj = maxs;
        projected = (int)proj;
        if (cur >= maxs) full_at = sts;
        else full_at = sts + (double)(maxs - cur) * p.sanity_regen_sec;
        if (now_ts >= full_at) projected = maxs;
    }
    bool sanity_due = has_sanity && cur >= 0 && full_at > 0 && now_ts >= full_at;

    // 3) 调度券溢出（终末地）
    const mj::Value* extra = state.find("extra");
    int64_t tickets = -1;
    if (extra && extra->is_object()) tickets = extra->get_int("tickets", -1);
    bool has_ticket_task = has_task(tasks, p.ticket_tasks);
    double last_ticket_trig = num_of(state, "last_ticket_trigger_at", 0.0);
    bool ticket_due = p.ticket_overflow > 0 && has_ticket_task && tickets >= p.ticket_overflow
        && !(last_ticket_trig > 0 && now_ts - last_ticket_trig < 12 * 3600);

    // 4) 周期巡检（基建/公募 或 采集/生产）
    bool has_periodic = has_task(tasks, p.periodic_tasks);
    double last_run = num_of(state, "last_run_at", 0.0);
    double periodic_at = (has_periodic && p.periodic_interval_sec > 0)
        ? last_run + (double)p.periodic_interval_sec : 0.0;
    bool periodic_due = has_periodic && last_run > 0 && now_ts >= periodic_at;

    // 冷却：一次派发后 15 分钟内不再重复触发（避免失败/无操作时每 tick 重试）
    double last_attempt = num_of(state, "last_attempt_at", 0.0);
    bool cooldown = last_attempt > 0 && now_ts - last_attempt >= 0 && now_ts - last_attempt < 900;
    d.cooldown = cooldown;
    if (cooldown) {
        daily_due = sanity_due = ticket_due = periodic_due = false;
    }

    if (daily_due) { d.due = true; d.trigger = "daily"; d.reason = "每日重置"; }
    else if (sanity_due) { d.due = true; d.trigger = "sanity"; d.reason = "理智回满"; }
    else if (ticket_due) { d.due = true; d.trigger = "tickets"; d.reason = "调度券溢出"; }
    else if (periodic_due) { d.due = true; d.trigger = "periodic"; d.reason = p.periodic_label; }

    d.sanity_current = cur;
    d.sanity_projected = projected;
    d.sanity_max = maxs;
    d.sanity_full_at = full_at;

    // 摘要
    std::string sum;
    auto add_sum = [&](const std::string& s) { if (!s.empty()) { if (!sum.empty()) sum += "；"; sum += s; } };
    if (has_sanity) {
        if (cur >= 0) {
            std::string s = "理智 " + std::to_string(projected) + "/" + std::to_string(maxs);
            if (projected >= maxs) s += " 已满";
            else if (full_at > 0) {
                std::string ft = util::fmt_time(full_at);
                if (ft.size() >= 16) s += " → 回满 " + ft.substr(11, 5);
            }
            add_sum(s);
        } else {
            add_sum("理智 未知");
        }
    }
    add_sum(std::string("每日重置 ") + (p.reset_hour < 10 ? "0" : "") + std::to_string(p.reset_hour)
            + ":00（" + (last_day == gday ? "今日已处理" : "待处理") + "）");
    if (has_periodic) {
        add_sum(p.periodic_label + " 每 " + std::to_string(p.periodic_interval_sec / 3600) + " 小时");
    }
    if (tickets >= 0) add_sum("调度券 " + std::to_string(tickets));
    if (extra && extra->is_object()) {
        int64_t amax = extra->get_int("annihilation_max", 0);
        if (amax > 0) {
            add_sum("剿灭 " + std::to_string(extra->get_int("annihilation_done", 0))
                    + "/" + std::to_string(amax));
        }
        if (extra->get_bool("activity_full", false)) add_sum("活跃度已满");
    }
    d.summary = sum;

    // 下一次注意时刻（若当前 due，则按已派发后的基准推算）
    double reset_next = next_reset_epoch(now, p.reset_hour);
    double sanity_next = 0;
    if (has_sanity && maxs > 0) {
        if (d.due) {
            // 派发会清空理智基准
            sanity_next = now_ts + (double)maxs * p.sanity_regen_sec;
        } else if (cur >= 0 && full_at > now_ts) {
            sanity_next = full_at;
        }
    }
    double periodic_next = 0;
    if (has_periodic && p.periodic_interval_sec > 0) {
        if (d.due) periodic_next = now_ts + (double)p.periodic_interval_sec;
        else if (last_run > 0) periodic_next = last_run + (double)p.periodic_interval_sec;
    }
    struct Cand { double at; const char* what; };
    std::vector<Cand> cands;
    if (reset_next > now_ts) cands.push_back({ reset_next, "每日重置" });
    if (sanity_next > now_ts) cands.push_back({ sanity_next, "理智回满" });
    if (periodic_next > now_ts) cands.push_back({ periodic_next, p.periodic_label.c_str() });
    if (!cands.empty()) {
        auto it = std::min_element(cands.begin(), cands.end(),
                                   [](const Cand& a, const Cand& b) { return a.at < b.at; });
        d.next_at = it->at;
        d.next_reason = it->what;
    }
    return d;
}

// 新启用智能代理时的基线：不立刻补跑历史，等待下一个重置/数值条件。
inline void initialize_baseline(mj::Value& st, const std::string& kind, const SYSTEMTIME& now,
                                double now_ts) {
    if (!st.is_object()) st = mj::Value::object();
    Profile p = profile_for(kind);
    st.set("kind", kind);
    st.set("last_daily_game_day", game_day_key(now, p.reset_hour));
    st.set("last_run_at", now_ts);
    st.set("last_attempt_at", 0.0);
    st.set("updated_at", now_ts);
}

// 派发智能任务序列时更新触发状态。
inline void apply_dispatch(mj::Value& st, const std::string& kind,
                           const std::vector<std::string>& tasks, const Decision& d,
                           const SYSTEMTIME& now, double now_ts) {
    if (!st.is_object()) st = mj::Value::object();
    Profile p = profile_for(kind);
    st.set("kind", kind);
    st.set("last_attempt_at", now_ts);
    st.set("last_run_at", now_ts);
    st.set("last_trigger_at", now_ts);
    st.set("last_trigger_reason", d.reason);
    if (d.trigger == "daily") st.set("last_daily_game_day", game_day_key(now, p.reset_hour));
    if (d.trigger == "tickets") st.set("last_ticket_trigger_at", now_ts);
    if (has_task(tasks, p.sanity_tasks)) {
        int maxs = (int)st.get_int("sanity_max", 0);
        if (maxs <= 0) maxs = p.sanity_default_max;
        st.set("sanity_current", (int64_t)0);
        st.set("sanity_max", (int64_t)maxs);
        st.set("sanity_ts", now_ts);
        st.set("sanity_source", std::string("run-baseline"));
    }
    st.set("updated_at", now_ts);
}

// 一条任务序列正常完成后的状态收尾（手动/自动均计入）。
inline void note_sequence_finished(mj::Value& st, const std::string& kind,
                                   const std::vector<std::string>& tasks,
                                   const std::vector<std::string>& ok_tasks,
                                   const std::string& status, const SYSTEMTIME& now,
                                   double now_ts) {
    if (!st.is_object()) st = mj::Value::object();
    if (status != "done" && status != "partial") return;
    Profile p = profile_for(kind);
    st.set("kind", kind);
    st.set("last_run_ok_at", now_ts);
    mj::Value td = st.has("task_done") && st["task_done"].is_object()
        ? st["task_done"] : mj::Value::object();
    for (const auto& t : ok_tasks) {
        std::string b = base_task(t);
        if (!b.empty()) td.set(b, now_ts);
    }
    st.set("task_done", std::move(td));
    bool daily_ok = false;
    for (const auto& t : ok_tasks) {
        std::string b = base_task(t);
        for (const auto& d : p.daily_tasks) if (b == d) daily_ok = true;
    }
    if (daily_ok) st.set("last_daily_game_day", game_day_key(now, p.reset_hour));
    if (has_task(ok_tasks, p.sanity_tasks)) {
        int maxs = (int)st.get_int("sanity_max", 0);
        if (maxs <= 0) maxs = p.sanity_default_max;
        if (maxs > 0) {
            st.set("sanity_current", (int64_t)0);
            st.set("sanity_max", (int64_t)maxs);
            st.set("sanity_ts", now_ts);
            st.set("sanity_source", std::string("run-complete"));
        }
    }
    st.set("updated_at", now_ts);
}

} // namespace smart
} // namespace hub
