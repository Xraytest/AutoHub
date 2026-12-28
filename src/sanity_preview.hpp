#pragma once
#include "smart_agent.hpp"

namespace hub::smart {

inline constexpr double sanity_preview_max_age = 6 * 3600;

inline mj::Value preview_task_array(const std::vector<std::string>& tasks) {
    auto out = mj::Value::array();
    for (const auto& task : tasks) out.push(task);
    return out;
}

inline void preview_append_close(std::vector<std::string>& tasks, const std::string& close_task) {
    if (!tasks.empty() && !close_task.empty() && !has_task(tasks, { close_task }))
        tasks.push_back(close_task);
}

struct PreviewGate {
    bool schedule_enabled;
    bool executor_found;
    bool executor_enabled;
    bool kind_matches;
    bool busy_known;
    bool busy;

    const char* blocker() const {
        if (!schedule_enabled) return "定时已停用";
        if (!executor_found) return "执行器不存在";
        if (!kind_matches) return "游戏类型与执行器不一致";
        if (!executor_enabled) return "执行器已停用";
        if (busy_known && busy) return "执行器正忙";
        return "";
    }
};

inline mj::Value sanity_preview(const std::string& kind, const std::vector<std::string>& queue,
                               const mj::Value& state, const Decision& legacy, double now_ts,
                               const std::string& close_task, const PreviewGate& gate) {
    const auto profile = profile_for(kind);
    const bool supported = kind == "maa" || kind == "maaend";
    auto old_queue = queue;
    preview_append_close(old_queue, close_task);
    auto old = mj::Value::object();
    old.set("due", legacy.due);
    old.set("trigger", legacy.trigger);
    old.set("reason", legacy.due ? legacy.reason : legacy.cooldown ? "派发冷却中" :
            !supported ? "未知游戏类型" : queue.empty() ? "任务队列为空" : "未到触发条件");
    old.set("queue", preview_task_array(old_queue));

    std::vector<std::string> selected;
    const bool has_spender = supported && has_task(queue, profile.sanity_tasks);
    if (has_spender) {
        for (const auto& task : queue) {
            const auto base = base_task(task);
            const bool lifecycle = kind == "maa"
                ? base == "StartUp" || base == "CloseDown"
                : base == "LaunchGamePC" || base == "LaunchGameLinux" || base == "OpenGame" ||
                  base == "AndroidOpenGame" || base == "CloseGamePC" || base == "CloseGame";
            if (lifecycle || std::find(profile.sanity_tasks.begin(), profile.sanity_tasks.end(), base)
                    != profile.sanity_tasks.end()) selected.push_back(task);
        }
        preview_append_close(selected, close_task);
    }

    auto proposed = mj::Value::object();
    auto reading = mj::Value::object();
    std::string status = "unknown", reason;
    const auto source = state.get_str("sanity_source", "");
    const double ts = num_of(state, "sanity_ts");
    const auto* current = state.find("sanity_current");
    const auto* cap = state.find("sanity_max");
    const auto cur = current && current->is_int() ? current->as_int() : -1;
    const auto maxs = cap && cap->is_int() ? cap->as_int() : 0;
    const bool measured_current = kind == "maa" ? source == "maa:SanityBeforeStage" :
        kind == "maaend" && source.compare(0, 7, "maaend:") == 0 && maaend_sanity_readout(source.substr(7));
    const bool measured_cap = kind == "maa" || state.get_bool("sanity_cap_measured", false);
    reading.set("source", source);
    bool due = false;
    if (!supported) { status = "unsupported"; reason = "该游戏不支持理智预演"; }
    else if (!gate.executor_found || !gate.kind_matches ||
             (!state.get_str("kind", "").empty() && state.get_str("kind", "") != kind)) {
        reason = "无法确认理智记录属于当前执行器和游戏";
    } else if (!has_spender) { status = "no_sanity_task"; reason = "未选中消耗理智的任务"; }
    else if (source == "run-baseline" || source == "run-complete") {
        status = "synthetic"; reason = "任务流程写入的零不是实测理智";
    } else if (!measured_current) {
        reason = "没有可确认的理智读数";
    } else if (!std::isfinite(ts) || ts <= 0 || ts > now_ts || cur < 0 || cur > 100000) {
        status = "invalid"; reason = "理智读数或读数时间无效";
    } else {
        reading.set("observed_at", ts);
        reading.set("observed_current", cur);
        if (now_ts - ts > sanity_preview_max_age) {
            status = "stale"; reason = "理智读数超过 6 小时";
        } else if (!measured_cap) {
            status = "cap_unknown"; reason = "仅有当前理智，上限未实测";
        } else if (maxs <= 0 || maxs > 100000 || (kind == "maaend" && cur > maxs)) {
            status = "invalid"; reason = "理智上限无效";
        } else {
            const double elapsed = now_ts - ts;
            const auto projected = cur >= maxs ? cur : (std::min)(maxs,
                cur + static_cast<int64_t>(elapsed / profile.sanity_regen_sec));
            const double full_at = ts + (std::max)(int64_t{0}, maxs - cur) * profile.sanity_regen_sec;
            reading.set("observed_max", maxs);
            reading.set("projected_current", projected);
            if (full_at > now_ts && full_at - ts <= sanity_preview_max_age)
                reading.set("estimated_full_at", full_at);
            if (legacy.cooldown) { status = "cooldown"; reason = "派发冷却中"; }
            else if (projected >= maxs) {
                status = "due";
                reason = cur >= maxs ? "实测理智已到上限" : "按现有回复速率估算，理智已到上限";
                due = true;
            } else { status = "below_cap"; reason = "估算理智未到上限"; }
        }
    }
    reading.set("status", status);
    proposed.set("due", due);
    proposed.set("reason", reason);
    proposed.set("queue", preview_task_array(selected));
    proposed.set("reading", std::move(reading));

    auto out = mj::Value::object();
    out.set("read_only", true);
    out.set("evaluated_at", now_ts);
    out.set("legacy", std::move(old));
    out.set("proposed", std::move(proposed));
    out.set("blocked_by", gate.blocker());
    if (gate.busy_known) out.set("executor_busy", gate.busy);
    else out.set("executor_busy", mj::Value());
    return out;
}

} // namespace hub::smart
