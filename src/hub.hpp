// Hub：统一管理器（执行器模型）
// 执行器 (Executor) = 一个独立的 MAA/MaaEnd 实例：
//   - 独立 worker 子进程（各自加载自己的核心 DLL，互不冲突）
//   - 绑定一个核心 (core) 与一个账号 (account)
//   - 多个执行器可同时运行，实现多账号并行
#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "accounts.hpp"
#include "adapters/adapter.hpp"
#include "core_manager.hpp"
#include "emulator_manager.hpp"
#include "follow_connect_guard.hpp"
#include "startup_retry.hpp"
#include "json.hpp"
#include "planner.hpp"
#include "settings.hpp"
#include "sanity_preview.hpp"
#include "util.hpp"
#include "worker_client.hpp"
#include "maa_login.hpp"
#include "account_login.hpp"

namespace hub {

// 单一事实来源：面板下标 <-> 核心字符串枚举表（C++17 inline 变量，跨 TU 单实例）。
// 原先 hub.hpp::normalize_task_params（函数内 static）与 config_import.hpp（文件内 static，
// 每个 TU 一份副本）各写一遍，共 3 张表 6 处定义。
inline const char* const kFacility[] = { "Control", "Mfg", "Trade", "Power",
                                         "Reception", "Office", "Training",
                                         "Processing" };
inline const char* const kDrones[] = { "_NotUse", "Money", "SyntheticJade",
                                       "CombatRecord", "Chip", "PureGold",
                                       "OriginStone" };
inline const char* const kClients[] = { "Official", "Bilibili", "txwy",
                                         "YoStarEN", "YoStarJP", "YoStarKR" };
inline constexpr size_t kFacilityCount = 8;
inline constexpr size_t kDroneCount = 7;
inline constexpr size_t kClientCount = 6;

struct HubEvent {
    std::string id_;
    uint64_t seq_ = 0;   // Hub 单调事件序号（UI 按 events_since 增量拉取，突发不丢行）
    double ts = 0;
    std::string exec_id;
    std::string exec_label;
    std::string app;          // maa | maaend
    std::string source;
    std::string category;
    std::string what;
    std::string task;
    int64_t task_id = 0;
    mj::Value details = mj::Value::object();
    std::string raw;

    mj::Value to_json() const {
        mj::Value v = mj::Value::object();
        v.set("id", id_);
        v.set("seq", (int64_t)seq_);
        v.set("ts", ts);
        v.set("exec_id", exec_id);
        v.set("exec_label", exec_label);
        v.set("app", app);
        v.set("source", source);
        v.set("category", category);
        v.set("what", what);
        v.set("task", task);
        v.set("task_id", task_id ? mj::Value(task_id) : mj::Value(nullptr));
        v.set("details", details);
        v.set("raw", raw);
        return v;
    }
};

// 业务数据收集键（与 Python 版一致）
inline const std::map<std::string, std::string>& data_keys() {
    static const std::map<std::string, std::string> k = {
        { "StageDrops", "stage_drops" },
        { "DepotInfo", "depot" },
        { "OperBoxInfo", "oper_box" },
        { "ProductOfFacility", "infrast_products" },
        { "RecruitResult", "recruit_results" },
        { "StageInfo", "stage_info" },
    };
    return k;
}

// 事件负载收缩：MaaCore 的 OperBoxInfo 等业务回调会在一次任务中重复几十次、
// 每次都带 80~96KB 的 details（如逐次增长的 all_opers 全量列表）。完整业务数据
// 只需保留在 data_ 的最新一份里；事件环形缓冲、快照与界面日志只保留显示/识别
// 所需的小字段，避免每 500ms 快照与每帧日志重绘反复深拷贝、反复解析大 JSON。
inline constexpr size_t kHubEventRawMax = 2048;
// 事件环形缓冲上限：原 500 条会在 MaaEnd 一次完整任务（~3k sink 事件）中把
// 500ms 刷新间隔内较早的事件冲掉；按 20k 保留并由 UI 用 events_since 顺序拉取。
inline constexpr size_t kHubEventsKeep = 20000;

inline bool compact_event_json_value(const mj::Value& in, mj::Value& out,
                                     int depth, size_t& budget) {
    if (budget == 0) return false;
    --budget;
    if (in.is_object()) {
        if (depth > 3 || in.members().size() > 24) return false;
        mj::Value o = mj::Value::object();
        for (const auto& kv : in.members()) {
            if (budget == 0) break;
            mj::Value cv;
            if (compact_event_json_value(kv.second, cv, depth + 1, budget))
                o.set(kv.first, std::move(cv));
        }
        out = std::move(o);
        return true;
    }
    if (in.is_array()) {
        if (depth > 3 || in.items().size() > 16) return false;
        mj::Value a = mj::Value::array();
        for (const auto& item : in.items()) {
            if (budget == 0) break;
            mj::Value cv;
            if (compact_event_json_value(item, cv, depth + 1, budget)) a.push(std::move(cv));
        }
        out = std::move(a);
        return true;
    }
    if (in.is_string()) {
        const std::string& s = in.as_string();
        constexpr size_t kMaxStr = 160;
        if (s.size() > kMaxStr) {
            size_t cut = kMaxStr;
            while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
            out = mj::Value(s.substr(0, cut) + "...");
        } else {
            out = in;
        }
        return true;
    }
    out = in;
    return true;
}

inline std::string truncate_utf8_bytes(const std::string& s, size_t max_bytes) {
    if (s.size() <= max_bytes) return s;
    size_t cut = max_bytes;
    while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
    return s.substr(0, cut) + "...";
}

// raw 超限时：MAA 回调是 JSON，界面格式化要按字段读取，保留同结构的紧凑 JSON
// （去掉大数组/长串）；MaaEnd 等日志直接展示 raw，改为 UTF-8 安全截断文本。
inline void slim_event_payload(const std::string& app, const mj::Value& details,
                               const std::string& raw, mj::Value& out_details,
                               std::string& out_raw) {
    if (raw.size() <= kHubEventRawMax) {
        out_details = details;
        out_raw = raw;
        return;
    }
    mj::Value compact;
    size_t budget = 256;
    const bool has_obj = details.is_object() &&
                         compact_event_json_value(details, compact, 0, budget);
    out_details = has_obj ? compact : mj::Value::object();
    if (!has_obj) out_details.set("_truncated", true);
    if (app == "maa" && has_obj) {
        std::string dumped = mj::Value::dump(compact);
        if (!dumped.empty() && dumped.size() <= kHubEventRawMax) {
            out_raw = std::move(dumped);
            return;
        }
    }
    out_raw = truncate_utf8_bytes(raw, app == "maa" ? kHubEventRawMax : 1024);
}

// 业务数据事件取舍：Depot/OperBox 只收完成事件，且拒绝空结果覆盖已有有效数据。
// 12-18 12:00 失败运行里，卡在“资源载入异常”弹窗的 Depot/OperBox 仍发了 done=true 的
// 空结果（data:"{}" / own_opers:[]），曾把 08:00 成功运行的有效数据覆盖掉。
inline std::string trim_ascii_copy(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ') --b;
    return s.substr(a, b - a);
}

inline const mj::Value* data_event_inner(const mj::Value& ev_details) {
    if (auto* d = ev_details.find("details"); d && d->is_object()) return d;
    return &ev_details;
}

inline bool depot_data_meaningful(const mj::Value& ev_details) {
    const mj::Value* inner = data_event_inner(ev_details);
    if (!inner || !inner->is_object()) return false;
    auto* data = inner->find("data");
    if (!data) return false;
    if (data->is_string()) {
        const std::string s = trim_ascii_copy(data->as_string());
        return !s.empty() && s != "{}" && s != "[]" && s != "null";
    }
    if (data->is_object()) return !data->members().empty();
    if (data->is_array()) return !data->items().empty();
    return false;
}

inline size_t operbox_own_count(const mj::Value& ev_details) {
    const mj::Value* inner = data_event_inner(ev_details);
    if (!inner || !inner->is_object()) return 0;
    auto* own = inner->find("own_opers");
    return (own && own->is_array()) ? own->items().size() : 0;
}

inline bool should_accept_data_event(const std::string& what, const mj::Value& ev_details,
                                     const mj::Value* existing) {
    if (what != "DepotInfo" && what != "OperBoxInfo") return true;
    const mj::Value* inner = data_event_inner(ev_details);
    if (auto* done = inner && inner->is_object() ? inner->find("done") : nullptr;
        done && (done->is_bool() || done->is_number()) && !done->as_bool()) {
        return false;  // 中间进度事件不覆盖/不落盘，只收最终结果
    }
    if (what == "DepotInfo") {
        if (!depot_data_meaningful(ev_details))
            return !(existing && depot_data_meaningful(*existing));
        return true;
    }
    if (operbox_own_count(ev_details) == 0)
        return !(existing && operbox_own_count(*existing) > 0);
    return true;
}

struct ExecutorEntry {
    std::string id;
    std::string kind;          // maa | maaend
    std::string label;
    std::string account_id;
    std::string core_id;
    std::string emulator_id;
    bool enabled = true;
    double created_at = 0;
    mj::Value config = mj::Value::object();   // worker 配置
    mj::Value connect = mj::Value::object();  // 用户覆盖的连接参数（持久化）

    // 运行时（不持久化）
    std::shared_ptr<WorkerClient> worker;
    mj::Value catalog = mj::Value::array();      // 目录缓存
    mj::Value catalog_groups = mj::Value::array(); // 官方预置任务分组缓存
    mj::Value catalog_presets = mj::Value::array(); // MaaEnd 官方任务预设队列缓存
    double catalog_ts = 0;                       // 目录缓存时间戳
    mj::Value status_cache = mj::Value::object();// 状态缓存
    double status_ts = 0;                        // 状态缓存时间戳

    mj::Value to_json() const {
        mj::Value v = mj::Value::object();
        v.set("id", id);
        v.set("kind", kind);
        v.set("label", label);
        v.set("account_id", account_id);
        v.set("core_id", core_id);
        if (!emulator_id.empty()) v.set("emulator_id", emulator_id);
        v.set("enabled", enabled);
        v.set("created_at", created_at);
        if (connect.is_object() && !connect.members().empty()) v.set("connect", connect);
        return v;
    }
    static ExecutorEntry from_json(const mj::Value& v) {
        ExecutorEntry e;
        e.id = v.get_str("id", "");
        e.kind = v.get_str("kind", "");
        e.label = v.get_str("label", "");
        e.account_id = v.get_str("account_id", "");
        e.core_id = v.get_str("core_id", "");
        e.emulator_id = v.get_str("emulator_id", "");
        e.enabled = v.get_bool("enabled", true);
        e.created_at = v.get_int("created_at", 0);
        if (auto* c = v.find("connect"); c && c->is_object()) e.connect = *c;
        return e;
    }
};

class Hub {
public:
    explicit Hub(mj::Value config, bool full_runtime = true, bool background = true)
        : config_(std::move(config)), full_runtime_(full_runtime) {
        std::string state_dir = util::data_sub("state");
        util::ensure_dir(state_dir);
        emulators_ = std::make_unique<EmulatorManager>(state_dir,
                                                       EmulatorManager::default_emulators_root());
        emulators_->load();
        if (!full_runtime_) {
            settings_ = std::make_unique<SettingsStore>(state_dir);
            load_executors(); // Binding and deletion need metadata only, not worker/core setup.
            return;
        }
        accounts_ = std::make_unique<AccountStore>(state_dir);
        cores_ = std::make_unique<CoreManager>(state_dir,
                                               CoreManager::default_cores_root());
        settings_ = std::make_unique<SettingsStore>(state_dir);
        load_executors(background);
        load_task_params();
        load_schedules();
        load_smart_state();
        load_llm_config();
        if (background) {
            sched_thread_ = std::thread([this] { scheduler_loop(); });
            resource_thread_ = std::thread([this] { game_resources_loop(); });
        }
    }

    ~Hub() {
        if (!full_runtime_) return;
        // 通知执行线程退出，唤醒调度器，再并行关停 worker（让阻塞中的 RPC 立刻返回）
        util::trace("hub dtor begin");
        stopping_ = true;
        sched_cv_.notify_all();
        stop_execution();
        if (resource_thread_.joinable()) resource_thread_.join();
        std::vector<std::thread> stops;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            for (auto& kv : executors_) {
                auto w = kv.second.worker;
                if (!w) continue;
                util::trace("hub dtor shutdown " + kv.second.kind + " " + kv.first);
                stops.emplace_back([w] { w->shutdown(); });
            }
        }
        for (auto& t : stops) t.join();
        util::trace("hub dtor workers stopped");
        // 调度器只通过 dispatch_sequence 派发异步任务，不会阻塞在长任务上，且由 sched_cv_ 唤醒，可安全 join
        if (sched_thread_.joinable()) {
            sched_thread_.join();
            util::trace("hub dtor sched joined");
        }
        // 所有 worker 已停，正在运行的序列线程的 RPC 均已解除阻塞，全部 join 避免悬空 this
        std::vector<std::thread> to_join;
        {
            std::lock_guard<std::mutex> lk(tp_mtx_);
            for (auto& st : seq_threads_) {
                if (st.thread.joinable()) to_join.push_back(std::move(st.thread));
            }
            seq_threads_.clear();
        }
        for (auto& t : to_join) {
            if (t.joinable()) t.join();
        }
        if (exec_thread_.joinable()) {
            exec_thread_.join();
        }
        // r24：800ms 节流窗口内被挡住、尚未落盘的 task-params 尾写在退出前 flush
        //（防退出丢尾）。worker 已全部停止，这里只剩确定性的收尾写，不再拖慢关闭。
        {
            std::lock_guard<std::mutex> lk(tp_mtx_);
            if (tp_pending_) tp_needs_flush_ = true;
        }
        if (tp_needs_flush_) {
            util::trace("hub dtor flush task-params");
            flush_task_params();
        }
        util::trace("hub dtor end");
    }

    static std::string expected_game_for_kind(const std::string& kind) {
        if (kind == "maa") return "arknights";
        if (kind == "maaend") return "endfield";
        if (kind == "src") return "starrail";
        return "";
    }

    static std::string device_key_from(const ExecutorEntry& e, const std::string& managed_serial = "") {
        if (!managed_serial.empty()) return "adb:" + managed_serial;
        if ((e.kind == "maa" || e.kind == "maaend" || e.kind == "src") &&
            e.config.get_path_str("connect.mode", "win32") == "adb") {
            const std::string addr = e.config.get_path_str("adb.address", "");
            if (!addr.empty()) return "adb:" + addr;
            return "exec:" + e.id;
        }
        return "win32:" + e.kind;
    }

    // 各 kind 的默认连接方式：
    //   MAA / StarRailCopilot —— 默认 ADB，但地址留空，避免新建/未绑定执行器
    //                            静态缓存并误连其他执行器正在使用的模拟器。
    //   MaaEnd —— 官方 Win32-Front：ScreenDC 截图 + Seize 前台输入（取自官方运行日志）
    static mj::Value default_connect(const std::string& kind) {
        mj::Value conn = mj::Value::object();
        if (kind == "maa" || kind == "src") {
            conn.set("mode", "adb");
            conn.set("config", "General");
            if (kind == "maa") conn.set("touch_mode", "maatouch");
            return conn;
        }
        conn.set("mode", "win32");
        conn.set("screencap_method", 32);   // ScreenDC
        conn.set("mouse_method", 1);        // Seize
        conn.set("keyboard_method", 1);     // Seize
        return conn;
    }

    // ================================================================ 执行器
    std::vector<ExecutorEntry> executors() const {
        std::lock_guard<std::mutex> lk(mtx_);
        std::vector<ExecutorEntry> out;
        for (auto& kv : executors_) out.push_back(kv.second);
        // map 按 id 迭代 = 按随机十六进制排，左列顺序会随机；
        // 按创建时间稳定排，ids[0] 默认选中才可预期
        std::sort(out.begin(), out.end(), [](const ExecutorEntry& a, const ExecutorEntry& bb) {
            return a.created_at != bb.created_at ? a.created_at < bb.created_at
                                                   : a.id < bb.id;
        });
        return out;
    }

    bool get_executor(const std::string& id, ExecutorEntry& out) const {
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = executors_.find(id);
        if (it == executors_.end()) return false;
        out = it->second;
        return true;
    }

    // 为新建执行器一次性写入默认任务队列、顺序、勾选与参数（仅在该执行器尚无记录时写入）。
    static mj::Value default_task_params_for(const std::string& kind,
                                             const std::string& account_id = "") {
        mj::Value tasks = mj::Value::object();
        if (kind == "maa") {
            mj::Value su = mj::Value::object();
            su.set("client_type", "Official");
            su.set("start_game_enabled", true);
            su.set("account_name_set", !account_id.empty());
            tasks.set("StartUp", std::move(su));

            mj::Value rc = mj::Value::object();
            rc.set("times", (int64_t)4);
            rc.set("refresh", true);
            rc.set("confirm_3", true);
            rc.set("confirm_4", true);
            rc.set("confirm_5", true);
            rc.set("confirm_6", false);
            rc.set("select_tags", "5;4;3");
            tasks.set("Recruit", std::move(rc));

            mj::Value inf = mj::Value::object();
            inf.set("mode", (int64_t)0);
            inf.set("drones_idx", (int64_t)0);
            inf.set("dorm_threshold", (int64_t)30);
            for (int k = 0; k < (int)kFacilityCount; ++k)
                inf.set("facility_" + std::to_string(k), true);
            inf.set("dorm_trust", true);
            inf.set("reception_message_board", true);
            inf.set("reception_clue_exchange", true);
            tasks.set("Infrast", std::move(inf));

            mj::Value fg = mj::Value::object();
            fg.set("stage", "");
            fg.set("series", (int64_t)-1);
            fg.set("times", (int64_t)-1);
            fg.set("medicine", (int64_t)0);
            fg.set("stone", (int64_t)0);
            fg.set("report_to_penguin", false);
            tasks.set("Fight", std::move(fg));

            mj::Value ml = mj::Value::object();
            ml.set("visit_friends", true);
            ml.set("shopping", true);
            ml.set("only_buy_discount", true);
            ml.set("reserve_max_credit", (int64_t)300);
            ml.set("buy_first_str", "招聘许可");
            ml.set("blacklist_str", "加急许可");
            tasks.set("Mall", std::move(ml));

            mj::Value aw = mj::Value::object();
            aw.set("award", true);
            aw.set("mail", true);
            aw.set("orundum", true);
            aw.set("special_access", true);
            aw.set("recruit", false);
            aw.set("mining", false);
            aw.set("sign_in_event", false);
            tasks.set("Award", std::move(aw));
        } else if (kind == "src") {
            mj::Value fb = mj::Value::object();
            fb.set("redemption_code", false);
            tasks.set("Freebies", std::move(fb));
        }
        return tasks;
    }

    void seed_executor_defaults(const std::string& exec_id, const std::string& kind,
                                const std::string& account_id = "") {
        if (exec_id.empty()) return;
        std::vector<std::string> queue, checked;
        if (kind == "maa") {
            queue = { "StartUp", "Recruit", "Infrast", "Fight", "Mall", "Award" };
            checked = queue;
        } else if (kind == "src") {
            queue = { "Start", "Dungeon", "DailyQuest", "BattlePass",
                      "Assignment", "Freebies", "Weekly", "DataUpdate", "Ornament" };
            checked = { "Start", "Dungeon", "DailyQuest", "BattlePass",
                        "Assignment", "Freebies", "Weekly" };
        } else {
            return; // maaend 依赖核心预设 DailyFull，在预设就绪后铺设
        }
        auto write_if_absent = [&](const std::string& filename, const std::vector<std::string>& items) {
            const std::string path = util::data_sub("state") + "\\" + filename;
            mj::Value obj = mj::Value::object();
            std::string raw;
            if (util::read_file(path, raw)) {
                mj::Value parsed;
                if (mj::try_parse(raw, parsed) && parsed.is_object()) obj = std::move(parsed);
            }
            if (obj.find(exec_id)) return;
            mj::Value arr = mj::Value::array();
            for (const auto& s : items) arr.push(s);
            obj.set(exec_id, std::move(arr));
            const std::string tmp = path + ".tmp";
            if (util::write_file(tmp, mj::Value::dump_pretty(obj)))
                MoveFileExW(util::utf8_to_wide(tmp).c_str(),
                            util::utf8_to_wide(path).c_str(),
                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        };
        write_if_absent("task-lists.json", queue);
        write_if_absent("task-order.json", queue);
        write_if_absent("task-checks.json", checked);

        mj::Value defs = default_task_params_for(kind, account_id);
        if (defs.is_object() && !defs.members().empty()) {
            std::lock_guard<std::mutex> lk(tp_mtx_);
            if (task_params_.find(exec_id) == task_params_.end()
                || task_params_[exec_id].empty()) {
                auto& dst = task_params_[exec_id];
                for (auto& t : defs.members()) {
                    if (!t.second.is_object()) continue;
                    for (auto& kv : t.second.members()) dst[t.first][kv.first] = kv.second;
                }
                last_tp_save_ = GetTickCount64();
                tp_pending_ = false;
                save_task_params_locked();
            }
        }
    }

    // 创建执行器：kind + label + account + core（core 为空用默认核心）。
    // 失败原因写进 last_executor_error()，界面据此提示，不再一律报“没有可用核心”。
    std::string create_executor(const std::string& kind, const std::string& label,
                                const std::string& account_id = "",
                                const std::string& core_id = "") {
        last_exec_error_.clear();
        CoreInfo core;
        if (!core_id.empty()) {
            if (!cores_->get(core_id, core)) {
                last_exec_error_ = "核心不存在: " + core_id;
                return "";
            }
        } else {
            core = cores_->default_core(kind);
        }
        if (core.id.empty()) {
            last_exec_error_ = "没有可用核心，请先下载或导入核心";
            return "";
        }

        ExecutorEntry e;
        e.id = "exec-" + util::random_hex(6);
        e.kind = kind;
        e.label = label.empty() ? (kind == "maa" ? "MAA 实例"
                                 : (kind == "maaend" ? "MaaEnd 实例" : "StarRailCopilot 实例")) : label;
        e.account_id = account_id;
        e.core_id = core.id;
        e.created_at = util::now_sec();
        e.config = build_worker_config(e);

        {
            std::lock_guard<std::mutex> lk(mtx_);
            ensure_exec_state_loaded();
            auto staged = executors_;
            if (!staged.emplace(e.id, e).second) {
                last_exec_error_ = "执行器 id 冲突，请重试";
                return "";
            }
            std::string err;
            if (!persist_executors_locked(staged, err)) {
                last_exec_error_ = err;
                return "";
            }
            executors_.emplace(e.id, e);
        }
        seed_executor_defaults(e.id, e.kind, e.account_id);
        rebind_schedules();
        // 不在这里 spawn：由 start_all() 统一并行启动。
        return e.id;
    }

    // 最近一次执行器写操作失败的原因（成功时清空）。
    const std::string& last_executor_error() const { return last_exec_error_; }

    bool remove_executor(const std::string& id) {
        std::shared_ptr<WorkerClient> old;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            ensure_exec_state_loaded();
            auto it = executors_.find(id);
            if (it == executors_.end()) return false;
            auto staged = executors_;
            staged.erase(id);
            std::string err;
            if (!persist_executors_locked(staged, err)) return false;
            old = it->second.worker;
            executors_.erase(it);
        }
        // Worker 回调需要 mtx_，在锁外关停。
        if (old) old->shutdown();
        CoreManager::remove_tree(cores_->cores_root() + "\\executors\\" + id);
        rebind_schedules();
        return true;
    }

    bool update_executor(const std::string& id, const mj::Value& patch) {
        std::string err;
        return update_executor(id, patch, mj::Value::object(), err);
    }

    // 模拟器页是单选：替换当前全部绑定，空 executor_id 表示全部解绑。
    // 其它入口仍可共享一个设备；切换绑定会中断受影响 worker 的任务，
    // 解绑后执行器恢复原来的连接参数，仍可能连到同一个物理设备。
    bool set_emulator_binding(const std::string& emu_id, const std::string& executor_id,
                              std::string& err) {
        err.clear();
        std::map<std::string, ExecutorEntry> changes;
        std::vector<std::string> restart;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            ensure_exec_state_loaded();
            EmulatorInstance inst;
            if (emu_id.empty()) { err = "请输入模拟器实例 ID"; return false; }
            if (!emulators_->get_current(emu_id, inst, err)) return false;
            if (!executor_id.empty()) {
                auto it = executors_.find(executor_id);
                if (it == executors_.end()) {
                    err = "执行器不存在: " + executor_id;
                    return false;
                }
                if (!validate_emulator_binding_locked(it->second, emu_id, err)) return false;
            }
            for (const auto& kv : executors_) {
                const auto& entry = kv.second;
                if (!executor_id.empty() && kv.first == executor_id) {
                    if (entry.emulator_id == emu_id) continue;
                    changes.emplace(kv.first, entry).first->second.emulator_id = emu_id;
                } else if (entry.emulator_id == emu_id) {
                    auto& unbound = changes.emplace(kv.first, entry).first->second;
                    clear_stale_managed_connect_locked(unbound, emu_id);
                    unbound.emulator_id.clear();
                }
            }
            if (!commit_executor_edits_locked(changes, restart, err)) return false;
        }
        for (const auto& worker_id : restart) restart_worker(worker_id);
        reconcile_follow_emulators();
        return true;
    }

    // 编辑执行器时一次性保存属性和连接设置；省略 emulator_id 不改变绑定。
    bool update_executor(const std::string& id, const mj::Value& patch,
                         const mj::Value& connect_patch, std::string& err) {
        err.clear();
        if (!patch.is_object() || !connect_patch.is_object()) {
            err = "执行器配置格式错误";
            return false;
        }
        std::map<std::string, ExecutorEntry> changes;
        std::vector<std::string> restart;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            ensure_exec_state_loaded();
            auto it = executors_.find(id);
            if (it == executors_.end()) {
                err = "执行器不存在: " + id;
                return false;
            }
            auto next = it->second;
            if (patch.has("label")) next.label = patch.get_str("label", next.label);
            if (patch.has("account_id")) {
                const std::string aid = patch.get_str("account_id", "");
                if (!aid.empty()) {
                    Account bind_acc;
                    if (!accounts_ || !accounts_->get(aid, bind_acc)) {
                        err = "账号不存在: " + aid;
                        return false;
                    }
                    if (bind_acc.game != next.kind) {
                        err = "账号游戏类型与执行器不匹配（仅可绑定同游戏账号）";
                        return false;
                    }
                }
                next.account_id = aid;
            }
            if (patch.has("enabled")) next.enabled = patch.get_bool("enabled", true);
            if (auto* binding = patch.find("emulator_id")) {
                if (!binding->is_string()) {
                    err = "模拟器绑定格式错误";
                    return false;
                }
                const auto& emu_id = binding->as_string();
                if (emu_id != next.emulator_id) {
                    if (!emu_id.empty()) {
                        if (!validate_emulator_binding_locked(it->second, emu_id, err)) return false;
                        for (const auto& kv : executors_) {
                            if (kv.first != id && kv.second.emulator_id == emu_id) {
                                err = "该模拟器已绑定其他执行器，请在模拟器页更换绑定";
                                return false;
                            }
                        }
                    } else if (!next.emulator_id.empty()) {
                        clear_stale_managed_connect_locked(next, next.emulator_id, &connect_patch);
                    }
                    next.emulator_id = emu_id;
                }
            }
            for (const auto& kv : connect_patch.members()) next.connect.set(kv.first, kv.second);
            if (mj::Value::dump(next.to_json()) == mj::Value::dump(it->second.to_json())) return true;
            changes.emplace(id, std::move(next));
            if (!commit_executor_edits_locked(changes, restart, err)) return false;
        }
        rebind_schedules();
        for (const auto& worker_id : restart) restart_worker(worker_id);
        reconcile_follow_emulators();
        return true;
    }

    // 不解绑、不改定时。与绑定写入共享本进程锁及跨进程锁。
    bool remove_emulator(const std::string& id, std::string& err) {
        err.clear();
        if (id.empty()) { err = "请输入模拟器实例 ID"; return false; }
        std::lock_guard<std::mutex> lk(mtx_);
        ExecutorFileLock disk_lock;
        if (!disk_lock) { err = "无法锁定执行器配置，请稍后重试"; return false; }
        auto reject_binding = [&](const ExecutorEntry& e) {
            if (e.emulator_id != id) return false;
            err = "模拟器已绑定执行器 " + e.id + "，请先解绑";
            return true;
        };
        for (const auto& kv : executors_) if (reject_binding(kv.second)) return false;
        std::string bytes;
        bool exists = false;
        mj::Value disk;
        if (!read_executor_file(bytes, exists, disk)) {
            err = "无法核验磁盘上的执行器绑定，已取消删除";
            return false;
        }
        for (const auto& item : disk.items()) {
            if (reject_binding(ExecutorEntry::from_json(item))) return false;
        }
        return emulators_->remove(id, err);
    }

    void sync_executors_to_latest_core(const std::string& kind) {
        CoreInfo latest = cores_->default_core(kind);
        if (latest.id.empty() || latest.path.empty()) return;
        std::vector<std::string> ids;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            for (const auto& kv : executors_) {
                if (kv.second.kind == kind) ids.push_back(kv.first);
            }
        }
        for (const auto& id : ids) {
            std::shared_ptr<WorkerClient> old;
            {
                std::lock_guard<std::mutex> lk(mtx_);
                auto it = executors_.find(id);
                if (it == executors_.end()) continue;
                old = it->second.worker;
                it->second.worker.reset();
            }
            if (old) old->shutdown();
            cores_->sync_executor_core(id, kind, /*force=*/true);
            {
                std::lock_guard<std::mutex> lk(mtx_);
                auto it = executors_.find(id);
                if (it == executors_.end()) continue;
                auto staged = executors_;
                auto& next = staged.at(id);
                next.core_id = latest.id;
                next.config = build_worker_config(next);
                next.catalog = mj::Value::array();
                next.catalog_groups = mj::Value::array();
                next.catalog_presets = mj::Value::array();
                next.catalog_ts = 0;
                std::string err;
                if (persist_executors_locked(staged, err)) it->second = std::move(next);
            }
        }
        for (const auto& id : ids) {
            spawn_worker(id);
        }
    }

    bool ensure_worker(const std::string& id) {
        if (auto w = worker_of(id); w && w->alive()) return true;
        spawn_worker(id);
        auto w = worker_of(id);
        return w && w->alive();
    }

    // 覆盖某执行器的连接参数（mode / adb_path / touch_mode / mouse_method …）并重启其 worker
    bool update_executor_connect(const std::string& id, const mj::Value& patch) {
        std::string err;
        return update_executor(id, mj::Value::object(), patch, err);
    }

    // ================================================================ 执行器操作
    bool connect_executor(const std::string& id) {
        ExecutorEntry cur;
        if (!get_executor(id, cur)) return false;
        FollowGate::Connection connection(cur.emulator_id.empty() ? nullptr : follow_gate_for(cur.emulator_id));
        // MAA / MaaEnd / StarRailCopilot 都走 adb 控制器；MaaEnd 多挂 resource_adb，SRC 由桥接脚本执行
        if (cur.kind == "maa" || cur.kind == "maaend" || cur.kind == "src") {
            if (!cur.emulator_id.empty()) {
                auto log_emu = [&](const std::string& msg) {
                    AdapterEvent ev;
                    ev.app = cur.kind;
                    ev.source = "hub";
                    ev.category = "emulator";
                    ev.what = msg;
                    ev.raw = msg;
                    on_worker_event(id, ev);
                };
                EmulatorInstance inst;
                if (!emulators_ || !emulators_->get(cur.emulator_id, inst)) {
                    util::trace("[emu] " + id + " not found: " + cur.emulator_id);
                    log_emu("托管模拟器不存在: " + cur.emulator_id);
                    return false;
                }
                if (cur.config.get_path_str("connect.managed_emulator_id", "") != cur.emulator_id ||
                    cur.config.get_path_str("connect.mode", "") != "adb" ||
                    cur.config.get_path_str("adb.address", "") != inst.adb_serial() ||
                    cur.config.get_path_str("adb.adb_path", "") != emulators_->adb_path() ||
                    bound_executor_for_emulator(cur.emulator_id) != id) {
                    util::trace("[emu] " + id + " binding config stale: emu=" + cur.emulator_id
                                + " mode=" + cur.config.get_path_str("connect.mode", "")
                                + " addr=" + cur.config.get_path_str("adb.address", "")
                                + " want=" + inst.adb_serial());
                    log_emu("托管模拟器连接配置已失效，请重新绑定: " + cur.emulator_id);
                    return false;
                }
                log_emu("正在检查托管模拟器: " + inst.name + " (" + inst.adb_serial() + ")");
                const auto wait_s = cur.config.get_path_int("connect.emulator_wait_sec", 120);
                std::string err;
                const double emu_t0 = util::now_sec();
                const bool emu_ok = emulators_->start(cur.emulator_id, err, (int)std::clamp<int64_t>(wait_s, 30, 300));
                const int emu_ms = (int)((util::now_sec() - emu_t0) * 1000.0);
                if (!emu_ok) {
                    // 拉起失败必须落 trace：此前只写内存事件，事后无从追查原因
                    util::trace("[emu] " + id + " ensure failed " + std::to_string(emu_ms) + "ms: " + err);
                    log_emu("托管模拟器未就绪: " + err);
                    return false;
                }
                if (emu_ms >= 2000) util::trace("[emu] " + id + " ensure ok " + std::to_string(emu_ms) + "ms");
                log_emu("托管模拟器已就绪: " + inst.adb_serial());
                if (inst.game == "starrail" || inst.game == "endfield" || inst.game == "arknights") {
                    std::string uerr;
                    if (!ensure_emulator_game_latest(cur.emulator_id, uerr, id))
                        util::trace("[game-update] connect preflight failed " + id + ": " + uerr);
                }
            }
            std::string mode = cur.config.get_path_str("connect.mode", "win32");
            std::string addr = cur.config.get_path_str("adb.address", "");
            auto log_conn_err = [&](const std::string& msg) {
                AdapterEvent ev;
                ev.app = cur.kind;
                ev.source = "hub";
                ev.category = "error";
                ev.what = msg;
                ev.raw = msg;
                on_worker_event(id, ev);
            };
            if (cur.emulator_id.empty() && mode == "adb") {
                if (addr.empty()) {
                    const std::string msg = "未绑定托管模拟器且未填写 ADB 地址，已拒绝连接";
                    util::trace("[exec] connect refused " + id + ": empty adb address");
                    log_conn_err(msg);
                    return false;
                }
                std::string owner_label, emu_name;
                if (adb_owned_by_other_executor(id, addr, owner_label, emu_name)) {
                    const std::string msg = "ADB 地址 " + addr + " 属于已绑定给 " + owner_label +
                                            " 的托管模拟器（" + emu_name + "），已拒绝跨执行器连接";
                    util::trace("[exec] connect refused " + id + ": addr=" + addr +
                                " owned_by=" + owner_label + " emu=" + emu_name);
                    log_conn_err(msg);
                    return false;
                }
            }
            if (mode == "adb" && !addr.empty()) {
                for (const auto& other : executors()) {
                    if (other.id == id) continue;
                    if (other.kind != "maa" && other.kind != "maaend" && other.kind != "src") continue;
                    if (!other.emulator_id.empty()) continue;
                    if (other.config.get_path_str("connect.mode", "win32") != "adb") continue;
                    if (other.config.get_path_str("adb.address", "") != addr) continue;
                    if (!running_task_of(other.id).empty()) continue;
                    if (worker_of(other.id)) disconnect_executor(other.id);
                }
            }
        }
        // 连接超时 60s（原 180s 太长：期间 backend 线程被独占，
        // 用户其他点击全部排队，表现为界面"死机"）。
        // 启用自动拉起模拟器或托管模拟器时追加启动等待预算，否则 worker 还在等、hub 已判失败。
        int64_t timeout_ms = 60000;
        {
            bool emu = false;
            if (const mj::Value* v = cur.config.find_path("connect.emulator_launch")) {
                emu = (v->is_bool() && v->as_bool()) || (v->is_int() && v->as_int(0) != 0);
            }
            if (emu || !cur.emulator_id.empty()) {
                int64_t wait_s = cur.config.get_path_int("connect.emulator_wait_sec", 90);
                if (wait_s < 10) wait_s = 10;
                if (wait_s > 300) wait_s = 300;
                timeout_ms = 60000 + wait_s * 1000;
            }
        }
        // 启动/连接失败自动重试：失败后立即重试（不退避）最多 2 次，总耗时不超过
        // 原有连接超时预算；明确的配置/身份/权限错误不重试。
        const StartupRetryPolicy policy;
        const ULONGLONG deadline = GetTickCount64() + (ULONGLONG)timeout_ms;
        std::string last_why = "no detail";
        for (int attempt = 1; attempt <= policy.max_attempts; ++attempt) {
            if (!ensure_worker(id)) {
                last_why = "worker unavailable";
                util::trace("[exec] connect attempt " + std::to_string(attempt) + "/"
                            + std::to_string(policy.max_attempts) + " failed " + id + ": " + last_why);
                if (attempt >= policy.max_attempts) break;
                if ((int64_t)deadline - (int64_t)GetTickCount64() <= 500) break;
                // 启动失败不退避：立即重试。
                continue;
            }
            ExecutorEntry latest;
            if (!get_executor(id, latest) || !latest.worker ||
                latest.emulator_id != cur.emulator_id) return false;
            auto w = latest.worker;
            if (!w) { last_why = "worker unavailable"; continue; }
            const int64_t left = (int64_t)deadline - (int64_t)GetTickCount64();
            if (attempt > 1 && left < 500) break;
            const int64_t call_timeout = attempt == 1 ? timeout_ms : (std::max<int64_t>)(left, 500);
            mj::Value r;
            const bool connected = w->call("connect", mj::Value::object(), (int)call_timeout, r);
            if (connected) {
                connection.connected();
                if (attempt > 1)
                    util::trace("[exec] connect retry succeeded " + id + " attempt="
                                + std::to_string(attempt) + "/" + std::to_string(policy.max_attempts));
                return true;
            }
            std::string why = r.get_str("last_error", "");
            if (why.empty()) why = "worker connect failed/timeout";
            last_why = why;
            util::trace("[exec] connect attempt " + std::to_string(attempt) + "/"
                        + std::to_string(policy.max_attempts) + " failed " + id + ": " + why);
            if (startup_error_permanent(why) || attempt >= policy.max_attempts) break;
            if ((int64_t)deadline - (int64_t)GetTickCount64() <= 500) break;
            // 启动失败不退避：立即重试。
        }
        util::trace("[exec] connect failed " + id + ": " + last_why);
        return false;
    }

    void disconnect_executor(const std::string& id) {
        auto w = worker_of(id);
        if (!w) return;
        mj::Value r;
        w->call("disconnect", mj::Value::object(), 30000, r);
    }

    bool stop_executor(const std::string& id) {
        auto w = worker_of(id);
        if (!w) return false;
        mj::Value r;
        return w->call("stop", mj::Value::object(), 60000, r);
    }

    // UI「停止」按钮：同时打断运行中的多任务序列与当前核心任务
    bool request_stop_executor(const std::string& id) {
        {
            std::lock_guard<std::mutex> lk(tp_mtx_);
            exec_stop_flags_.insert(id);
        }
        return stop_executor(id);
    }

    // 任一执行器是否处于运行/序列执行中（供锁屏等完成后动作互斥判定）
    bool any_executor_busy(const std::string& exclude_id = "") const {
        std::lock_guard<std::mutex> lk(tp_mtx_);
        for (auto& kv : running_task_) {
            if (!exclude_id.empty() && kv.first == exclude_id) continue;
            if (!kv.second.empty()) return true;
        }
        for (auto& id : seq_running_) {
            if (!exclude_id.empty() && id == exclude_id) continue;
            return true;
        }
        return false;
    }

    mj::Value executor_status(const std::string& id, double ttl_sec = 0.4) {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            auto it = executors_.find(id);
            if (it != executors_.end() && it->second.status_cache.is_object()
                && util::now_sec() - it->second.status_ts < ttl_sec) {
                return it->second.status_cache;
            }
        }
        auto w = worker_of(id);
        if (!w) return mj::Value::object();
        mj::Value r;
        if (w->call("status", mj::Value::object(), 15000, r)) {
            std::lock_guard<std::mutex> lk(mtx_);
            auto it = executors_.find(id);
            if (it != executors_.end()) {
                it->second.status_cache = r;
                it->second.status_ts = util::now_sec();
            }
            return r;
        }
        return mj::Value::object();
    }

    // 任务目录：带 TTL 缓存（目录极少变化，避免每次快照都做大 JSON 管道往返）
    mj::Value executor_catalog(const std::string& id, double ttl_sec = 30.0) {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            auto it = executors_.find(id);
            if (it != executors_.end() && it->second.catalog.is_array()
                && !it->second.catalog.items().empty()
                && util::now_sec() - it->second.catalog_ts < ttl_sec) {
                return it->second.catalog;
            }
        }
        auto w = worker_of(id);
        if (!w) return mj::Value::array();
        mj::Value r;
        if (w->call("tasks", mj::Value::object(), 15000, r) && r.is_array()) {
            std::lock_guard<std::mutex> lk(mtx_);
            auto it = executors_.find(id);
            if (it != executors_.end()) {
                it->second.catalog = r;
                it->second.catalog_ts = util::now_sec();
            }
            return r;
        }
        return mj::Value::array();
    }

    // 官方预置任务分组（MaaEnd 的 interface.json group）：同样按目录 TTL 缓存
    mj::Value executor_task_groups(const std::string& id, double ttl_sec = 30.0) {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            auto it = executors_.find(id);
            if (it != executors_.end() && it->second.catalog_groups.is_array()
                && !it->second.catalog_groups.items().empty()
                && util::now_sec() - it->second.catalog_ts < ttl_sec) {
                return it->second.catalog_groups;
            }
        }
        auto w = worker_of(id);
        if (!w) return mj::Value::array();
        mj::Value r;
        if (w->call("task_groups", mj::Value::object(), 15000, r) && r.is_array()) {
            std::lock_guard<std::mutex> lk(mtx_);
            auto it = executors_.find(id);
            if (it != executors_.end()) it->second.catalog_groups = r;
            return r;
        }
        return mj::Value::array();
    }

    // MaaEnd 官方任务预设队列（tasks/preset/*.json）：按目录 TTL 缓存
    mj::Value executor_task_presets(const std::string& id, double ttl_sec = 30.0) {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            auto it = executors_.find(id);
            if (it != executors_.end() && it->second.catalog_presets.is_array()
                && !it->second.catalog_presets.items().empty()
                && util::now_sec() - it->second.catalog_ts < ttl_sec) {
                return it->second.catalog_presets;
            }
        }
        auto w = worker_of(id);
        if (!w) return mj::Value::array();
        mj::Value r;
        if (w->call("task_presets", mj::Value::object(), 15000, r) && r.is_array()) {
            std::lock_guard<std::mutex> lk(mtx_);
            auto it = executors_.find(id);
            if (it != executors_.end()) {
                it->second.catalog_presets = r;
                it->second.catalog_ts = util::now_sec();
            }
            return r;
        }
        return mj::Value::array();
    }

    // 无头核对 entry + pipeline_override 的构造：只走映射，不连设备、不 post。
    // MaaEnd 的展示名/option 建模全靠这层，本地没游戏也能把 50 个任务全过一遍。
    mj::Value probe_override(const std::string& id, const std::string& task,
                             const mj::Value& params) {
        executor_catalog(id, 0.0);      // worker 里的 routes_ 要先建好
        auto w = worker_of(id);
        if (!w) return mj::Value::object();
        mj::Value req = mj::Value::object();
        req.set("task", task);
        req.set("params", params);
        mj::Value r;
        if (!w->call("override", req, 15000, r)) return mj::Value::object();
        return r;
    }

    static std::string task_base_name(const std::string& key) {
        size_t pos = key.find('#');
        return pos == std::string::npos ? key : key.substr(0, pos);
    }

    static mj::Value resolve_once_params(const mj::Value& in) {
        if (!in.is_object()) return in;
        mj::Value out = mj::Value::object();
        std::vector<std::string> once_keys;
        for (auto& kv : in.members()) {
            if (kv.first.rfind("__once_", 0) == 0) {
                if (kv.second.as_bool(false)) once_keys.push_back(kv.first.substr(7));
                continue;
            }
            out.set(kv.first, kv.second);
        }
        for (auto& k : once_keys) out.set(k, mj::Value(true));
        return out;
    }

    // 仅这两个复合项不是 MaaCore 的任务类型。其它类型由已安装核心决定。
    static bool maa_panel_task(const std::string& name) {
        const auto base = task_base_name(name);
        return base == "UserDataUpdate" || base == "DepotMaintain";
    }

    // nullptr 表示可执行（含可展开的更新数据）。与面板一样，未勾选即关闭。
    static const char* maa_panel_skip_reason(const std::string& task, const mj::Value& params) {
        if (!maa_panel_task(task)) return nullptr;
        if (task_base_name(task) != "UserDataUpdate") return "暂未支持，已跳过";
        const auto p = resolve_once_params(params);
        if (const auto* interval = p.find("trigger_interval"); interval && interval->as_double(-1) != 0)
            return "暂不支持触发间隔，已跳过；请将间隔设为 0";
        if (!p.get_bool("update_oper_box", false) && !p.get_bool("update_depot", false))
            return "未勾选干员或仓库识别，已跳过";
        return nullptr;
    }

    struct MaaPanelNotice {
        std::string exec_id, task, message;
        bool skipped;
    };

    // 只改本次执行副本。先保留显式识别的位置与参数，再在复合项原位补缺。
    static std::vector<MaaPanelNotice> expand_maa_steps(std::vector<PlanStep>& steps) {
        if (std::none_of(steps.begin(), steps.end(), [](const PlanStep& s) {
                return s.kind == "maa" && maa_panel_task(s.task);
            })) return {};
        std::set<std::pair<std::string, std::string>> scans;
        for (auto& s : steps) {
            if (s.kind != "maa") continue;
            s.task = task_base_name(s.task);
            if (s.task == "OperBox" || s.task == "Depot") scans.emplace(s.exec_id, s.task);
        }
        std::vector<MaaPanelNotice> notices;
        std::vector<PlanStep> out;
        out.reserve(steps.size());
        for (auto& s : steps) {
            if (s.kind != "maa" || !maa_panel_task(s.task)) {
                out.push_back(std::move(s));
                continue;
            }
            if (const char* why = maa_panel_skip_reason(s.task, s.params)) {
                const auto p = resolve_once_params(s.params);
                bool covered = s.task == "UserDataUpdate" && !p.get_bool("update_depot", false)
                    && !p.get_bool("update_oper_box", false) && (!p.has("trigger_interval") || p.find("trigger_interval")->as_double(-1) == 0)
                    && scans.count({s.exec_id, "Depot"}) && scans.count({s.exec_id, "OperBox"});
                notices.push_back({s.exec_id, s.task, covered ? "无额外子项，沿用已选识别任务" : why, !covered});
                continue;
            }
            const auto p = resolve_once_params(s.params);
            auto add = [&](const char* name) {
                if (!scans.emplace(s.exec_id, name).second) return;
                PlanStep child = s;
                child.task = name;
                child.params = mj::Value::object();
                out.push_back(std::move(child));
            };
            if (p.get_bool("update_oper_box", false)) add("OperBox");
            if (p.get_bool("update_depot", false)) add("Depot");
            notices.push_back({s.exec_id, s.task, "已合并到识别队列，以识别结果为准", false});
        }
        steps.swap(out);
        return notices;
    }

    // 把 UI 面板的辅助键转换为 MaaCore/MaaEnd 真实参数名
    // （面板用更友好的键，下发前在此归一化）
    static mj::Value normalize_task_params(const std::string& kind,
                                           const std::string& task,
                                           const mj::Value& in_raw) {
        mj::Value in = resolve_once_params(in_raw);
        mj::Value out = in;
        if (kind != "maa") return out;
        auto num = [&](const std::string& k, int def) -> int64_t {
            auto* v = in.find(k);
            return (v && v->is_number()) ? v->as_int() : def;
        };
        auto boolean = [&](const std::string& k, bool def) -> bool {
            auto* v = in.find(k);
            return (v && (v->is_bool() || v->is_number())) ? v->as_bool() : def;
        };
        if (task == "Fight") {
            if (in.find("use_medicine") && !boolean("use_medicine", false)) {
                out.set("medicine", (int64_t)0);
            }
            if (in.find("use_stone") && !boolean("use_stone", false)) {
                out.set("stone", (int64_t)0);
            }
            if ((in.find("perform_battles") && !boolean("perform_battles", false))
                || (in.find("times") && num("times", 0) < 0)) {
                out.set("times", (int64_t)2147483647);
            }
            if (boolean("assigned_material", false)) {
                std::string item = in.get_str("drop_item", "");
                int64_t qty = num("drop_quantity", 1);
                if (!item.empty() && qty > 0) {
                    static const std::map<std::string, std::string> kMatIds = {
                        { "\xe5\x9b\xba\xe6\xba\x90\xe5\xb2\xa9", "30012" },
                        { "\xe5\x9b\xba\xe6\xba\x90\xe5\xb2\xa9\xe7\xbb\x84", "30013" },
                        { "\xe6\x8f\x90\xe7\xba\xaf\xe6\xba\x90\xe5\xb2\xa9", "30014" },
                        { "\xe7\xb3\x96\xe7\xbb\x84", "30023" },
                        { "\xe8\x81\x9a\xe9\x85\xb8\xe9\x85\xaf\xe7\xbb\x84", "30033" },
                        { "\xe5\xbc\x82\xe9\x93\x81\xe7\xbb\x84", "30043" },
                        { "\xe9\x85\xae\xe5\x87\x9d\xe9\x9b\x86\xe7\xbb\x84", "30053" },
                        { "\xe5\x85\xa8\xe6\x96\xb0\xe8\xa3\x85\xe7\xbd\xae", "30063" },
                        { "\xe6\x89\xad\xe8\xbd\xac\xe9\x86\x87", "30073" },
                        { "\xe8\xbd\xbb\xe9\x94\xb0\xe7\x9f\xbf", "30083" },
                        { "\xe7\xa0\x94\xe7\xa3\xa8\xe7\x9f\xb3", "30093" },
                        { "RMA70-12", "30103" },
                        { "\xe5\x87\x9d\xe8\x83\xb6", "31013" },
                        { "\xe7\x82\xbd\xe5\x90\x88\xe9\x87\x91", "31023" },
                        { "\xe6\x99\xb6\xe4\xbd\x93\xe5\x85\x83\xe4\xbb\xb6", "31033" },
                        { "\xe5\x8d\x8a\xe8\x87\xaa\xe7\x84\xb6\xe6\xba\xb6\xe5\x89\x82", "31043" },
                        { "\xe5\x8c\x96\xe5\x90\x88\xe5\x88\x87\xe5\x89\x8a\xe6\xb6\xb2", "31053" },
                        { "\xe8\xbd\xac\xe8\xb4\xa8\xe7\x9b\x90\xe7\xbb\x84", "31063" },
                        { "\xe6\x95\xb0\xe6\x8d\xae\xe5\xa2\x9e\xe8\xa1\xa5\xe6\x9d\xa1", "mod_update_token_1" },
                        { "\xe6\x95\xb0\xe6\x8d\xae\xe5\xa2\x9e\xe8\xa1\xa5\xe4\xbb\xaa", "mod_update_token_2" },
                    };
                    auto mit = kMatIds.find(item);
                    std::string id_or_name = (mit != kMatIds.end()) ? mit->second : item;
                    mj::Value drops = mj::Value::object();
                    drops.set(id_or_name, qty);
                    out.set("drops", std::move(drops));
                }
            }
        }
        auto split_tokens = [](const std::string& s, const char* delims) {
            mj::Value arr = mj::Value::array();
            std::string cur;
            for (size_t i = 0; i <= s.size(); ++i) {
                char ch = (i < s.size()) ? s[i] : delims[0];
                if (std::strchr(delims, ch)) {
                    size_t l = 0, r = cur.size();
                    while (l < r && cur[l] == ' ') ++l;
                    while (r > l && cur[r - 1] == ' ') --r;
                    if (r > l) arr.push(cur.substr(l, r - l));
                    cur.clear();
                } else {
                    cur += ch;
                }
            }
            return arr;
        };
        if (task == "OperProgress") {
            if (auto* ops = in.find("operators"); ops && ops->is_string()) {
                out.set("operators", split_tokens(ops->as_string(), ";\n"));
            }
        }
        if (task == "SwitchTheme") {
            if (auto* themes = in.find("themes"); themes && themes->is_string()) {
                out.set("themes", split_tokens(themes->as_string(), ";\n"));
            }
        }
        if (task == "Infrast") {
            // mode: 0默认 / 10000自定义 / 20000轮换
            int m = (int)num("mode", 0);
            out.set("mode", (int64_t)(m == 1 ? 10000 : m == 2 ? 20000 : 0));
            if (m == 1) {
                std::string cf = in.get_str("custom_infrast_file", "");
                if (!cf.empty()) {
                    out.set("filename", cf);
                } else if (in.find("builtin_plan")) {
                    static const char* kBuiltinFiles[] = {
                        "",
                        "153_layout_3_times_a_day.json",
                        "153_layout_4_times_a_day.json",
                        "243_layout_3_times_a_day.json",
                        "243_layout_4_times_a_day.json",
                        "252_layout_3_times_a_day.json",
                        "333_layout_for_Orundum_3_times_a_day.json"
                    };
                    int bp = (int)num("builtin_plan", 0);
                    if (bp > 0 && bp < 7 && out.get_str("filename", "").empty()) {
                        out.set("filename", std::string(kBuiltinFiles[bp]));
                    }
                }
            }
            // drones: 索引 -> MAA 字符串（与面板 drones_idx / config_import kDrones 同序）
            static_assert(kDroneCount == sizeof(kDrones) / sizeof(kDrones[0]),
                          "kDrones 表与 kDroneCount 数量不一致");
            if (in.find("drones_idx")) {
                int d = (int)num("drones_idx", 0);
                if (d < 0 || d >= (int)kDroneCount) d = 0;
                out.set("drones", std::string(kDrones[d]));
            }
            // 面板「换班设施」8 个勾选 + 可选自定义顺序 facility_order -> 核心 facility 数组
            std::vector<int> order;
            bool seen[kFacilityCount] = {};
            if (auto* fo = in.find("facility_order"); fo && fo->is_array()) {
                for (auto& el : fo->items()) {
                    int idx = (int)el.as_int(-1);
                    if (idx >= 0 && idx < (int)kFacilityCount && !seen[idx]) {
                        seen[idx] = true;
                        order.push_back(idx);
                    }
                }
            }
            for (int k = 0; k < (int)kFacilityCount; ++k) if (!seen[k]) order.push_back(k);

            bool touched = false;
            mj::Value fac = mj::Value::array();
            for (int k : order) {
                std::string key = "facility_" + std::to_string(k);
                if (!in.find(key)) continue;
                touched = true;
                if (boolean(key, false)) fac.push(kFacility[k]);
            }
            if (touched) out.set("facility", std::move(fac));
            if (in.find("dorm_trust")) out.set("dorm_trust_enabled", boolean("dorm_trust", false));
            if (in.find("dorm_filter_not_stationed")) {
                out.set("dorm_notstationed_enabled", boolean("dorm_filter_not_stationed", false));
            }
            if (auto* ft = in.find("fiammetta_targets"); ft && ft->is_string() && !ft->as_string().empty()) {
                out.set("fiammetta_targets", split_tokens(ft->as_string(), ";,"));
            }
            if (out.has("filename") && out.get_str("filename", "").empty()) {
                out.members().erase("filename");
            }
            if (out.has("fiammetta_targets") && out["fiammetta_targets"].is_array()
                && out["fiammetta_targets"].items().empty()) {
                out.members().erase("fiammetta_targets");
            }
        }
        if (task == "Recruit") {
            // confirm_3..6 -> confirm 数组；select_tags -> select 数组
            mj::Value confirm = mj::Value::array();
            mj::Value select = mj::Value::array();
            for (int lv = 3; lv <= 6; ++lv) {
                std::string k = "confirm_" + std::to_string(lv);
                if (boolean(k, false)) confirm.push((int64_t)lv);
            }
            mj::Value tag_strs = split_tokens(in.get_str("select_tags", ""), ";,");
            for (auto& s : tag_strs.items()) {
                try { select.push((int64_t)std::stoi(s.as_string())); } catch (...) {}
            }
            out.set("confirm", std::move(confirm));
            out.set("select", std::move(select));
        }
        if (task == "Mall") {
            std::string bl = in.get_str("blacklist_str", "");
            if (!bl.empty()) out.set("blacklist", split_tokens(bl, ";,"));
            std::string bf = in.get_str("buy_first_str", "");
            if (!bf.empty()) out.set("buy_first", split_tokens(bf, ";,"));
        }
        if (task == "Roguelike") {
            static const char* kTh[] = {
                "Phantom", "Mizuki", "Sami", "Sarkaz", "JieGarden", "BlackFlow"
            };
            if (auto* v = in.find("theme"); v && v->is_number()) {
                int idx = (int)v->as_int(2);
                if (idx < 0 || idx >= 6) idx = 2;
                out.set("theme", std::string(kTh[idx]));
            }
            static const char* kSq[] = {
                "\xe6\x8c\x87\xe6\x8c\xa5\xe5\x88\x86\xe9\x98\x9f",
                "\xe9\x9b\x86\xe7\xbe\xa4\xe5\x88\x86\xe9\x98\x9f",
                "\xe5\x90\x8e\xe5\x8b\xa4\xe5\x88\x86\xe9\x98\x9f",
                "\xe7\x9f\x9b\xe5\xa4\xb4\xe5\x88\x86\xe9\x98\x9f"
            };
            if (auto* v = in.find("squad"); v && v->is_number()) {
                int idx = (int)v->as_int(0);
                if (idx >= 0 && idx < 4) out.set("squad", std::string(kSq[idx]));
            }
            if (auto* v = in.find("mode"); v && v->is_number()) {
                int64_t m = v->as_int(0);
                if (m == 2) out.set("mode", (int64_t)4);      // 刷开局
                else if (m == 3) out.set("mode", (int64_t)6); // 月度小队
            }
            int64_t lim = num("start_times_limit", 0);
            if (lim > 0 && (!in.find("starts_count") || num("starts_count", -1) >= 2147483647 || num("starts_count", 0) < 0)) {
                out.set("starts_count", lim);
            } else if (in.find("starts_count") && num("starts_count", 0) < 0) {
                out.set("starts_count", (int64_t)2147483647);
            }
        }
        if (task == "Reclamation") {
            static const char* kRaTh[] = { "Tales", "Fire" };
            if (auto* v = in.find("theme"); v && v->is_number()) {
                int idx = (int)v->as_int(0);
                if (idx < 0 || idx >= 2) idx = 0;
                out.set("theme", std::string(kRaTh[idx]));
            }
            if (auto* tc = in.find("tools_to_craft"); tc && tc->is_string()) {
                out.set("tools_to_craft", split_tokens(tc->as_string(), ";,"));
            }
        }
        if (task == "OperBox") {
            for (auto* k : { "update_all", "update_elite", "update_level", "update_skill",
                             "update_module", "update_potential", "target_oper",
                             "target_elite", "target_level", "target_skill" }) {
                out.members().erase(k);
            }
        }
        if (task == "Copilot") {
            std::string cf = in.get_str("copilot_file", "");
            if (!cf.empty() && in.get_str("filename", "").empty()) out.set("filename", cf);
            if (out.has("stage_name") && out.get_str("stage_name", "").empty()) {
                out.members().erase("stage_name");
            }
            if (out.has("support_unit_name") && out.get_str("support_unit_name", "").empty()) {
                out.members().erase("support_unit_name");
            }
            // 多作业模式：catalog 默认值可能补出空 filename；MaaCore 只要发现 filename 键就走单文件分支
            if ((out.has("copilot_list") || out.has("list")) && out.get_str("filename", "").empty()) {
                out.members().erase("filename");
            }
        }
        if (task == "Custom") {
            if (auto* v = in.find("task_names"); v && v->is_string()) {
                out.set("task_names", split_tokens(v->as_string(), ",;"));
            }
            // MaaCore Custom 的小游戏参数（event_shop / auto_raise_potential）必须放在 params 子对象里
            mj::Value cp = out.has("params") && out["params"].is_object()
                ? out["params"] : mj::Value::object();
            if (auto* eb = in.find("event_shop_blacklist"); eb && eb->is_string() && !eb->as_string().empty()) {
                mj::Value es = cp.has("event_shop") && cp["event_shop"].is_object()
                    ? cp["event_shop"] : mj::Value::object();
                es.set("blacklist", split_tokens(eb->as_string(), ";,"));
                cp.set("event_shop", std::move(es));
            }
            if (auto* es_in = in.find("event_shop"); es_in && es_in->is_object()) {
                cp.set("event_shop", *es_in);
            }
            if (in.find("use_normal_token")) {
                mj::Value arp = cp.has("auto_raise_potential") && cp["auto_raise_potential"].is_object()
                    ? cp["auto_raise_potential"] : mj::Value::object();
                arp.set("use_normal_token", boolean("use_normal_token", false));
                cp.set("auto_raise_potential", std::move(arp));
            }
            if (auto* arp_in = in.find("auto_raise_potential"); arp_in && arp_in->is_object()) {
                cp.set("auto_raise_potential", *arp_in);
            }
            out.members().erase("event_shop_blacklist");
            out.members().erase("event_shop");
            out.members().erase("use_normal_token");
            out.members().erase("auto_raise_potential");
            if (cp.is_object() && !cp.members().empty()) out.set("params", std::move(cp));
        }
        if (task == "StartUp" || task == "CloseDown") {
            std::string ct;
            if (auto* v = in.find("client_type")) {
                if (v->is_number() && !v->is_bool()) {
                    int idx = (int)v->as_int(0);
                    if (idx < 0 || idx >= (int)kClientCount) idx = 0;
                    ct = kClients[idx];
                } else if (v->is_string()) {
                    ct = v->as_string();
                }
            }
            bool known = std::any_of(std::begin(kClients), std::end(kClients), [&](const char* k) {
                return ct == k;
            });
            if (!known) ct = "Official";
            out.set("client_type", ct);
        }
        return out;
    }

    // MaaCore 会校验任务参数：缺 required 字段时 AsstAppendTask 直接返回 0
    // （实测 StartUp 只给 {"account_name":...} 会被拒）。面板打开时已用 catalog
    // 的 default 预填，但 seq / 计划 / 从没配置过的任务拿到的是空参数，这里兜底补齐。
    static mj::Value fill_defaults(const mj::Value& catalog, const std::string& task,
                                   const mj::Value& in) {
        mj::Value out = in.is_object() ? in : mj::Value::object();
        if (!catalog.is_array()) return out;
        auto it = std::find_if(catalog.items().begin(), catalog.items().end(), [&](const mj::Value& t) {
            return t.get_str("name", "") == task;
        });
        if (it != catalog.items().end()) {
            auto* ps = it->find("params");
            if (ps && ps->is_array()) {
                for (auto& p : ps->items()) {
                    std::string key = p.get_str("name", "");
                    if (key.empty() || out.has(key) || !p.has("default")) continue;
                    out.set(key, p["default"]);
                }
            }
        }
        return out;
    }

    int64_t run_on_executor(const std::string& id, const std::string& task,
                            const mj::Value& params) {
        auto w = worker_of(id);
        if (!w) return 0;
        ExecutorEntry e;
        if (!get_executor(id, e)) return 0;
        mj::Value catalog;
        if (e.kind == "maa") {
            catalog = executor_catalog(id);
            if (maa_panel_task(task)) {
                util::trace("[exec] rejected unsupported MAA task: " + id + " " + task);
                return 0;
            }
        }
        Account acc;
        bool has_acc = false;
        if (!e.account_id.empty()) has_acc = accounts_->get(e.account_id, acc);
        static const std::vector<std::string> aware_tasks = { "StartUp", "CloseDown", "AccountSwitch" };
        bool is_aware = std::find(aware_tasks.begin(), aware_tasks.end(), task) != aware_tasks.end();
        if (e.kind == "src") catalog = executor_catalog(id);
        mj::Value filled = (e.kind == "maa" || e.kind == "src")
            ? fill_defaults(catalog, task, params) : params;
        mj::Value normalized = normalize_task_params(e.kind, task, filled);
        bool allow_acc = !(e.kind == "maa" && task == "StartUp"
                           && normalized.has("account_name_set")
                           && !normalized.get_bool("account_name_set", true));
        mj::Value final_params = (allow_acc && (is_aware || has_acc))
            ? AccountStore::apply_to_task(e.kind, task, normalized, has_acc ? &acc : nullptr)
            : normalized;
        std::string dispatch_task = task;
        if (e.kind == "maa" && task == "Infrast" && final_params.get_int("mode", 0) == 10000) {
            std::string fn = final_params.get_str("filename", "");
            if (!fn.empty() && fn.find('\\') == std::string::npos && fn.find('/') == std::string::npos) {
                std::string inst_dir = e.config.get_str("install_dir", "");
                if (!inst_dir.empty()) {
                    final_params.set("filename", inst_dir + "\\resource\\custom_infrast\\" + fn);
                }
            }
        }
        if (e.kind == "maa" && task == "Copilot") {
            int ct = (int)final_params.get_int("copilot_type", 0);
            if (ct == 1) dispatch_task = "SSSCopilot";
            else if (ct == 2) dispatch_task = "ParadoxCopilot";
            final_params.members().erase("copilot_type");
            final_params.members().erase("copilot_file");
        }
        {
            std::lock_guard<std::mutex> lk(tp_mtx_);
            auto tr = task_result_.find(id);
            if (tr != task_result_.end()) tr->second.erase(task);
            running_task_[id] = task;
        }
        mj::Value req = mj::Value::object();
        req.set("task", dispatch_task);
        req.set("params", final_params);
        mj::Value r;
        bool ok = w->call("run", req, 60000, r);
        if (!ok) {
            std::lock_guard<std::mutex> lk(tp_mtx_);
            running_task_.erase(id);
            return 0;
        }
        int64_t tid = r.get_int("task_id", 0);
        if (has_acc && tid > 0) accounts_->mark_run(e.account_id);
        return tid;
    }

    // ================================================================ 快照
    // 即时快照：只读内存/持久化文件，不做任何 worker 管道往返（毫秒级）。
    // 用于启动首帧——让左侧执行器立刻可见，运行时状态稍后由完整快照补齐。
    mj::Value snapshot_fast() {
        mj::Value v = mj::Value::object();
        std::string today = util::today_str();
        mj::Value execs = mj::Value::array();
        for (auto& e : executors()) {
            mj::Value j = e.to_json();
            j.set("conn", "unknown");
            j.set("run", "idle");
            j.set("version", "");
            j.set("last_error", "");
            j.set("task_count", 0);
            CoreInfo core = cores_->default_core(e.kind);
            if (!core.id.empty()) {
                j.set("core_name", core.name);
                j.set("core_version", core.version);
                j.set("core_dll_version", core.core_ver);
            }
            Account acc;
            if (!e.account_id.empty() && accounts_->get(e.account_id, acc)) {
                j.set("account_label", acc.label);
                j.set("daily_done_today", acc.daily_done_date == today);
            } else {
                j.set("account_label", "");
                j.set("daily_done_today", false);
            }
            execs.push(std::move(j));
        }
        v.set("executors", std::move(execs));
        mj::Value accs = mj::Value::array();
        for (auto& a : accounts_->list()) {
            mj::Value j = a.to_json();
            Account act;
            j.set("is_active", accounts_->active(a.game, act) && act.id == a.id);
            j.set("daily_done_today", a.daily_done_date == today);
            accs.push(std::move(j));
        }
        v.set("accounts", std::move(accs));
        mj::Value cores = mj::Value::array();
        for (auto& c : cores_->list()) cores.push(c.to_json());
        v.set("cores", std::move(cores));
        mj::Value emus = mj::Value::array();
        for (auto& em : emulators_->list()) emus.push(em.to_json());
        v.set("emulators", std::move(emus));
        v.set("emulator_runtime", emulators_->runtime_status().to_json());
        v.set("gpu_devices", gpu_info::snapshot_json());
        v.set("plans", mj::Value::array());
        v.set("events", mj::Value::array());
        v.set("data", mj::Value::object());
        v.set("schedules", schedules_display_snapshot());
        v.set("smart_agent", smart_state_snapshot());
        v.set("settings", settings_->get().to_json());
        return v;
    }

    mj::Value snapshot() {
        mj::Value v = mj::Value::object();
        mj::Value execs = mj::Value::array();
        std::vector<std::string> ids;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            for (auto& kv : executors_) ids.push_back(kv.first);
        }
        std::string today = util::today_str();
        for (auto& id : ids) {
            ExecutorEntry e;
            if (!get_executor(id, e)) continue;
            mj::Value j = e.to_json();
            mj::Value st = executor_status(id);
            j.set("conn", st.get_str("conn", "unknown"));
            j.set("run", st.get_str("run", "idle"));
            j.set("version", st.get_str("version", ""));
            j.set("last_error", st.get_str("last_error", ""));
            j.set("task_count", st.get_int("task_count", 0));
            j.set("game_running", st.get_bool("game_running", false));
            j.set("game_title", st.get_str("game_title", ""));
            j.set("agents_alive", st.get_int("agents_alive", 0));
            j.set("agents_total", st.get_int("agents_total", 0));
            if (st.has("controller")) j.set("controller", st["controller"]);
            Account acc;
            if (!e.account_id.empty() && accounts_->get(e.account_id, acc)) {
                j.set("account_label", acc.label);
                j.set("daily_done_today", acc.daily_done_date == today);
            } else {
                j.set("account_label", "");
                j.set("daily_done_today", false);
            }
            CoreInfo core = cores_->default_core(e.kind);
            if (!core.id.empty()) {
                j.set("core_name", core.name);
                j.set("core_version", core.version);
                j.set("core_dll_version", core.core_ver);
            }
            // 任务目录（后台线程查询，UI 只读快照，绝不阻塞渲染）
            j.set("catalog", executor_catalog(id, 0));
            j.set("task_groups", executor_task_groups(id, 0));
            j.set("task_presets", executor_task_presets(id, 0));
            execs.push(std::move(j));
        }
        v.set("executors", std::move(execs));
        mj::Value accs = mj::Value::array();
        for (auto& a : accounts_->list()) {
            mj::Value j = a.to_json();
            Account act;
            j.set("is_active", accounts_->active(a.game, act) && act.id == a.id);
            j.set("daily_done_today", a.daily_done_date == today);
            accs.push(std::move(j));
        }
        v.set("accounts", std::move(accs));
        mj::Value cores = mj::Value::array();
        for (auto& c : cores_->list()) cores.push(c.to_json());
        v.set("cores", std::move(cores));
        mj::Value emus = mj::Value::array();
        for (auto& em : emulators_->list()) emus.push(em.to_json());
        v.set("emulators", std::move(emus));
        v.set("emulator_runtime", emulators_->runtime_status().to_json());
        v.set("gpu_devices", gpu_info::snapshot_json());
        v.set("plans", plans(50));
        mj::Value evs = mj::Value::array();
        evs.items().reserve(200);
        for (auto& e : recent_events(200)) evs.push(e->to_json());
        v.set("events", std::move(evs));
        mj::Value data = mj::Value::object();
        {
            std::lock_guard<std::mutex> lk(data_mtx_);
            for (auto& kv : data_) data.set(kv.first, kv.second);
        }
        v.set("data", std::move(data));
        v.set("schedules", schedules_display_snapshot());
        v.set("smart_agent", smart_state_snapshot());
        v.set("settings", settings_->get().to_json());
        return v;
    }

    // ================================================================ 事件
    void on_worker_event(const std::string& exec_id, const AdapterEvent& ev) {
        auto he = std::make_shared<HubEvent>();
        he->ts = util::now_sec();
        he->exec_id = exec_id;
        ExecutorEntry e;
        if (get_executor(exec_id, e)) he->exec_label = e.label;
        he->app = ev.app;
        he->source = ev.source;
        he->category = ev.category;
        he->what = ev.what;
        he->task = ev.task;
        he->task_id = ev.task_id;
        // 超限负载只保留紧凑副本；完整 details 仍按 data_keys 最新一份存入 data_（见下）。
        if (ev.raw.size() > kHubEventRawMax)
            slim_event_payload(ev.app, ev.details, ev.raw, he->details, he->raw);
        else {
            he->details = ev.details;
            he->raw = ev.raw;
        }
        {
            std::lock_guard<std::mutex> lk(ev_mtx_);
            he->seq_ = ++event_seq_;
            he->id_ = std::to_string(he->seq_);
            events_.push_back(he);
            if (events_.size() > kHubEventsKeep)
                events_.erase(events_.begin(), events_.begin() + kHubEventsKeep / 2);
        }
        auto it = data_keys().find(ev.what);
        if (it != data_keys().end()) {
            bool stored = false;
            {
                std::lock_guard<std::mutex> lk(data_mtx_);
                mj::Value& slot = data_[exec_id];
                const mj::Value* existing = slot.is_object() ? slot.find(it->second) : nullptr;
                if (should_accept_data_event(ev.what, ev.details, existing)) {
                    slot[it->second] = ev.details;
                    stored = true;
                }
            }
            if (stored) {
                // Depot/OperBox 最终结果立即落盘，避免节流窗口吞掉尾写；其余保持节流。
                if (ev.what == "DepotInfo" || ev.what == "OperBoxInfo") save_state();
                else schedule_save();
            }
        }
        if (!e.id.empty()) update_smart_from_event(exec_id, e.kind, ev.what, ev.details);
    }

    std::vector<std::shared_ptr<HubEvent>> recent_events(int limit = 100,
                                                         const std::string& exec_id = "") {
        std::lock_guard<std::mutex> lk(ev_mtx_);
        std::vector<std::shared_ptr<HubEvent>> out;
        for (auto& e : events_) {
            if (!exec_id.empty() && e->exec_id != exec_id) continue;
            out.push_back(e);
        }
        if ((int)out.size() > limit) out.erase(out.begin(), out.end() - limit);
        return out;
    }

    // 严格按序号取 (after_seq, ...] 的全部事件（突发期间不截断），供 UI 日志历史增量并入。
    std::vector<std::shared_ptr<HubEvent>> events_since(uint64_t after_seq,
                                                        size_t limit = 50000) {
        std::lock_guard<std::mutex> lk(ev_mtx_);
        std::vector<std::shared_ptr<HubEvent>> out;
        for (auto& e : events_)
            if (e->seq_ > after_seq) out.push_back(e);
        if (out.size() > limit) out.erase(out.begin(), out.end() - limit);
        return out;
    }

    // ================================================================ 计划
    mj::Value propose_plan(const std::string& goal, const std::string& planner_name = "") {
        mj::Value snap = snapshot();
        // 目录按 kind 聚合（每种 kind 取一个执行器的目录）
        mj::Value catalog = mj::Value::object();
        {
            std::lock_guard<std::mutex> lk(mtx_);
            std::set<std::string> seen_kinds;
            for (auto& kv : executors_) {
                if (seen_kinds.count(kv.second.kind)) continue;
                auto w = kv.second.worker;
                if (!w) continue;
                mj::Value r;
                if (w->call("tasks", mj::Value::object(), 15000, r) && r.is_array()) {
                    catalog.set(kv.second.kind, r);
                    seen_kinds.insert(kv.second.kind);
                }
            }
        }
        Plan plan;
        bool use_heur = (planner_name == "heuristic")
                     || (planner_name.empty() && (!settings_->get().llm_enabled || llm_cfg_.api_key.empty()));
        if (use_heur) {
            HeuristicPlanner hp;
            plan = hp.plan(goal, snap, catalog);
        } else {
            LlmPlanner lp(llm_cfg_, HeuristicPlanner{}, &llm_proxy_);
            plan = lp.plan(goal, snap, catalog, accounts_json());
        }
        {
            std::lock_guard<std::mutex> lk(plans_mtx_);
            plans_.push_back(plan);
            if (plans_.size() > 50) plans_.erase(plans_.begin());
        }
        schedule_save();
        return plan.to_json();
    }

    // 顺序跑一串任务（每个一次 run，等空闲再下一个），同步执行。
    // 设备联调 / 无头流程用；params 取各任务已保存的面板参数。
    // 规范任务序（MAA 原生语义）：StartUp 恒第一（先拉起游戏），中段按官方日常链
    // Recruit→Infrast→Fight→Mall→Award 全序排列（与用户 TaskQueue 常见顺序一致），
    // CloseDown 恒最后；未识别任务保持相对次序、排在中段之后。
    // maaend 的关游任务（CloseGamePC / 安卓端 CloseGame）同理排最后（先跑游戏内任务再关游戏）。
    // 背景：task-lists.json 由 std::set 字典序落盘（app_window save_task_list），
    // 不重排会变成 Award->Fight->...->StartUp，首任务找不到游戏直接失败；
    // 只提 StartUp/压 CloseDown 又会让 Award 抢在 Fight 前，与官方语义不符。
    static std::vector<std::string> canonical_task_order(const std::string& kind,
                                                         std::vector<std::string> tasks) {
        if (tasks.size() < 2) return tasks;
        if (kind == "maa") {
            static const char* kMaa[] = { "StartUp", "Recruit", "Infrast", "Fight",
                                          "Mall", "Award" };
            auto rank_of = [&](const std::string& t) -> int {
                std::string base = task_base_name(t);
                if (base == "CloseDown") return 100;
                for (int i = 0; i < 6; ++i)
                    if (base == kMaa[i]) return i;
                return 50;   // 未知任务：中段之后、CloseDown 之前
            };
            std::stable_sort(tasks.begin(), tasks.end(),
                             [&](const std::string& a, const std::string& b) {
                                 return rank_of(a) < rank_of(b);
                             });
            return tasks;
        }
        if (kind == "maaend") {
            auto rank_of = [&](const std::string& t) -> int {
                const std::string base = task_base_name(t);
                if (base == "LaunchGamePC" || base == "StartGame" || base == "StartGamePC") return 0;
                if (base == "CloseGamePC" || base == "CloseGame") return 100;
                return 50;
            };
            std::stable_sort(tasks.begin(), tasks.end(),
                             [&](const std::string& a, const std::string& b) {
                                 return rank_of(a) < rank_of(b);
                             });
            return tasks;
        }
        if (kind == "src") {
            auto rank_of = [&](const std::string& t) -> int {
                const std::string base = task_base_name(t);
                if (base == "Start") return 0;
                if (base == "Stop") return 100;
                return 50;
            };
            std::stable_sort(tasks.begin(), tasks.end(),
                             [&](const std::string& a, const std::string& b) {
                                 return rank_of(a) < rank_of(b);
                             });
            return tasks;
        }
        return tasks;
    }

    // 「完成后关游」追加的任务名。MAA 用 CloseDown；MaaEnd 在 ADB 托管模拟器上必须用
    // 安卓端 CloseGame（CloseGamePC 是主机端动作，只会去结束主机 Endfield.exe 进程），
    // 未绑模拟器的 Win32 执行器才用 CloseGamePC。
    static std::string close_game_task_for(const ExecutorEntry& e) {
        if (e.kind == "maa") return "CloseDown";
        if (e.kind == "src") return "Stop";
        if (e.config.get_path_str("connect.mode", "") == "adb") return "CloseGame";
        return "CloseGamePC";
    }

    static void set_saved_maaend_close_mode(ExecutorEntry& e, bool managed) {
        e.config["connect"]["mode"] = managed ? "adb" : e.connect.get_str("mode", "win32");
    }

    std::string run_task_sequence(const std::string& exec_id,
                                  std::vector<std::string> tasks) {
        struct SeqGuard {
            Hub* h;
            std::string id;
            bool owns = false;
            SeqGuard(Hub* hub, std::string exec) : h(hub), id(std::move(exec)) {
                std::lock_guard<std::mutex> lk(h->tp_mtx_);
                owns = h->seq_running_.insert(id).second;
                // 新序列开始即清掉上一次「停止」留下的信号，否则整串会在第一步前被当作 stopped。
                if (owns) h->exec_stop_flags_.erase(id);
            }
            ~SeqGuard() {
                if (owns) {
                    std::lock_guard<std::mutex> lk(h->tp_mtx_);
                    h->seq_running_.erase(id);
                }
            }
        } seq_guard(this, exec_id);

        ExecutorEntry e;
        if (!get_executor(exec_id, e)) return "no-executor";
        tasks = canonical_task_order(e.kind, std::move(tasks));
        Plan plan;
        plan.id = "cli-" + util::random_hex(6);
        plan.ts = util::now_sec();
        plan.planner = "cli";
        plan.goal = "cli sequence";
        for (auto& t : tasks) {
            PlanStep s;
            s.exec_id = exec_id;
            s.kind = e.kind;
            s.exec_label = e.label;
            s.task = task_base_name(t);
            s.params = task_params(exec_id, t);
            plan.steps.push_back(std::move(s));
        }
        if (plan.steps.empty()) return "empty";
        {
            std::lock_guard<std::mutex> lk(plans_mtx_);
            plans_.push_back(plan);
            if (plans_.size() > 50) plans_.erase(plans_.begin());
        }
        stop_flag_ = false;
        exec_worker(plan);   // 同步：CLI 直接等整串跑完
        std::string status = "failed";
        {
            std::lock_guard<std::mutex> lk(plans_mtx_);
            auto it = std::find_if(plans_.begin(), plans_.end(), [&](const Plan& p) { return p.id == plan.id; });
            if (it != plans_.end()) status = it->status;
        }
        return status;
    }

    // 异步派发按 UI 顺序（task_order_）编排的单执行器任务串（Link Start! / 从此处运行），
    // 不阻塞 UI / backend_loop，逐项汇报运行中/完成状态，并在正常完成后回调收尾动作。
    bool dispatch_ui_sequence(const std::string& exec_id,
                              std::vector<std::pair<std::string, mj::Value>> steps,
                              bool auto_reload = false,
                              std::function<void(const std::string&)> on_done = nullptr) {
        if (stopping_ || exec_id.empty() || steps.empty()) return false;
        ExecutorEntry e;
        if (!get_executor(exec_id, e)) return false;
        // MAA 目录默认把关游排在作战前。每次唤醒开启新段，关游只移到本段末尾。
        if (e.kind == "maa" && steps.size() > 1) {
            auto first = steps.begin();
            for (auto it = first; ; ++it) {
                if (it != steps.end() && task_base_name(it->first) != "StartUp") continue;
                std::stable_partition(first, it, [](const auto& step) {
                    return task_base_name(step.first) != "CloseDown";
                });
                if (it == steps.end()) break;
                first = it + 1;
            }
        }
        {
            std::lock_guard<std::mutex> lk(tp_mtx_);
            if (!seq_running_.insert(exec_id).second) return false;
            exec_stop_flags_.erase(exec_id);
            ++active_seq_count_;
        }
        Plan plan;
        plan.id = "ui-" + util::random_hex(6);
        plan.ts = util::now_sec();
        plan.planner = "ui";
        plan.goal = "ui queue";
        for (auto& st : steps) {
            PlanStep s;
            s.exec_id = exec_id;
            s.kind = e.kind;
            s.exec_label = e.label;
            s.task = st.first;
            s.params = std::move(st.second);
            plan.steps.push_back(std::move(s));
        }
        {
            std::lock_guard<std::mutex> lk(plans_mtx_);
            plans_.push_back(plan);
            if (plans_.size() > 50) {
                auto evict = std::find_if(plans_.begin(), plans_.end(), [](const Plan& p) {
                    return p.status != "running" && p.status != "pending";
                });
                if (evict != plans_.end()) plans_.erase(evict);
            }
        }
        auto done_flag = std::make_shared<std::atomic<bool>>(false);
        std::thread thr([this, exec_id, plan = std::move(plan), auto_reload,
                         on_done = std::move(on_done), done_flag]() mutable {
            std::string status = "failed";
            try {
                exec_worker(plan, auto_reload);
                {
                    std::lock_guard<std::mutex> lk(plans_mtx_);
                    auto it = std::find_if(plans_.begin(), plans_.end(),
                                           [&](const Plan& p) { return p.id == plan.id; });
                    if (it != plans_.end()) status = it->status;
                }
            } catch (const std::exception& ex) {
                util::trace("[ui-seq] exception: " + std::string(ex.what()));
            } catch (...) {
                util::trace("[ui-seq] unknown exception");
            }
            {
                std::lock_guard<std::mutex> lk(tp_mtx_);
                seq_running_.erase(exec_id);
                exec_stop_flags_.erase(exec_id);
                if (active_seq_count_ > 0) --active_seq_count_;
            }
            seq_cv_.notify_all();
            if (on_done && !stopping_) on_done(status);
            done_flag->store(true, std::memory_order_release);
        });
        track_seq_thread(std::move(thr), std::move(done_flag));
        return true;
    }

    // 异步派发单执行器任务串（调度器与「启动后直接运行」共用），
    // 不阻塞 scheduler_loop 的 10s tick，也不让多执行器互相延迟。
    bool dispatch_sequence(const std::string& exec_id, std::vector<std::string> tasks,
                           std::string schedule_id = std::string()) {
        if (stopping_ || exec_id.empty() || tasks.empty()) return false;
        {
            std::lock_guard<std::mutex> lk(tp_mtx_);
            if (!seq_running_.insert(exec_id).second) return false;
            // 调度/启动序列同样以新一次派发为准：清掉旧的停止信号（force_start 先停后跑时，
            // 旧序列已退出才走到这里）。
            exec_stop_flags_.erase(exec_id);
            ++active_seq_count_;
        }
        auto done_flag = std::make_shared<std::atomic<bool>>(false);
        std::thread thr([this, exec_id, tasks = std::move(tasks), schedule_id = std::move(schedule_id),
                         done_flag]() mutable {
            std::string st = "failed";
            try {
                st = run_task_sequence(exec_id, std::move(tasks));
                util::trace("[sched] " + exec_id + " -> " + st);
            } catch (const std::exception& e) {
                util::trace("[sched] async seq exception: " + std::string(e.what()));
            } catch (...) {
                util::trace("[sched] async seq unknown exception");
            }
            if (!schedule_id.empty() && !stopping_) mark_schedule_result(schedule_id, st);
            {
                std::lock_guard<std::mutex> lk(tp_mtx_);
                seq_running_.erase(exec_id);
                exec_stop_flags_.erase(exec_id);
                if (active_seq_count_ > 0) --active_seq_count_;
            }
            seq_cv_.notify_all();
            done_flag->store(true, std::memory_order_release);
        });
        track_seq_thread(std::move(thr), std::move(done_flag));
        return true;
    }

    // 「启动后直接运行」：按 state\task-lists.json 异步拉起所有已启用且有任务串的执行器。
    void run_startup_tasks() {
        if (stopping_) return;
        mj::Value lists = mj::Value::object();
        std::string content;
        if (!util::read_file(util::data_sub("state") + "\\task-lists.json", content)
            || !mj::try_parse(content, lists) || !lists.is_object()) {
            return;
        }
        for (auto& e : executors()) {
            if (!e.enabled) continue;
            auto* lst = lists.find(e.id);
            if (!lst || !lst->is_array() || lst->items().empty()) continue;
            std::vector<std::string> tasks;
            for (auto& t : lst->items()) {
                std::string name = t.as_string();
                if (!name.empty()) tasks.push_back(name);
            }
            if (!tasks.empty()) dispatch_sequence(e.id, std::move(tasks));
        }
    }

    // 统一读取某执行器勾选/展示列表（state\task-lists.json）
    std::vector<std::string> load_exec_task_list(const std::string& exec_id,
                                                 const mj::Value* lists_cache = nullptr) const {
        mj::Value local;
        const mj::Value* src = lists_cache;
        if (!src) {
            std::string content;
            if (util::read_file(util::data_sub("state") + "\\task-lists.json", content)
                && mj::try_parse(content, local) && local.is_object()) {
                src = &local;
            }
        }
        std::vector<std::string> tasks;
        if (!src || !src->is_object()) return tasks;
        auto* lst = src->find(exec_id);
        if (!lst || !lst->is_array()) return tasks;
        for (auto& t : lst->items()) {
            std::string name = t.as_string();
            if (!name.empty()) tasks.push_back(name);
        }
        return tasks;
    }

    // 合并导入的调度条目（GUI 导入按钮与 CLI import 共用）。
    // 按 id 或 exec_id+\x1f+source 去重：同键覆盖（保留已记录的 last_run_* / 强制启动等），新键追加。
    void merge_schedules(const mj::Value& incoming_entries) {
        if (!incoming_entries.is_array() || incoming_entries.items().empty()) return;
        auto exec_list = executors();
        std::lock_guard<std::mutex> lk(sched_mtx_);
        if (!schedules_.has("entries") || !schedules_["entries"].is_array())
            schedules_.set("entries", mj::Value::array());
        for (mj::Value in : incoming_entries.items()) {
            normalize_schedule_entry(in, exec_list);
            std::string key = in.get_str("exec_id", "") + "\x1f" + in.get_str("source", "");
            std::string in_id = in.get_str("id", "");
            bool replaced = false;
            mj::Value& cur = schedules_["entries"];
            if (cur.is_array()) {
                for (auto& ex : cur.items()) {
                    bool match = (!in_id.empty() && ex.get_str("id", "") == in_id)
                              || (!in.get_str("source", "").empty()
                                  && (ex.get_str("exec_id", "") + "\x1f" + ex.get_str("source", "") == key));
                    if (!match) continue;
                    std::string old_id = ex.get_str("id", "");
                    std::string lrd = ex.get_str("last_run_date", "");
                    std::string lrt = ex.get_str("last_run_time", "");
                    mj::Value lrs = ex.find("last_run_slots") ? *ex.find("last_run_slots") : mj::Value();
                    bool fs = ex.get_bool("force_start", false);
                    bool cg = ex.get_bool("close_game_after", false);
                    ex = in;
                    if (!old_id.empty()) ex.set("id", old_id);
                    if (!lrd.empty()) ex.set("last_run_date", lrd);
                    if (!lrt.empty()) ex.set("last_run_time", lrt);
                    if (lrs.is_array() && !lrs.items().empty()) ex.set("last_run_slots", lrs);
                    if (fs) ex.set("force_start", true);
                    if (cg) ex.set("close_game_after", true);
                    replaced = true;
                    break;
                }
            }
            if (!replaced) schedules_["entries"].push(std::move(in));
        }
        schedules_.set("version", 1);
        save_schedules_locked();
    }

    // 新增或更新一条 AutoHub 统一定时计划（GUI 新建/编辑用）
    bool upsert_schedule(mj::Value entry_in) {
        if (!entry_in.is_object()) return false;
        std::string exec_id = entry_in.get_str("exec_id", "");
        if (exec_id.empty()) return false;
        auto exec_list = executors();
        normalize_schedule_entry(entry_in, exec_list);
        std::string id = entry_in.get_str("id", "");
        std::string kind = entry_in.get_str("kind", "");
        bool need_smart_baseline = false;
        {
            std::lock_guard<std::mutex> lk(sched_mtx_);
            if (!schedules_.has("entries") || !schedules_["entries"].is_array())
                schedules_.set("entries", mj::Value::array());
            auto& arr = schedules_["entries"].items();
            bool updated = false;
            for (auto& ex : arr) {
                if (ex.get_str("id", "") == id) {
                    const bool was_active_smart = ex.get_bool("smart_agent", false)
                                               && ex.get_bool("enabled", true);
                    const bool now_active_smart = entry_in.get_bool("smart_agent", false)
                                               && entry_in.get_bool("enabled", true);
                    const std::string prior_exec = ex.get_str("exec_id", "");
                    need_smart_baseline = now_active_smart
                        && (!was_active_smart || prior_exec != exec_id);
                    // 换了执行器或时段就视为新计划，不沿用旧 last_run_*，
                    // 否则新目标同日到点会被 slot_already_ran 当作已跑而吞掉。
                    const bool same_plan = ex.get_str("exec_id", "") == entry_in.get_str("exec_id", "")
                        && mj::Value::dump(ex.find("times") ? *ex.find("times") : mj::Value())
                           == mj::Value::dump(entry_in.find("times") ? *entry_in.find("times") : mj::Value());
                    std::string lrd = same_plan ? ex.get_str("last_run_date", "") : "";
                    std::string lrt = same_plan ? ex.get_str("last_run_time", "") : "";
                    mj::Value lrs = (same_plan && ex.find("last_run_slots")) ? *ex.find("last_run_slots") : mj::Value();
                    std::string lsr = ex.get_str("last_smart_reason", "");
                    double lsa = 0;
                    if (auto* p = ex.find("last_smart_at"); p && p->is_number()) lsa = p->as_double(0);
                    ex = entry_in;
                    if (!lrd.empty() && ex.get_str("last_run_date", "").empty()) ex.set("last_run_date", lrd);
                    if (!lrt.empty() && ex.get_str("last_run_time", "").empty()) ex.set("last_run_time", lrt);
                    if (lrs.is_array() && !lrs.items().empty() && !ex.has("last_run_slots")) ex.set("last_run_slots", lrs);
                    if (!lsr.empty() && !ex.has("last_smart_reason")) ex.set("last_smart_reason", lsr);
                    if (lsa > 0 && !ex.has("last_smart_at")) ex.set("last_smart_at", lsa);
                    if (kind.empty()) kind = ex.get_str("kind", "");
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                need_smart_baseline = entry_in.get_bool("smart_agent", false)
                                   && entry_in.get_bool("enabled", true);
                arr.push_back(std::move(entry_in));
            }
            schedules_.set("version", 1);
            save_schedules_locked();
        }
        if (need_smart_baseline) initialize_smart_baseline(exec_id, kind);
        return true;
    }

    bool remove_schedule(const std::string& id) {
        if (id.empty()) return false;
        std::lock_guard<std::mutex> lk(sched_mtx_);
        if (!schedules_.has("entries") || !schedules_["entries"].is_array()) return false;
        auto& arr = schedules_["entries"].items();
        size_t before = arr.size();
        arr.erase(std::remove_if(arr.begin(), arr.end(),
                                 [&](const mj::Value& e) { return e.get_str("id", "") == id; }),
                  arr.end());
        if (arr.size() == before) return false;
        save_schedules_locked();
        return true;
    }

    bool toggle_schedule(const std::string& id, bool enabled) {
        if (id.empty()) return false;
        bool found = false;
        bool init_baseline = false;
        std::string init_exec, init_kind;
        {
            std::lock_guard<std::mutex> lk(sched_mtx_);
            if (!schedules_.has("entries") || !schedules_["entries"].is_array()) return false;
            for (auto& e : schedules_["entries"].items()) {
                if (e.get_str("id", "") != id) continue;
                const bool was = e.get_bool("enabled", false);
                e.set("enabled", enabled);
                if (enabled && !was && e.get_bool("smart_agent", false)) {
                    init_baseline = true;
                    init_exec = e.get_str("exec_id", "");
                    init_kind = e.get_str("kind", "");
                }
                save_schedules_locked();
                found = true;
                break;
            }
        }
        if (init_baseline) initialize_smart_baseline(init_exec, init_kind);
        return found;
    }

    bool run_schedule_now(const std::string& id) {
        rebind_schedules();
        mj::Value entry;
        {
            std::lock_guard<std::mutex> lk(sched_mtx_);
            auto* entries = schedules_.find("entries");
            if (!entries || !entries->is_array()) return false;
            for (const auto& e : entries->items()) {
                if (e.get_str("id", "") == id) { entry = e; break; }
            }
        }
        if (!entry.is_object()) return false;
        std::string exec_id = entry.get_str("exec_id", "");
        ExecutorEntry e;
        if (exec_id.empty() || !get_executor(exec_id, e)) return false;
        std::vector<std::string> tasks = schedule_task_list_for(exec_id);
        if (tasks.empty()) return false;
        if (entry.get_bool("close_game_after", false)) {
            std::string close_t = close_game_task_for(e);
            if (std::none_of(tasks.begin(), tasks.end(), [&](const std::string& t) {
                    return task_base_name(t) == close_t;
                })) tasks.push_back(close_t);
        }
        bool force = entry.get_bool("force_start", false);
        bool busy = !running_task_of(exec_id).empty() || is_seq_running(exec_id);
        if (busy && !force) return false;
        if (!ensure_worker(exec_id)) return false;
        if (busy && force) {
            request_stop_executor(exec_id);
            std::thread([this, exec_id, tasks = std::move(tasks)]() mutable {
                for (int i = 0; i < 40 && !stopping_; ++i) {
                    if (running_task_of(exec_id).empty() && !is_seq_running(exec_id)) break;
                    Sleep(150);
                }
                if (!stopping_) dispatch_sequence(exec_id, std::move(tasks));
            }).detach();
            return true;
        }
        return dispatch_sequence(exec_id, std::move(tasks));
    }

    // 记录某次定时触发的最终结果（done/partial/failed/connect-failed/stopped）。
    // 派发时先写 fired 防重入；序列结束后在此覆盖为真实结果，界面才能区分成败。
    void mark_schedule_result(const std::string& schedule_id, const std::string& status) {
        if (schedule_id.empty() || status.empty()) return;
        std::lock_guard<std::mutex> lk(sched_mtx_);
        mj::Value& live = schedules_["entries"];
        if (!live.is_array()) return;
        for (auto& e : live.items()) {
            if (e.get_str("id", "") != schedule_id) continue;
            e.set("last_run_status", status);
            save_schedules_locked();
            return;
        }
    }

    // schedules.json 只读快照（CLI sched-list / GUI 展示用）
    mj::Value schedules_snapshot() const {
        std::lock_guard<std::mutex> lk(sched_mtx_);
        return schedules_;
    }

    // ---------------------------------------------------------------- 智能代理
    // 每执行器的关注数值（理智/调度券等）与触发基线，持久化 state\smart-agent.json
    mj::Value smart_state_snapshot() const {
        std::lock_guard<std::mutex> lk(smart_mtx_);
        return smart_;
    }

    void load_smart_state() {
        std::string content;
        mj::Value v = mj::Value::object();
        if (util::read_file(util::data_sub("state") + "\\smart-agent.json", content)) {
            mj::Value parsed;
            if (mj::try_parse(content, parsed) && parsed.is_object()) v = std::move(parsed);
        }
        if (!v.has("executors") || !v["executors"].is_object())
            v.set("executors", mj::Value::object());
        v.set("version", (int64_t)1);
        std::lock_guard<std::mutex> lk(smart_mtx_);
        smart_ = std::move(v);
    }

    static mj::Value read_task_lists_cache() {
        mj::Value lists = mj::Value::object();
        std::string content;
        if (util::read_file(util::data_sub("state") + "\\task-lists.json", content)
            && mj::try_parse(content, lists) && !lists.is_object()) {
            lists = mj::Value::object();
        }
        return lists;
    }

    static mj::Value smart_snapshot_fields(const mj::Value& entry, const ExecutorEntry* ex,
                                           const std::vector<std::string>& tasks,
                                           const mj::Value& smart_root, const SYSTEMTIME& now,
                                           double now_ts, bool busy_known, bool busy) {
        const std::string exec_id = entry.get_str("exec_id", "");
        std::string kind = entry.get_str("kind", "");
        if (kind.empty() && ex) kind = ex->kind;
        const mj::Value empty_state = mj::Value::object();
        const mj::Value* st = &empty_state;
        if (auto* exs = smart_root.find("executors"); exs && exs->is_object()) {
            if (auto* p = exs->find(exec_id); p && p->is_object()) st = p;
        }
        const smart::Decision d = smart::evaluate(kind, tasks, *st, now, now_ts);
        mj::Value v = mj::Value::object();
        v.set("kind", kind);
        v.set("smart_due", d.due);
        v.set("smart_reason", d.reason);
        v.set("smart_trigger", d.trigger);
        v.set("smart_next_at", d.next_at);
        v.set("smart_next_reason", d.next_reason);
        v.set("smart_summary", d.summary);
        v.set("smart_sanity_current", (int64_t)d.sanity_current);
        v.set("smart_sanity_projected", (int64_t)d.sanity_projected);
        v.set("smart_sanity_max", (int64_t)d.sanity_max);
        v.set("smart_full_at", d.sanity_full_at);
        v.set("smart_tasks_empty", tasks.empty());
        if (kind == "maa" || kind == "maaend") {
            const auto close = ex && entry.get_bool("close_game_after", false)
                ? close_game_task_for(*ex) : std::string();
            const smart::PreviewGate gate{entry.get_bool("enabled", false), ex != nullptr,
                ex && ex->enabled, ex && ex->kind == kind, busy_known && ex != nullptr, busy};
            v.set("sanity_preview", smart::sanity_preview(kind, tasks, *st, d, now_ts, close, gate));
        }
        return v;
    }

    mj::Value smart_eval_fields(const mj::Value& entry, const mj::Value& lists,
                                const mj::Value& smart_root, const SYSTEMTIME& now,
                                double now_ts) const {
        const auto id = entry.get_str("exec_id", "");
        ExecutorEntry ex;
        const bool found = get_executor(id, ex);
        return smart_snapshot_fields(entry, found ? &ex : nullptr, schedule_task_list_for(id, &lists),
            smart_root, now, now_ts, true, found && (!running_task_of(id).empty() || is_seq_running(id)));
    }

    // GUI 快照：为智能代理条目附上当前评估（不打乱/不落盘原条目）
    mj::Value schedules_display_snapshot(const SYSTEMTIME* now_override = nullptr) const {
        mj::Value sched;
        {
            std::lock_guard<std::mutex> lk(sched_mtx_);
            sched = schedules_;
        }
        if (!sched.has("entries") || !sched["entries"].is_array()) return sched;
        bool any_smart = false;
        for (auto& e : sched["entries"].items()) {
            if (e.get_bool("smart_agent", false)) { any_smart = true; break; }
        }
        if (!any_smart) return sched;

        SYSTEMTIME now;
        if (now_override) now = *now_override;
        else GetLocalTime(&now);
        double now_ts = util::now_sec();
        if (now_override) {
            double e = 0;
            if (smart::local_to_epoch(now, e)) now_ts = e;
        }
        mj::Value lists = read_task_lists_cache();
        mj::Value smart_root = smart_state_snapshot();
        for (auto& e : sched["entries"].items()) {
            if (!e.get_bool("smart_agent", false)) continue;
            mj::Value fields = smart_eval_fields(e, lists, smart_root, now, now_ts);
            for (const auto& kv : fields.members()) e.set(kv.first, kv.second);
        }
        return sched;
    }

    // 单个计划条目的智能评估（CLI sched-eval / 测试用）
    mj::Value evaluate_smart_entry(const mj::Value& entry, const SYSTEMTIME* now_override = nullptr) const {
        SYSTEMTIME now;
        if (now_override) now = *now_override;
        else GetLocalTime(&now);
        double now_ts = util::now_sec();
        if (now_override) {
            double e = 0;
            if (smart::local_to_epoch(now, e)) now_ts = e;
        }
        mj::Value lists = read_task_lists_cache();
        mj::Value smart_root = smart_state_snapshot();
        mj::Value out = smart_eval_fields(entry, lists, smart_root, now, now_ts);
        out.set("id", entry.get_str("id", ""));
        out.set("exec_id", entry.get_str("exec_id", ""));
        out.set("label", entry.get_str("label", ""));
        return out;
    }

    void update_smart_from_event(const std::string& exec_id, const std::string& kind,
                                 const std::string& what, const mj::Value& details) {
        if (exec_id.empty() || (kind != "maa" && kind != "maaend")) return;
        std::lock_guard<std::mutex> lk(smart_mtx_);
        auto& st = smart_exec_locked(exec_id, kind);
        if (smart::apply_event(st, kind, what, details, util::now_sec())) save_smart_locked();
    }

    // 新启用智能代理：从当前时刻起算基线，等下一次重置/数值条件
    void initialize_smart_baseline(const std::string& exec_id, const std::string& kind) {
        if (exec_id.empty()) return;
        SYSTEMTIME now;
        GetLocalTime(&now);
        double now_ts = util::now_sec();
        std::lock_guard<std::mutex> lk(smart_mtx_);
        auto& st = smart_exec_locked(exec_id, kind);
        smart::initialize_baseline(st, kind, now, now_ts);
        save_smart_locked();
    }

    mj::Value& smart_exec_locked(const std::string& exec_id, const std::string& kind) {
        if (!smart_.is_object()) smart_ = mj::Value::object();
        if (!smart_.has("executors") || !smart_["executors"].is_object())
            smart_.set("executors", mj::Value::object());
        mj::Value& ex = smart_["executors"];
        if (!ex.has(exec_id) || !ex[exec_id].is_object())
            ex.set(exec_id, mj::Value::object());
        mj::Value& st = ex[exec_id];
        if (!st.has("kind") || !st["kind"].is_string()) {
            if (!kind.empty()) st.set("kind", kind);
        }
        return st;
    }

    void save_smart_locked() {
        if (!smart_.is_object()) smart_ = mj::Value::object();
        smart_.set("version", (int64_t)1);
        util::write_file(util::data_sub("state") + "\\smart-agent.json",
                         mj::Value::dump_pretty(smart_));
    }

    // 到点判定（纯函数，测试直测）：
    // 精确分钟匹配（Core: currentTime == startTime）+ 当日/时段去重 + 星期过滤。
    // 返回命中的时段字符串（"HH:MM"），未命中返回空。
    static std::string schedule_due_slot(const mj::Value& entry, const SYSTEMTIME& st,
                                         const std::string& today) {
        if (!entry.get_bool("enabled", false)) return "";
        if (entry.get_bool("smart_agent", false)) return "";   // 智能代理不走手动时刻
        const int cur_m = (int)st.wHour * 60 + (int)st.wMinute;
        auto match_slot = [&](int h, int m, std::string& slot_out) -> bool {
            if (h < 0 || h > 23 || m < 0 || m > 59) return false;
            if (cur_m != h * 60 + m) return false;
            char buf[6];
            snprintf(buf, sizeof(buf), "%02d:%02d", h, m);
            slot_out = buf;
            return true;
        };
        auto parse_hhmm = [](const std::string& s, int& h, int& m) -> bool {
            size_t col = s.find(':');
            if (col == std::string::npos || col == 0 || col + 1 >= s.size()) return false;
            try {
                h = std::stoi(s.substr(0, col));
                m = std::stoi(s.substr(col + 1));
                return h >= 0 && h <= 23 && m >= 0 && m <= 59;
            } catch (...) {
                return false;
            }
        };
        auto slot_already_ran = [&](const std::string& cand) -> bool {
            if (auto* lrs = entry.find("last_run_slots"); lrs && lrs->is_array()) {
                const std::string skey = today + "@" + cand;
                for (auto& x : lrs->items()) if (x.as_string() == skey) return true;
            }
            return entry.get_str("last_run_date", "") == today
                && entry.get_str("last_run_time", "") == cand;
        };
        // 星期检查（weekdays 缺失/空 = 每天）
        if (auto* wd = entry.find("weekdays"); wd && wd->is_array() && !wd->items().empty()) {
            bool day_ok = false;
            for (auto& d : wd->items())
                if (d.as_int(-1) == (int64_t)st.wDayOfWeek) { day_ok = true; break; }
            if (!day_ok) return "";
        }
        std::string matched;
        if (auto* ts = entry.find("times"); ts && ts->is_array() && !ts->items().empty()) {
            for (auto& t : ts->items()) {
                int h = -1, m = -1;
                std::string cand;
                if (!parse_hhmm(t.as_string(), h, m) || !match_slot(h, m, cand)) continue;
                if (slot_already_ran(cand)) continue;
                matched = cand;
                break;
            }
        } else {
            int h = (int)entry.get_int("hour", -1);
            int m = (int)entry.get_int("min", -1);
            std::string cand;
            if (match_slot(h, m, cand) && !slot_already_ran(cand)) matched = cand;
        }
        return matched;
    }

    // 调度器一次扫描。返回触发的执行器数。
    // async_exec=false 时（CLI sched-tick）同步跑完任务串；
    // async_exec=true 时（驻留调度循环）按执行器异步派发。
    // 语义对齐 MAA Core 定时器（TaskQueueViewModel.CheckTimers）：
    //   分钟对齐 + 精确匹配（cur == slot，不做追赶窗口）；
    //   非强制时忙则跳过该分钟（Core: !Idle && !ForceScheduledStart → return）；
    //   force_start 对应 Core 的 ForceScheduledStart（停当前任务再跑）。
    // 扩展：多时段 times[]、星期 weekdays[]（空=每天）、完后关游 close_game_after。
    int scheduler_tick(bool async_exec = false, const SYSTEMTIME* now = nullptr) {
        if (stopping_) return 0;
        rebind_schedules();
        mj::Value sched;
        {
            std::lock_guard<std::mutex> lk(sched_mtx_);
            sched = schedules_;
        }
        auto* entries = sched.find("entries");
        if (!entries || !entries->is_array()) return 0;

        // 本地时间（wDayOfWeek 0=周日..6=周六），截断到分钟（Core: new DateTime(..., Minute, 0)）
        SYSTEMTIME st;
        if (now) st = *now; else GetLocalTime(&st);
        std::string today = util::today_str();
        double now_ts = util::now_sec();
        if (now) {
            double e = 0;
            if (smart::local_to_epoch(st, e)) now_ts = e;
        }
        mj::Value smart_root = smart_state_snapshot();

        // 任务序列：GUI 一键长草勾选（task-checks）为权威，队列顺序取 task-lists
        mj::Value lists = mj::Value::object();
        {
            std::string content;
            if (util::read_file(util::data_sub("state") + "\\task-lists.json", content)
                && mj::try_parse(content, lists) && !lists.is_object()) {
                lists = mj::Value::object();
            }
        }

        struct Fire { std::string exec_id; std::vector<std::string> tasks; bool force_stop = false;
                      bool is_smart = false; std::string smart_trigger; std::string smart_reason;
                      std::string smart_kind; std::string schedule_id; };
        struct Due { size_t idx; std::string id; std::string key; std::string slot; bool skipped = false;
                     bool is_smart = false; std::string smart_reason; };
        std::vector<Fire> fires;
        std::vector<Due> due;
        std::set<std::string> queued_execs;

        size_t idx = 0;
        for (auto& entry : entries->items()) {
            const size_t i = idx++;
            if (!entry.get_bool("enabled", false)) continue;
            const std::string exec_id = entry.get_str("exec_id", "");
            if (exec_id.empty()) continue;

            // 智能代理：按游戏关注数值/周期决定，忽略手动时刻、星期与强制触发
            if (entry.get_bool("smart_agent", false)) {
                ExecutorEntry se;
                if (!get_executor(exec_id, se) || !se.enabled) continue;
                std::string skind = entry.get_str("kind", "");
                if (skind.empty()) skind = se.kind;
                std::vector<std::string> stasks = schedule_task_list_for(exec_id, &lists);
                if (stasks.empty()) continue;
                mj::Value empty_state = mj::Value::object();
                const mj::Value* sst = &empty_state;
                if (auto* sex = smart_root.find("executors"); sex && sex->is_object()) {
                    if (auto* p = sex->find(exec_id); p && p->is_object()) sst = p;
                }
                smart::Decision sd = smart::evaluate(skind, stasks, *sst, st, now_ts);
                if (!sd.due) continue;
                // 智能代理不强制打断，忙时等下一次 tick 重试
                bool sbusy = !running_task_of(exec_id).empty() || is_seq_running(exec_id);
                if (sbusy) continue;
                if (entry.get_bool("close_game_after", false)) {
                    std::string close_t = close_game_task_for(se);
                    if (std::none_of(stasks.begin(), stasks.end(), [&](const std::string& t) {
                            return task_base_name(t) == close_t;
                        })) stasks.push_back(close_t);
                }
                if (!queued_execs.insert(exec_id).second) continue;
                if (stopping_) return 0;
                char sbuf[8];
                snprintf(sbuf, sizeof(sbuf), "%02d:%02d", (int)st.wHour, (int)st.wMinute);
                util::trace("[sched] smart " + exec_id + " trigger=" + sd.trigger
                            + " reason=" + sd.reason);
                due.push_back({ i, entry.get_str("id", ""),
                                exec_id + "\x1f" + entry.get_str("source", ""),
                                sbuf, false, true, sd.reason });
                fires.push_back({ exec_id, std::move(stasks), false, true,
                                  sd.trigger, sd.reason, skind, entry.get_str("id", "") });
                continue;
            }

            // 到点判定（纯函数 schedule_due_slot：精确分钟 + 去重 + 星期）
            std::string matched_slot = schedule_due_slot(entry, st, today);
            if (matched_slot.empty()) continue;

            // 忙判定（Core: !Idle && !ForceScheduledStart → 该时段一次性作废，不追赶）。
            // Core 的 Timer1_Elapsed 在每分钟第一次评估时就设置 _lastTimerElapsed（无条件消费
            // 该分钟），忙时 HandleTimerLogic 直接 return → 该时段永久跳过。对齐此语义：
            // 标记 last_run_*（记 skipped_busy）但不派发，同分钟后续 tick 不会重试。
            bool force_start = entry.get_bool("force_start", false);
            bool busy = !running_task_of(exec_id).empty() || is_seq_running(exec_id);
            if (busy && !force_start) {
                if (!queued_execs.insert(exec_id).second) continue; // 同执行器同轮只标记一次
                due.push_back({ i, entry.get_str("id", ""),
                                exec_id + "\x1f" + entry.get_str("source", ""),
                                matched_slot, /*skipped=*/true });
                util::trace("[sched] " + exec_id + " slot " + matched_slot
                            + " skipped (busy, force_start off)");
                continue;
            }

            std::vector<std::string> tasks = schedule_task_list_for(exec_id, &lists);
            if (tasks.empty()) {
                util::trace("[sched] skip " + entry.get_str("id", "") + " exec=" + exec_id
                            + " (no task list)");
                continue;
            }
            ExecutorEntry e;
            if (!get_executor(exec_id, e) || !e.enabled) {
                util::trace("[sched] skip " + entry.get_str("id", "") + " exec=" + exec_id
                            + " (executor missing or disabled)");
                continue;
            }
            if (entry.get_bool("close_game_after", false)) {
                std::string close_t = close_game_task_for(e);
                if (std::none_of(tasks.begin(), tasks.end(), [&](const std::string& t) {
                        return task_base_name(t) == close_t;
                    })) {
                    tasks.push_back(close_t);
                }
            }
            if (!queued_execs.insert(exec_id).second) continue; // 同执行器同轮不重复入队
            if (stopping_) return 0;
            due.push_back({ i, entry.get_str("id", ""),
                            exec_id + "\x1f" + entry.get_str("source", ""),
                            matched_slot, /*skipped=*/false });
            fires.push_back({ exec_id, std::move(tasks), busy && force_start,
                              false, "", "", "", entry.get_str("id", "") });
        }
        if (stopping_) return 0;

        // 智能代理：派发前先消费触发条件（每日/冷却/理智基准），防止长任务期间重复入队
        {
            std::lock_guard<std::mutex> lk(smart_mtx_);
            bool dirty = false;
            for (auto& f : fires) {
                if (!f.is_smart) continue;
                auto& sst = smart_exec_locked(f.exec_id, f.smart_kind);
                smart::Decision d;
                d.due = true;
                d.trigger = f.smart_trigger;
                d.reason = f.smart_reason;
                smart::apply_dispatch(sst, f.smart_kind, f.tasks, d, st, now_ts);
                dirty = true;
            }
            if (dirty) save_smart_locked();
        }

        if (!due.empty()) {
            // 先标记当日+时段已触发/已作废再 fire：长任务期间 10 秒 tick 不会重复入队。
            // 全部命中都是忙作废（fires 为空）时也要落盘 skipped_busy——Core 语义是
            // 该分钟在第一次评估时就被一次性消费，同分钟后续 tick 不再重试。
            {
                std::lock_guard<std::mutex> lk(sched_mtx_);
                mj::Value& live = schedules_["entries"];
                if (live.is_array()) {
                    auto& arr = live.items();
                    for (auto& d : due) {
                        if (d.idx >= arr.size()) continue;
                        mj::Value& e2 = arr[d.idx];
                        bool match = (!d.id.empty() && e2.get_str("id", "") == d.id)
                                  || (e2.get_str("exec_id", "") + "\x1f" + e2.get_str("source", "") == d.key);
                        if (!match) continue;
                        if (d.is_smart) {
                            char sdate[16];
                            snprintf(sdate, sizeof(sdate), "%04d-%02d-%02d",
                                     (int)st.wYear, (int)st.wMonth, (int)st.wDay);
                            e2.set("last_run_date", std::string(sdate));
                            e2.set("last_run_time", d.slot);
                            e2.set("last_run_status", "smart_fired");
                            e2.set("last_smart_reason", d.smart_reason);
                            e2.set("last_smart_at", now_ts);
                            continue;
                        }
                        e2.set("last_run_date", today);
                        e2.set("last_run_time", d.slot);
                        // 只保留今天的 slot 记录（每天重置，天然有界）
                        mj::Value keep = mj::Value::array();
                        if (auto* old = e2.find("last_run_slots"); old && old->is_array()) {
                            for (auto& s : old->items()) {
                                const std::string& sv = s.as_string();
                                if (sv.rfind(today + "@", 0) == 0) keep.push(s);
                            }
                        }
                        std::string sk = today + "@" + d.slot;
                        if (std::none_of(keep.items().begin(), keep.items().end(),
                                         [&](const mj::Value& v) { return v.as_string() == sk; })) {
                            keep.push(mj::Value(sk));
                        }
                        e2.set("last_run_slots", std::move(keep));
                        // skipped_busy：到点但忙（非强制）被作废；fired：已派发
                        e2.set("last_run_status", d.skipped ? "skipped_busy" : "fired");
                    }
                }
            }
            save_schedules();
        }
        if (fires.empty() || stopping_) return 0;

        int fired = 0;
        for (auto& f : fires) {
            if (stopping_) break;
            if (f.force_stop) {
                request_stop_executor(f.exec_id);
                if (async_exec) {
                    std::thread([this, exec_id = f.exec_id, tasks = std::move(f.tasks),
                                 sched_id = f.schedule_id]() mutable {
                        for (int k = 0; k < 40 && !stopping_; ++k) {
                            if (running_task_of(exec_id).empty() && !is_seq_running(exec_id)) break;
                            Sleep(150);
                        }
                        if (!stopping_) {
                            if (!dispatch_sequence(exec_id, std::move(tasks), sched_id))
                                mark_schedule_result(sched_id, "dispatch_failed");
                        }
                    }).detach();
                    ++fired;
                    continue;
                }
                for (int k = 0; k < 40 && !stopping_; ++k) {
                    if (running_task_of(f.exec_id).empty() && !is_seq_running(f.exec_id)) break;
                    Sleep(150);
                }
            }
            if (async_exec) {
                if (dispatch_sequence(f.exec_id, std::move(f.tasks), f.schedule_id)) ++fired;
                else mark_schedule_result(f.schedule_id, "dispatch_failed");
            } else {
                if (f.is_smart) util::trace("[sched] smart dispatch " + f.exec_id
                                            + " trigger=" + f.smart_trigger + " reason=" + f.smart_reason);
                std::string status = run_task_sequence(f.exec_id, f.tasks);
                util::trace("[sched] " + f.exec_id + " -> " + status);
                mark_schedule_result(f.schedule_id, status);
                ++fired;
            }
        }
        return fired;
    }

    bool execute_plan(const std::string& plan_id) {
        Plan plan;
        {
            std::lock_guard<std::mutex> lk(plans_mtx_);
            auto it = std::find_if(plans_.begin(), plans_.end(), [&](const Plan& p) { return p.id == plan_id; });
            if (it != plans_.end()) {
                plan = *it;
                it->status = "confirmed";
            }
        }
        if (plan.id.empty()) return false;
        stop_flag_ = false;
        // r24：exec_worker 结束后线程对象仍 joinable，直接赋值 = std::terminate()
        if (exec_thread_.joinable()) exec_thread_.detach();
        exec_thread_ = std::thread([this, plan] { exec_worker(plan); });
        return true;
    }

    void stop_execution() {
        stop_flag_ = true;
        if (exec_thread_.joinable()) exec_thread_.detach();
    }

    mj::Value plans(int limit = 20) {
        std::lock_guard<std::mutex> lk(plans_mtx_);
        mj::Value arr = mj::Value::array();
        size_t start = plans_.size() > (size_t)limit ? plans_.size() - limit : 0;
        for (size_t i = start; i < plans_.size(); ++i) arr.push(plans_[i].to_json());
        return arr;
    }

    bool update_plan_status(const std::string& id, const std::string& status,
                            const std::string& error = std::string()) {
        {
            std::lock_guard<std::mutex> lk(plans_mtx_);
            auto it = std::find_if(plans_.begin(), plans_.end(), [&](const Plan& p) { return p.id == id; });
            if (it != plans_.end()) {
                it->status = status;
                it->error = error;
            }
        }
        schedule_save();
        return true;
    }

    // ---------------------------------------------------------------- 任务运行状态
    // 左列任务状态点用：当前运行中的任务名 + 最近一次结果
    std::string running_task_of(const std::string& exec_id) const {
        std::lock_guard<std::mutex> lk(tp_mtx_);
        auto it = running_task_.find(exec_id);
        return it == running_task_.end() ? std::string() : it->second;
    }

    bool is_seq_running(const std::string& exec_id) const {
        std::lock_guard<std::mutex> lk(tp_mtx_);
        return seq_running_.count(exec_id) > 0;
    }

    void set_running_task(const std::string& exec_id, const std::string& task) {
        std::lock_guard<std::mutex> lk(tp_mtx_);
        if (task.empty()) running_task_.erase(exec_id);
        else running_task_[exec_id] = task;
    }

    std::string last_task_result(const std::string& exec_id, const std::string& task) const {
        std::lock_guard<std::mutex> lk(tp_mtx_);
        auto e = task_result_.find(exec_id);
        if (e == task_result_.end()) return "";
        auto t = e->second.find(task);
        return t == e->second.end() ? "" : t->second;
    }

    void set_task_result(const std::string& exec_id, const std::string& task,
                         const std::string& result) {
        std::lock_guard<std::mutex> lk(tp_mtx_);
        if (result.empty()) {
            auto e = task_result_.find(exec_id);
            if (e != task_result_.end()) e->second.erase(task);
        } else {
            task_result_[exec_id][task] = result;
        }
    }

    void clear_task_results(const std::string& exec_id) {
        std::lock_guard<std::mutex> lk(tp_mtx_);
        task_result_.erase(exec_id);
        running_task_.erase(exec_id);
    }

    // ---------------------------------------------------------------- 任务参数持久化
    // 每个执行器每个任务的面板设置，持久化在 state\task-params.json
    mj::Value task_params(const std::string& exec_id, const std::string& task) const {
        std::lock_guard<std::mutex> lk(tp_mtx_);
        auto e = task_params_.find(exec_id);
        if (e == task_params_.end()) return mj::Value::object();
        auto t = e->second.find(task);
        if (t == e->second.end()) return mj::Value::object();
        mj::Value out = mj::Value::object();
        for (auto& kv : t->second) out.set(kv.first, kv.second);
        return out;
    }

    void set_task_param(const std::string& exec_id, const std::string& task,
                        const std::string& key, const mj::Value& value) {
        {
            std::lock_guard<std::mutex> lk(tp_mtx_);
            auto& slot = task_params_[exec_id][task][key];
            // r24：同值直接返回。UI 每帧写回不再把节流打满，task-params.json
            // 只在参数真正变化后（≤800ms 节流）落盘一次。
            if (mj::Value::dump(slot) == mj::Value::dump(value)) return;
            slot = value;
        }
        schedule_save_task_params();
    }


    // 一键替换某执行器的全部任务参数（MaaEnd 官方预设）：清掉旧任务/旧键的残留，
    // 只保留本次预设任务的 option 覆盖值，并立即落盘。
    void replace_executor_task_params(const std::string& exec_id, const mj::Value& tasks) {
        {
            std::lock_guard<std::mutex> lk(tp_mtx_);
            task_params_.erase(exec_id);
            if (tasks.is_object()) {
                auto& dst = task_params_[exec_id];
                for (auto& t : tasks.members()) {
                    if (!t.second.is_object()) continue;
                    for (auto& kv : t.second.members()) dst[t.first][kv.first] = kv.second;
                }
            }
            last_tp_save_ = GetTickCount64();
            tp_pending_ = false;
            save_task_params_locked();
        }
    }

    AccountStore& accounts() { return *accounts_; }
    CoreManager& cores() { return *cores_; }
    EmulatorManager& emulators() { return *emulators_; }
    const EmulatorManager& emulators() const { return *emulators_; }
    SettingsStore& settings() { return *settings_; }
    AppSettings app_settings() const { return settings_->get(); }
    // 保存设置后让 LLM 配置立即生效（llm_cfg_ 原先只在构造时读一次）
    void reload_llm_config() { load_llm_config(); }

    // 推理后端设置变更后同步到对应核心类型的执行器配置；已启动的 worker 重启后生效。
    void apply_inference_backend(const std::string& kind) {
        if (kind != "maa" && kind != "maaend") return;
        if (!settings_) return;
        const AppSettings st = settings_->get();
        const std::string desired = AppSettings::normalize_inference_backend(
            kind == "maa" ? st.inference_maa : st.inference_maaend);
        std::map<std::string, ExecutorEntry> changes;
        std::vector<std::string> restart;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            for (const auto& kv : executors_) {
                if (kv.second.kind != kind) continue;
                if (kv.second.config.get_str("inference_backend", "auto") == desired) continue;
                changes.emplace(kv.first, kv.second);
            }
            if (changes.empty()) return;
            std::string err;
            if (!commit_executor_edits_locked(changes, restart, err)) {
                util::trace("[infer] sync " + kind + " failed: " + err);
                return;
            }
        }
        for (const auto& id : restart) {
            util::trace("[infer] restart executor " + id + " kind=" + kind + " backend=" + desired);
            restart_worker(id);
        }
    }

    // 后台线程：并行拉起所有执行器 worker
    // 串行时总耗时 = Σ(每个执行器 spawn+discover+load)，MaaEnd 的 load 要 ~6s，
    // 多执行器时启动被拖到 7s+。各执行器彼此独立，改为并发后总耗时 ≈ max(单个)。
    void start_all() {
        std::vector<std::string> ids;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            ensure_exec_state_loaded();
            for (auto& kv : executors_) ids.push_back(kv.first);
        }
        if (ids.empty()) return;
        std::vector<std::thread> threads;
        for (auto& id : ids) {
            threads.emplace_back([this, id] { spawn_worker(id); });
        }
        for (auto& t : threads) t.join();
    }

    // 为每个已安装核心类型创建默认执行器（无核心时不创建，由 UI 引导拉取）
    void ensure_default_executors() {
        { std::lock_guard<std::mutex> lk(mtx_); ensure_exec_state_loaded(); }
        struct Def { const char* kind; const char* label; };
        const Def defs[] = {
            { "maa", "MAA 默认实例" },
            { "maaend", "MaaEnd 默认实例" },
            { "src", "StarRailCopilot 默认实例" },
        };
        for (const auto& d : defs) {
            // 每种类型单独重取列表：首个 create 若触发了核验基线自愈（见
            // persist_executors_locked），后面的类型就不会再重复建默认实例。
            std::vector<ExecutorEntry> existing = executors();
            bool has = std::any_of(existing.begin(), existing.end(), [&](const ExecutorEntry& e) {
                return e.kind == d.kind;
            });
            if (has || cores_->default_core(d.kind).id.empty()) continue;
            if (create_executor(d.kind, d.label).empty())
                util::trace(std::string("[exec] default ") + d.kind + " create failed: " + last_exec_error_);
        }
    }

    void refresh_catalogs() {
        std::lock_guard<std::mutex> lk(mtx_);
        for (auto& kv : executors_) {
            if (!kv.second.worker) continue;
            mj::Value r;
            if (kv.second.worker->call("tasks", mj::Value::object(), 15000, r) && r.is_array()) {
                kv.second.catalog = r;
            }
        }
    }

    // 绕过 800ms 节流立即落盘：批量导入后进程可能很快退出，
    // 节流窗口内的尾部写入不能丢
    void flush_task_params() {
        std::lock_guard<std::mutex> lk(tp_mtx_);
        last_tp_save_ = GetTickCount64();
        tp_pending_ = false;
        save_task_params_locked();
    }

    static std::string maa_client_for_server(const std::string& server) {
        if (server == "Official" || server == "官服") return "Official";
        if (server == "Bilibili" || server == "B服") return "Bilibili";
        if (server == "txwy" || server == "腾讯") return "txwy";
        if (server == "YoStarEN" || server == "YoStarJP" || server == "YoStarKR") return server;
        return server.empty() ? "" : "Official";
    }

    // 全属性配置：按账号属性自动调整其绑定执行器的任务参数。
    // MAA -> StartUp/CloseDown.client_type(server)、account_name(identifier/enabled)
    // MaaEnd -> AccountSwitch.enabled / AccountSwitchMatchMode(match_mode)
    // 返回值列出每个执行器的调整项，供 PRTS 页面展示。
    mj::Value apply_account_profiles(const std::string& only_exec = "") {
        mj::Value report = mj::Value::array();
        if (!accounts_) return report;
        std::vector<ExecutorEntry> execs = executors();
        bool changed_any = false;
        for (const auto& e : execs) {
            if (!only_exec.empty() && e.id != only_exec) continue;
            if (e.account_id.empty()) continue;
            Account a;
            if (!accounts_->get(e.account_id, a)) continue;
            mj::Value item = mj::Value::object();
            item.set("exec_id", e.id);
            item.set("exec_label", e.label.empty() ? e.id : e.label);
            item.set("kind", e.kind);
            item.set("account_id", a.id);
            item.set("account_label", a.label.empty() ? a.id : a.label);
            mj::Value changes = mj::Value::array();
            std::string skipped;
            const std::string game = a.game.empty() ? e.kind : a.game;
            if (game != e.kind) {
                skipped = "账号游戏类型与执行器不匹配";
            } else {
                auto mark = [&](const std::string& task, const std::string& key,
                                const mj::Value& val) {
                    mj::Value cur = task_params(e.id, task);
                    if (cur.has(key) && mj::Value::dump(cur[key]) == mj::Value::dump(val)) return;
                    set_task_param(e.id, task, key, val);
                    changes.push(task + "." + key + "=" + mj::Value::dump(val));
                    changed_any = true;
                };
                if (e.kind == "maa") {
                    std::string client = maa_client_for_server(a.server);
                    if (!client.empty()) {
                        mark("StartUp", "client_type", client);
                        mark("CloseDown", "client_type", client);
                    }
                    if (a.enabled && !a.identifier.empty()) {
                        mark("StartUp", "account_name", a.identifier);
                        mark("CloseDown", "account_name", a.identifier);
                    } else if (!a.enabled) {
                        mark("StartUp", "account_name", "");
                        mark("CloseDown", "account_name", "");
                    }
                } else if (e.kind == "maaend") {
                    const bool use = a.enabled && !a.identifier.empty();
                    mark("AccountSwitch", "enabled", use);
                    mark("AccountSwitch", "AccountSwitchMatchMode",
                         a.match_mode == "Email" ? "脱敏邮箱 / 手机号（完整匹配）" : "手机号后四位");
                } else {
                    skipped = "该核心类型无账号属性映射";
                }
            }
            if (!skipped.empty()) item.set("skipped", skipped);
            item.set("changes", std::move(changes));
            report.push(std::move(item));
        }
        if (changed_any) flush_task_params();
        return report;
    }

    // 自检/回归用：定时条目与执行器的绑定规则（纯函数，不写盘）
    static bool bind_schedule_entry_for_test(mj::Value& e, const std::vector<ExecutorEntry>& execs,
                                             std::string* rule = nullptr) {
        return bind_schedule_executor(e, execs, rule);
    }
    // 调度口径的任务序列（task-lists 优先，缺则回退 task-checks）；CLI sched-tasks 与测试用
    std::vector<std::string> schedule_tasks_for(const std::string& exec_id) const {
        return schedule_task_list_for(exec_id);
    }

    bool build_clean_game_base(const std::string& game, std::string& err, std::atomic<int>* progress = nullptr) {
        emulators_->refresh_status();
        return build_clean_game_base_impl(game, false, err, progress);
    }

    // 供界面在打开游戏前调用：检测并完成官方游戏更新，必要时重建基础镜像。
    bool ensure_emulator_game_latest(const std::string& emu_id, std::string& err,
                                     const std::string& exec_hint = std::string()) {
        return ensure_emulator_game_latest_impl(emu_id, err, exec_hint);
    }

    // 设置「随执行器启停」。勾选的瞬间立即按绑定执行器的当前状态同步模拟器：
    // 执行器在工作就拉起模拟器，执行器空闲就收起模拟器。之后由任务启停钩子与
    // reconcile_follow_emulators() 周期对账，随时保持两边状态一致。
    bool set_emulator_follow_executor(const std::string& emu_id, bool enabled, std::string& err) {
        err.clear();
        if (!emulators_ || !emulators_->set_follow_executor(emu_id, enabled, err)) return false;
        if (!enabled) return true;
        // 登记在途标记，避免对账在本次同步期间重复派发同一模拟器。
        bool owns_inflight = false;
        {
            std::lock_guard<std::mutex> lk(follow_sync_mtx_);
            owns_inflight = follow_sync_inflight_.insert(emu_id).second;
        }
        struct Release {
            Hub* h;
            std::string id;
            bool owns;
            ~Release() {
                if (!owns) return;
                {
                    std::lock_guard<std::mutex> lk(h->follow_sync_mtx_);
                    h->follow_sync_inflight_.erase(id);
                }
                h->follow_sync_cv_.notify_all();
            }
        } release{ this, emu_id, owns_inflight };
        // 以真实 VM 状态为准，不拿缓存里的旧状态做判断；同一模拟器的启停由操作锁串行化。
        std::string sync_err;
        if (!sync_follow_emulator(emu_id, &sync_err, /*refresh_first=*/true))
            util::trace("[emu] follow enable sync failed " + emu_id + ": " + sync_err);
        return true;
    }

    // 随执行器启停：0 = 无需动作，1 = 拉起模拟器，2 = 停止模拟器。
    static int follow_sync_action(bool executor_busy, const std::string& emulator_state) {
        if (executor_busy) {
            // starting 说明模拟器已在启动中；stopped / error 都要拉起，执行器工作期间模拟器必须可用。
            if (emulator_state == "running" || emulator_state == "starting") return 0;
            return 1;
        }
        // 执行器空闲：只收起真正在运行的模拟器；starting 等它落定，下一轮再判断。
        return emulator_state == "running" ? 2 : 0;
    }

    // 周期对账：勾选了「随执行器启停」的模拟器，其运行状态必须与绑定执行器的工作状态一致。
    // 发现偏差且没有同实例同步在跑时，派后台线程执行真正的启动/停止（耗时较长，不占用调用线程）。
    void reconcile_follow_emulators() {
        if (!full_runtime_ || !emulators_ || stopping_) return;
        std::vector<EmulatorInstance> emus = emulators_->list();
        std::vector<std::string> todo;
        const double now = util::now_sec();
        for (const auto& em : emus) {
            if (em.frozen || em.is_base || !em.follow_executor) continue;
            const std::string exec_id = bound_executor_for_emulator(em.id);
            if (exec_id.empty()) continue;
            const int action = follow_sync_action(follow_executor_busy_for(exec_id), em.state);
            if (action == 0) continue;
            {
                // 周期线程不等正在执行的启停；派发后仍须在同一把锁下复核。
                auto gate = follow_gate_for(em.id);
                std::unique_lock<std::mutex> lock(gate->operation, std::try_to_lock);
                if (!lock || gate->protected_locked()) continue;
            }
            {
                std::lock_guard<std::mutex> lk(follow_sync_mtx_);
                if (follow_sync_inflight_.count(em.id) > 0) continue;
                auto it = follow_sync_retry_after_.find(em.id);
                if (it != follow_sync_retry_after_.end() && now < it->second) continue;
                if (action == 1) {
                    // 任务串刚收尾停掉模拟器时，执行器线程还带着运行标记；宽限 2 秒避免对账误拉起。
                    auto g = follow_stop_grace_.find(em.id);
                    if (g != follow_stop_grace_.end() && now < g->second) continue;
                }
            }
            todo.push_back(em.id);
        }
        for (const auto& id : todo) dispatch_follow_sync(id);
    }

private:
    // ---- 随执行器启停：状态同步辅助 ----
    // 绑定执行器当前是否在工作：任务串在跑、单任务在跑，或 worker 最近上报 running/stopping。
    // worker 状态缓存超过 2 秒视为过期（无界面模式不会刷新缓存），只以 Hub 自身运行状态为准。
    bool follow_executor_busy_for(const std::string& exec_id) const {
        if (exec_id.empty()) return false;
        {
            std::lock_guard<std::mutex> lk(tp_mtx_);
            auto it = running_task_.find(exec_id);
            if (it != running_task_.end() && !it->second.empty()) return true;
            if (seq_running_.count(exec_id) > 0) return true;
            if (follow_launching_.count(exec_id) > 0) return true;
        }
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = executors_.find(exec_id);
        if (it == executors_.end()) return false;
        if (!it->second.status_cache.is_object()) return false;
        if (util::now_sec() - it->second.status_ts > 2.0) return false;
        const mj::Value& st = it->second.status_cache;
        if (st.get_bool("busy", false)) return true;
        const std::string run = st.get_str("run", "idle");
        return run == "running" || run == "stopping";
    }

    void note_follow_stopped(const std::string& emu_id) {
        std::lock_guard<std::mutex> lk(follow_sync_mtx_);
        follow_stop_grace_[emu_id] = util::now_sec() + 2.0;
    }

    // 执行器进入“拉起模拟器”工作状态：先落标记（指示灯/按钮立刻变运行中），再写一条
    // 「正在拉起模拟器」日志，让用户在模拟器启动完成前就看到执行器在工作。
    void emit_follow_launching(const std::string& exec_id, const std::string& kind,
                               const std::string& emu_name) {
        {
            std::lock_guard<std::mutex> lk(tp_mtx_);
            follow_launching_.insert(exec_id);
        }
        emit_follow_sync_event(exec_id, kind, true, "正在拉起模拟器：" + emu_name);
    }

    void clear_follow_launching(const std::string& exec_id) {
        std::lock_guard<std::mutex> lk(tp_mtx_);
        follow_launching_.erase(exec_id);
    }

    void emit_follow_sync_event(const std::string& exec_id, const std::string& kind,
                                bool ok, const std::string& text) {
        AdapterEvent ev;
        ev.app = kind;
        ev.source = "hub";
        ev.category = ok ? "emulator" : "error";
        ev.what = text;
        ev.raw = text;
        on_worker_event(exec_id, ev);
    }

    // 同一模拟器的随执行器启停操作串行化（任务预检、勾选同步、后台对账可能同时触发）。
    std::shared_ptr<FollowGate> follow_gate_for(const std::string& emu_id) {
        std::lock_guard<std::mutex> lk(follow_op_map_mtx_);
        auto& p = follow_gates_[emu_id];
        if (!p) p = std::make_shared<FollowGate>();
        return p;
    }

    // 真正执行一次启动/停止；调用方需先把 emu_id 记入 follow_sync_inflight_ 防并发重复。
    // 进入后先拿该模拟器的操作锁再重新判断状态，所以排队期间状态已对齐时不会重复启停。
    bool sync_follow_emulator(const std::string& emu_id, std::string* err_out, bool refresh_first = false) {
        if (err_out) err_out->clear();
        if (!emulators_) return true;
        auto gate = follow_gate_for(emu_id);
        std::lock_guard<std::mutex> oplk(gate->operation);
        if (gate->protected_locked()) return true;
        if (refresh_first) emulators_->refresh_status();
        EmulatorInstance inst;
        if (!emulators_->get(emu_id, inst)) return true;
        if (inst.frozen || inst.is_base || !inst.follow_executor) return true;
        const std::string exec_id = bound_executor_for_emulator(emu_id);
        if (exec_id.empty()) return true;
        ExecutorEntry ex;
        if (!get_executor(exec_id, ex)) return true;
        const int action = follow_sync_action(follow_executor_busy_for(exec_id), inst.state);
        if (action == 0) return true;
        std::string serr;
        if (action == 1) {
            emit_follow_launching(exec_id, ex.kind, inst.name);
            if (!emulators_->start(emu_id, serr, 180)) {
                clear_follow_launching(exec_id);
                if (err_out) *err_out = serr;
                emit_follow_sync_event(exec_id, ex.kind, false, "随执行器启动模拟器失败：" + serr);
                util::trace("[emu] follow sync start failed " + emu_id + ": " + serr);
                return false;
            }
            clear_follow_launching(exec_id);
            emit_follow_sync_event(exec_id, ex.kind, true, "随执行器启动模拟器：" + inst.name);
            util::trace("[emu] follow sync start " + emu_id + " ok");
            return true;
        }
        if (!emulators_->stop(emu_id, serr)) {
            if (err_out) *err_out = serr;
            emit_follow_sync_event(exec_id, ex.kind, false, "随执行器停止模拟器失败：" + serr);
            util::trace("[emu] follow sync stop failed " + emu_id + ": " + serr);
            return false;
        }
        note_follow_stopped(emu_id);
        emit_follow_sync_event(exec_id, ex.kind, true, "随执行器停止模拟器：" + inst.name);
        util::trace("[emu] follow sync stop " + emu_id + " ok");
        return true;
    }

    void dispatch_follow_sync(const std::string& emu_id) {
        {
            std::lock_guard<std::mutex> lk(follow_sync_mtx_);
            if (follow_sync_inflight_.count(emu_id) > 0) return;
            follow_sync_inflight_.insert(emu_id);
        }
        auto done = std::make_shared<std::atomic<bool>>(false);
        try {
            std::thread thr([this, emu_id, done] {
                std::string err;
                const bool ok = sync_follow_emulator(emu_id, &err);
                {
                    std::lock_guard<std::mutex> lk(follow_sync_mtx_);
                    follow_sync_inflight_.erase(emu_id);
                    if (ok) follow_sync_retry_after_.erase(emu_id);
                    else follow_sync_retry_after_[emu_id] = util::now_sec() + 30.0;
                }
                follow_sync_cv_.notify_all();
                done->store(true, std::memory_order_release);
            });
            track_seq_thread(std::move(thr), std::move(done));
        } catch (...) {
            {
                std::lock_guard<std::mutex> lk(follow_sync_mtx_);
                follow_sync_inflight_.erase(emu_id);
            }
            follow_sync_cv_.notify_all();
            throw;
        }
    }

    std::shared_ptr<WorkerClient> worker_of(const std::string& id) {
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = executors_.find(id);
        if (it == executors_.end()) return nullptr;
        return it->second.worker;
    }

    void spawn_worker(const std::string& id) {
        std::shared_ptr<WorkerClient> w;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            auto it = executors_.find(id);
            if (it == executors_.end()) return;
            if (it->second.worker && it->second.worker->alive()) return;
            w = std::make_shared<WorkerClient>(
                it->second.kind, id, it->second.config,
                [this, id](const AdapterEvent& ev) { this->on_worker_event(id, ev); });
            it->second.worker = w;
        }
        // 注意：start/discover/load 必须在 mtx_ 之外调用——worker 事件回调
        // （on_worker_event）也要拿 mtx_，持锁调用会死锁。
        if (!w->start()) {
            std::lock_guard<std::mutex> lk(mtx_);
            auto it = executors_.find(id);
            if (it != executors_.end()) it->second.worker.reset();
            return;
        }
        mj::Value r;
        w->call("discover", mj::Value::object(), 180000, r);
        bool loaded = w->call("load", mj::Value::object(), 180000, r);
        std::string ld = mj::Value::dump(r);
        if (ld.size() > 300) ld = ld.substr(0, 300);
        util::trace("spawn_worker id=" + id + " load_ok=" + (loaded ? "1" : "0") + " reply=" + ld);
        if (!loaded) {
            // 核心加载失败的半成品 worker 视为不存在，下一次 ensure_worker 可重试，
            // 否则 alive()==true 会让之后所有定时都直接 connect-failed。
            {
                std::lock_guard<std::mutex> lk(mtx_);
                auto it = executors_.find(id);
                if (it != executors_.end() && it->second.worker == w) it->second.worker.reset();
            }
            w->shutdown();
        }
    }

    bool is_exec_stopped(const std::string& exec_id) const {
        std::lock_guard<std::mutex> lk(tp_mtx_);
        return exec_stop_flags_.count(exec_id) > 0;
    }

    std::string device_key_for(const std::string& exec_id) const {
        ExecutorEntry e;
        if (!get_executor(exec_id, e)) return "unknown:" + exec_id;
        std::string managed_serial;
        if (!e.emulator_id.empty() && emulators_) {
            EmulatorInstance inst;
            if (emulators_->get(e.emulator_id, inst)) managed_serial = inst.adb_serial();
        }
        return device_key_from(e, managed_serial);
    }

    std::shared_ptr<std::mutex> device_mutex_for(const std::string& exec_id) {
        std::string key = device_key_for(exec_id);
        std::lock_guard<std::mutex> lk(dev_mtx_map_lk_);
        auto& ptr = dev_mtx_map_[key];
        if (!ptr) ptr = std::make_shared<std::mutex>();
        return ptr;
    }

    // Fight 的有序关卡链：把 UI 存的关卡策略解析成实际依次尝试的关卡序列。
    // 链里含去重；「当前/上次」补一条空关卡（核心沿用上次打的图）。
    // 返回空 = 无策略可介入（保持纯透传原样跑一次）。
    static std::vector<std::string> resolve_fight_stages(const mj::Value& params) {
        std::vector<std::string> chain;
        auto push = [&](const std::string& s) {
            if (std::find(chain.begin(), chain.end(), s) != chain.end()) return;
            chain.push_back(s);
        };
        std::string stage = params.get_str("stage", "");
        if (!stage.empty()) push(stage);
        if (params.get_bool("use_alternate_stage", false)) {
            std::string csv = params.get_str("candidate_stages", "");
            size_t p = 0;
            while (p < csv.size()) {
                size_t q = csv.find(',', p);
                std::string tok = csv.substr(p, q == std::string::npos ? std::string::npos : q - p);
                if (!tok.empty()) push(tok);
                if (q == std::string::npos) break;
                p = q + 1;
            }
        }
        const int reset = (int)params.get_int("stage_reset_mode", 0);
        if (reset == 1) push("");                       // 当前/上次
        else if (reset == 2) {
            std::string tgt = params.get_str("stage_reset_target", "");
            if (!tgt.empty()) push(tgt);                // 指定关卡
        }
        return chain;
    }

    void exec_worker(Plan plan, bool auto_reload = false) {
        std::string status = "done";
        std::string fail_reason;
        bool had_step_error = false;
        bool had_step_ok = false;

        // 同一物理设备（如共用 127.0.0.1:16384 的多个 MAA 执行器或同一个 Win32 游戏）
        // 按设备键序串行加锁执行，防止定时重叠时互抢账号/连接。
        std::map<std::string, std::shared_ptr<std::mutex>> dev_locks;
        for (const auto& step : plan.steps) {
            std::string key = device_key_for(step.exec_id);
            if (!dev_locks.count(key)) dev_locks[key] = device_mutex_for(step.exec_id);
        }
        std::vector<std::unique_lock<std::mutex>> held_locks;
        held_locks.reserve(dev_locks.size());
        for (auto& kv : dev_locks) held_locks.emplace_back(*kv.second);

        // 新一轮自动化开始：先清掉相关执行器的旧任务结果/运行指示，避免旧状态残留。
        {
            std::set<std::string> cleared;
            for (const auto& step : plan.steps) {
                if (!step.exec_id.empty() && cleared.insert(step.exec_id).second)
                    clear_task_results(step.exec_id);
            }
        }
        // 手动、定时、启动及计划统一在连接前展开；跳过项不能算作成功。
        const auto notices = expand_maa_steps(plan.steps);
        for (const auto& note : notices) set_task_result(note.exec_id, note.task, "");
        for (const auto& note : notices) {
            AdapterEvent ev;
            ev.app = "maa";
            ev.source = "hub";
            ev.category = note.skipped ? "warning" : "info";
            ev.task = note.task;
            ev.what = note.message;
            on_worker_event(note.exec_id, ev);
            util::trace("[exec] " + note.exec_id + " " + note.task + ": " + note.message);
            if (note.skipped) {
                set_task_result(note.exec_id, note.task, "skipped");
                had_step_error = true;
                if (!fail_reason.empty()) fail_reason += "; ";
                fail_reason += note.task + ": " + note.message;
            }
        }
        if (auto_reload && !plan.steps.empty()) {
            const auto& id = plan.steps.front().exec_id;
            restart_worker(id);
            connect_executor(id);
        }
        // 执行前预检：随执行器启停的托管模拟器先启动；检测到游戏更新时自动更新并刷新基础镜像。
        {
            std::set<std::string> seen_exec, seen_emu;
            for (const auto& step : plan.steps) {
                if (step.exec_id.empty() || !seen_exec.insert(step.exec_id).second) continue;
                ExecutorEntry fe;
                if (!get_executor(step.exec_id, fe) || fe.emulator_id.empty()) continue;
                EmulatorInstance ei;
                if (!emulators_ || !emulators_->get(fe.emulator_id, ei)) continue;
                if (seen_emu.insert(fe.emulator_id).second) {
                    if (ei.follow_executor) {
                        std::string serr;
                        const double st0 = util::now_sec();
                        bool follow_started = false;
                        {
                            auto gate = follow_gate_for(fe.emulator_id);
                            std::lock_guard<std::mutex> oplk(gate->operation);
                            bool owns = false;
                            {
                                std::lock_guard<std::mutex> lk(follow_sync_mtx_);
                                owns = follow_sync_inflight_.insert(fe.emulator_id).second;
                            }
                            emit_follow_launching(step.exec_id, fe.kind, ei.name);
                            follow_started = emulators_->start(fe.emulator_id, serr, 180);
                            clear_follow_launching(step.exec_id);
                            if (owns) {
                                {
                                    std::lock_guard<std::mutex> lk(follow_sync_mtx_);
                                    follow_sync_inflight_.erase(fe.emulator_id);
                                }
                                follow_sync_cv_.notify_all();
                            }
                        }
                        if (follow_started) {
                            AdapterEvent ev;
                            ev.app = fe.kind;
                            ev.source = "hub";
                            ev.category = "emulator";
                            ev.what = "随执行器启动模拟器：" + ei.name;
                            ev.raw = ev.what;
                            on_worker_event(step.exec_id, ev);
                            util::trace("[emu] follow start " + fe.emulator_id + " " +
                                        std::to_string((int)((util::now_sec() - st0) * 1000)) + "ms");
                        } else {
                            util::trace("[emu] follow start failed " + fe.emulator_id + ": " + serr);
                            AdapterEvent ev;
                            ev.app = fe.kind;
                            ev.source = "hub";
                            ev.category = "error";
                            ev.what = "随执行器启动模拟器失败：" + serr;
                            ev.raw = ev.what;
                            on_worker_event(step.exec_id, ev);
                        }
                    }
                    std::string uerr;
                    if (!ensure_emulator_game_latest(fe.emulator_id, uerr, step.exec_id)) {
                        util::trace("[game-update] preflight failed " + fe.emulator_id + ": " + uerr);
                    }
                }
            }
        }
        std::set<std::string> prepared;   // 每个执行器整串只准备一次
        std::set<std::string> recovered_login;
        for (size_t index=0; index<plan.steps.size(); ++index) {
            auto& step = plan.steps[index];
            if (stop_flag_ || stopping_ || is_exec_stopped(step.exec_id)) {
                status = "stopped";
                break;
            }
            ExecutorEntry cur_exec;
            get_executor(step.exec_id, cur_exec);
            ensure_worker(step.exec_id);   // worker 已退出（指针还在）时同样重建
            auto w = worker_of(step.exec_id);
            if (!w) {
                set_task_result(step.exec_id, step.task, "error");
                status = "failed";
                break;
            }
            mj::Value st;
            bool need_connect = false;
            if (w->call("status", mj::Value::object(), 15000, st)) {
                need_connect = (st.get_str("conn", "") != "connected");
            }
            // MaaEnd 的 pretask（LaunchGamePC 等）要在首次连接前跑：游戏没起来就先拉起，
            // 已在跑则适配器内部直接跳过。失败只记 trace，不阻断连接尝试。
            if (prepared.insert(step.exec_id).second) {
                mj::Value pr;
                if (!w->call("prepare", mj::Value::object(), 360000, pr)) {
                    std::string why = pr.get_str("error", "");
                    util::trace("[prep] " + step.exec_id + " skipped " + why);
                }
                // 绑定了托管模拟器时：游戏未在前台就自动执行「打开游戏」。
                // MAA StartUp 自己会拉起游戏；SRC Start/Restart 也自带 app_start，但仅凭
                // am start 的 Warning 容易误判成功，因此由 AutoHub 先确保游戏前台更稳。
                bool skip_auto_open = false;
                bool any_non_close = false;
                for (const auto& ps : plan.steps) {
                    if (ps.exec_id != step.exec_id) continue;
                    if (cur_exec.kind == "maa" && ps.task == "StartUp") skip_auto_open = true;
                    if (ps.task != "CloseDown" && ps.task != "CloseGame" && ps.task != "CloseGamePC" &&
                        ps.task != "Stop") any_non_close = true;
                }
                if (!any_non_close) skip_auto_open = true;
                if (!skip_auto_open) {
                    bool game_opened = false;
                    std::string gerr;
                    if (!ensure_bound_game_open(cur_exec, game_opened, gerr)) {
                        util::trace("[exec] auto open game failed " + step.exec_id + ": " + gerr);
                        AdapterEvent ev;
                        ev.app = cur_exec.kind;
                        ev.source = "hub";
                        ev.category = "error";
                        ev.task = step.task;
                        ev.what = "自动打开游戏失败：" + gerr;
                        ev.raw = ev.what;
                        on_worker_event(step.exec_id, ev);
                    } else if (game_opened) {
                        util::trace("[exec] game was not running, opened automatically " + step.exec_id);
                        AdapterEvent ev;
                        ev.app = cur_exec.kind;
                        ev.source = "hub";
                        ev.category = "info";
                        ev.task = step.task;
                        ev.what = "检测到游戏未打开，已自动执行打开游戏";
                        ev.raw = ev.what;
                        on_worker_event(step.exec_id, ev);
                    }
                }
                if (cur_exec.kind == "maa") need_connect = true;
                // 账号自动检查/登录：仅对绑定了账号、开启自动登录且严格核对过托管模拟器归属的 MAA 执行器生效。
                if (cur_exec.kind == "maa" && !cur_exec.account_id.empty() && accounts_) {
                    get_executor(step.exec_id, cur_exec);
                    Account acc;
                    if (accounts_->get(cur_exec.account_id, acc) && acc.auto_login) {
                        std::string detail;
                        EmulatorInstance bound_inst;
                        const bool has_bound = !cur_exec.emulator_id.empty() && emulators_ &&
                                               emulators_->get(cur_exec.emulator_id, bound_inst) &&
                                               !bound_inst.is_base && !bound_inst.frozen &&
                                               bound_inst.game == "arknights" &&
                                               bound_executor_for_emulator(cur_exec.emulator_id) == cur_exec.id;
                        if (!has_bound) {
                            detail = "执行器未独占绑定明日方舟托管模拟器，已拒绝自动登录";
                            util::trace("[account-login] refused " + step.exec_id + " emu=" + cur_exec.emulator_id +
                                        " acc=" + acc.id + ": " + detail);
                            AdapterEvent ev;
                            ev.app = cur_exec.kind;
                            ev.source = "hub";
                            ev.category = "warning";
                            ev.what = "账号自动登录已拦截：" + detail;
                            ev.raw = ev.what;
                            on_worker_event(step.exec_id, ev);
                        } else {
                            int r = account_login::ensure_account_login(
                                cur_exec.config, acc, cur_exec.emulator_id, bound_inst.adb_serial(), detail);
                            if (r == 2) {
                                AdapterEvent ev;
                                ev.app = cur_exec.kind;
                                ev.source = "hub";
                                ev.category = "info";
                                ev.what = "账号自动登录：" + detail;
                                ev.raw = ev.what;
                                on_worker_event(step.exec_id, ev);
                            } else if (!detail.empty()) {
                                util::trace("[account-login] " + step.exec_id + " " + detail);
                            }
                        }
                    }
                }
            }
            if (need_connect) {
                // 连不上就停在这里：后续任务同样依赖这个连接，跳过只会整串空跑
                if (!connect_executor(step.exec_id)) {
                    set_task_result(step.exec_id, step.task, "error");
                    status = "connect-failed";
                    break;
                }
            }

            // 失效会话会在成功步骤之后掉回唤醒页。只重跑用户已选的 StartUp，
            // 不重放已完成的消费类步骤；再次掉线时停止队列，避免整串误操作。
            if (cur_exec.kind=="maa" && !cur_exec.emulator_id.empty() && step.task!="StartUp" && step.task!="CloseDown") {
                get_executor(step.exec_id, cur_exec);
                EmulatorInstance bound_inst;
                std::string login_check_err;
                const bool login_bound_ok = !cur_exec.emulator_id.empty() && emulators_ &&
                                            emulators_->get(cur_exec.emulator_id, bound_inst) &&
                                            bound_executor_for_emulator(cur_exec.emulator_id) == cur_exec.id &&
                                            account_login::binding_matches(cur_exec.config, cur_exec.emulator_id,
                                                                           bound_inst.adb_serial(), login_check_err);
                auto before=plan.steps.begin()+index;
                auto startup=std::find_if(plan.steps.begin(),before,[&](const auto& s){return s.exec_id==step.exec_id && s.task=="StartUp";});
                if (login_bound_ok && startup!=before && maa_login::at_login(cur_exec.config)) {
                    if (!recovered_login.insert(step.exec_id).second) {
                        fail_reason="会话再次退回开始唤醒，已停止剩余任务";
                        util::trace("[exec] " + fail_reason);
                        status="failed";
                        break;
                    }
                    PlanStep retry=*startup;
                    util::trace("[exec] session expired; retry selected StartUp before " + step.task);
                    plan.steps.insert(before,std::move(retry));
                    --index; // startup!=before implies index>0
                    continue;
                }
            }
            // Fight 多关卡落地（2026-11-23）：UI 的 use_alternate_stage / candidate_stages /
            // stage_reset_mode 此前只存不消费，活动关过期（TL-4 实锤）后整步连败。
            // 派发时把关卡策略解析成有序尝试链，导航失败降级到下一关再跑。
            std::vector<std::string> fight_chain =
                (step.task == "Fight" && cur_exec.kind == "maa")
                    ? resolve_fight_stages(step.params)
                    : std::vector<std::string>();
            const int max_attempts = !fight_chain.empty()
                ? (int)fight_chain.size()
                : ((step.task == "StartUp") ? 2 : 1);
            bool step_ok = false;
            bool fatal = false;
            std::string step_err;
            for (int attempt = 0; attempt < max_attempts; ++attempt) {
                mj::Value post_params = step.params;
                if (attempt > 0) {
                    if (!fight_chain.empty()) {
                        post_params.set("stage", mj::Value(fight_chain[(size_t)attempt]));
                        util::trace("[exec] fight stage fallback: " + step.exec_id
                                    + " '" + fight_chain[(size_t)attempt - 1]
                                    + "' -> '" + fight_chain[(size_t)attempt] + "'");
                    } else if (step.task == "StartUp") {
                        util::trace("[exec] StartUp failed on first attempt for " + step.exec_id + ", retrying once");
                        if (!connect_executor(step.exec_id)) {
                            step_err = "StartUp: reconnect failed before retry";
                            fatal = true;
                            break;
                        }
                    }
                }
                int64_t tid = run_on_executor(step.exec_id, step.task, post_params);
                if (tid <= 0) {
                    step_err = step.task + ": 启动失败";
                    if (step.task == "StartUp" && attempt + 1 < max_attempts) continue;
                    if (step.task == "StartUp" || step.task == "AndroidOpenGame" || step.task == "OpenGame") fatal = true;
                    break;
                }
                // 轮询任务完成；stopping_ 时立即退出，避免 Hub 析构后仍访问成员
                int idle_rounds = 0;
                int agent_dead_rounds = 0;
                const double t0 = util::now_sec();
                std::string run_state, run_error;
                bool lost = false;
                bool agent_lost = false;
                bool offline_abort = false;
                while (!stop_flag_ && !stopping_ && !is_exec_stopped(step.exec_id)) {
                    Sleep(500);
                    mj::Value s2;
                    if (!w->call("status", mj::Value::object(), 15000, s2)) {
                        // worker 不再应答基本就是进程没了（核心崩在 DLL 里就是这样）；
                        // 继续等只会把"这一步根本没跑成"读成最后一个 run_state 报成 done
                        if (++idle_rounds > 3) {
                            lost = true;
                            step_err = step.task + ": executor 无响应（worker 可能已崩溃）";
                            break;
                        }
                        continue;
                    }
                    run_state = s2.get_str("run", "unknown");
                    run_error = s2.get_str("last_error", "");
                    offline_abort = s2.get_bool("offline_abort", false);
                    const int agents_alive = (int)s2.get_int("agents_alive", 0);
                    const int agents_total = (int)s2.get_int("agents_total", 0);
                    if (agents_total > 0 && agents_alive < agents_total) {
                        if (++agent_dead_rounds >= 3) {
                            agent_lost = true;
                            step_err = step.task + ": agent 崩溃（"
                                + std::to_string(agents_alive) + "/"
                                + std::to_string(agents_total) + "）";
                            util::trace("[exec] " + step_err + " exec=" + step.exec_id);
                            break;
                        }
                    } else {
                        agent_dead_rounds = 0;
                    }
                    if (run_state == "running" || run_state == "stopping") {
                        idle_rounds = 0;
                        continue;
                    }
                    // append 之后 MaaCore 要过一会儿才进入 running：首轮就判完成会让
                    // 下一步在"上一个仍在跑"时被 AsstAppendTask 拒绝，整串 failed
                    if (util::now_sec() - t0 >= 2.0 && ++idle_rounds >= 2) break;
                }
                if (stop_flag_ || stopping_ || is_exec_stopped(step.exec_id)) {
                    status = "stopped";
                    fatal = true;
                    break;
                }
                if (agent_lost) {
                    mj::Value ignored;
                    w->call("stop", mj::Value::object(), 10000, ignored);
                    util::trace("[exec] restart worker after agent crash exec=" + step.exec_id);
                    restart_worker(step.exec_id);
                    fatal = true;
                    break;
                }
                if (lost) {
                    fatal = true;
                    break;
                }
                // 资源载入异常/OfflineConfirm 弹窗中止：游戏侧已不可用，后续步骤与
                // 重试都不会有意义，整串立即以 failed 结束（不再记 ok/继续跑剩余任务）。
                if (offline_abort) {
                    step_err = step.task + ": " + (run_error.empty()
                        ? std::string("资源载入异常弹窗导致任务中止") : run_error);
                    fatal = true;
                    break;
                }
                // 适配器把失败写在 run 里；不读它就会把"这一步根本没跑成"报成 done
                if (run_state != "idle") {
                    step_err = step.task + ": " + (run_error.empty() ? run_state : run_error);
                    if (step.task == "StartUp" && attempt + 1 < max_attempts) continue;
                    if (!fight_chain.empty() && attempt + 1 < max_attempts) continue;
                    if (step.task == "StartUp" || step.task == "AndroidOpenGame" || step.task == "OpenGame") fatal = true;
                    break;
                }
                ExecutorEntry e;
                if (get_executor(step.exec_id, e) && !e.account_id.empty()
                    && (step.task == "Award" || step.task == "DailyRewards")) {
                    accounts_->mark_daily_done(e.account_id);
                }
                step_ok = true;
                break;
            }
            if (status == "stopped") break;
            if (!step_ok) {
                set_task_result(step.exec_id, step.task, "error");
                if (!step_err.empty()) {
                    if (!fail_reason.empty()) fail_reason += "; ";
                    fail_reason += step_err;
                }
                if (fatal) {
                    status = "failed";
                    break;
                }
                util::trace("[exec] step failed but continuing sequence: " + step.exec_id + " " + step.task + " (" + step_err + ")");
                had_step_error = true;
                continue;
            }
            had_step_ok = true;
            set_task_result(step.exec_id, step.task, "ok");
        }
        if (status == "done" && had_step_error) {
            status = had_step_ok ? "partial" : "failed";
        }
        if (stop_flag_ || stopping_) status = "stopped";
        for (auto& s : plan.steps) {
            if (is_exec_stopped(s.exec_id)) status = "stopped";
        }
        update_plan_status(plan.id, status, fail_reason);
        // 智能代理：一条任务序列结束后的关注数值/基线收尾（手动/自动都计入）
        {
            std::map<std::string, std::vector<std::string>> all_tasks, ok_tasks;
            for (auto& s : plan.steps) all_tasks[s.exec_id].push_back(s.task);
            for (auto& kv : all_tasks) {
                for (auto& t : kv.second) {
                    if (last_task_result(kv.first, t) == "ok") ok_tasks[kv.first].push_back(t);
                }
            }
            std::map<std::string, std::string> kinds;
            for (auto& kv : all_tasks) {
                ExecutorEntry e;
                if (get_executor(kv.first, e)) kinds[kv.first] = e.kind;
            }
            SYSTEMTIME now;
            GetLocalTime(&now);
            double now_ts = util::now_sec();
            std::lock_guard<std::mutex> lk(smart_mtx_);
            bool dirty = false;
            for (auto& kv : kinds) {
                auto& st = smart_exec_locked(kv.first, kv.second);
                smart::note_sequence_finished(st, kv.second, all_tasks[kv.first],
                                              ok_tasks[kv.first], status, now, now_ts);
                dirty = true;
            }
            if (dirty) save_smart_locked();
        }
        // run_on_executor 正常完成后不清 running_task_（只清 call 失败路径）。
        // 这里按 steps 涉及的执行器统一收尾，调度器 tick 才能靠 running_task_of
        // 判断"忙"，否则上一串跑完后 executor 会被永久视作忙。
        for (size_t i = 0; i < plan.steps.size(); ++i) {
            bool last = std::none_of(plan.steps.begin() + i + 1, plan.steps.end(), [&](const PlanStep& next) {
                return next.exec_id == plan.steps[i].exec_id;
            });
            if (last) set_running_task(plan.steps[i].exec_id, "");
        }
        // 随执行器启停：任务串结束（完成、部分失败、失败或停止）后，按当前勾选状态停止模拟器。
        // 每次重新读取 follow_executor，兼容运行期间才勾选/取消的情况。
        {
            std::set<std::string> stopped_emus;
            for (const auto& step : plan.steps) {
                ExecutorEntry fe;
                if (step.exec_id.empty() || !get_executor(step.exec_id, fe) || fe.emulator_id.empty()) continue;
                const std::string& emu_id = fe.emulator_id;
                if (!stopped_emus.insert(emu_id).second) continue;
                auto gate = follow_gate_for(emu_id);
                std::unique_lock<std::mutex> oplk(gate->operation);
                if (gate->protected_locked() || bound_executor_for_emulator(emu_id) != step.exec_id) continue;
                EmulatorInstance ei;
                if (!emulators_ || !emulators_->get(emu_id, ei) || !ei.follow_executor) continue;
                std::string serr;
                const bool ok = emulators_->stop(emu_id, serr);
                if (ok) note_follow_stopped(emu_id);
                oplk.unlock();
                AdapterEvent ev;
                ev.app = fe.kind;
                ev.source = "hub";
                ev.category = ok ? "emulator" : "error";
                ev.what = ok ? ("随执行器停止模拟器：" + ei.name)
                             : ("随执行器停止模拟器失败：" + serr);
                ev.raw = ev.what;
                on_worker_event(step.exec_id, ev);
                util::trace("[emu] follow stop " + emu_id + (ok ? " ok" : (" failed: " + serr)));
            }
        }
    }

    std::vector<mj::Value> accounts_json() const {
        std::vector<mj::Value> out;
        std::string today = util::today_str();
        for (auto& a : accounts_->list()) {
            mj::Value j = a.to_json();
            j.set("daily_done_today", a.daily_done_date == today);
            out.push_back(std::move(j));
        }
        return out;
    }

    mj::Value build_worker_config(const ExecutorEntry& e) const {
        CoreInfo core = cores_->default_core(e.kind);
        std::string exec_dir = cores_->sync_executor_core(e.id, e.kind);
        mj::Value wcfg = mj::Value::object();
        wcfg.set("exec_id", e.id);   // maa 适配器据此隔离 AsstSetUserDir 日志目录
        wcfg.set("install_dir", exec_dir.empty() ? core.path : exec_dir);
        wcfg.set("display_name", e.label);
        wcfg.set("core_version", core.version);
        wcfg.set("game_window_class", "UnityWndClass");
        wcfg.set("game_window_title_regex",
                 e.kind == "maa" ? "Arknights" : (e.kind == "maaend" ? "Endfield" : "Star Rail"));
        std::string inf_backend = "auto";
        if (settings_ && (e.kind == "maa" || e.kind == "maaend")) {
            const AppSettings st = settings_->get();
            inf_backend = e.kind == "maa" ? st.inference_maa : st.inference_maaend;
        }
        wcfg.set("inference_backend",
                 AppSettings::normalize_inference_backend(inf_backend));
        mj::Value conn = default_connect(e.kind);
        // 执行器上的覆盖项（UI/CLI 写入）逐键合并
        if (e.connect.is_object()) {
            for (auto& kv : e.connect.members()) conn.set(kv.first, kv.second);
        }
        apply_worker_connect(e, conn, wcfg);
        std::string mode = conn.get_str("mode", "win32");
        if (mode == "adb") {
            mj::Value adb = mj::Value::object();
            adb.set("adb_path", conn.get_str("adb_path", ""));
            adb.set("address", conn.get_str("address", ""));
            adb.set("config", conn.get_str("config", "General"));
            wcfg.set("adb", std::move(adb));
        }
        wcfg.set("connect", std::move(conn));
        return wcfg;
    }

    static long long local_file_size(const std::string& path) {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!GetFileAttributesExW(util::utf8_to_wide(path).c_str(), GetFileExInfoStandard, &fad))
            return -1;
        LARGE_INTEGER li{};
        li.HighPart = (LONG)fad.nFileSizeHigh;
        li.LowPart = fad.nFileSizeLow;
        return (long long)li.QuadPart;
    }

    std::string bound_executor_for_emulator(const std::string& emu_id) const {
        if (!emu_id.empty()) {
            for (const auto& e : executors()) {
                if (e.emulator_id == emu_id) return e.id;
            }
        }
        return {};
    }
    bool package_for_base(const EmulatorGamePreset& preset, const CoreManager::RemoteFileInfo& remote,
                                 const AppSettings& st, std::string& apk, std::string& err,
                                 std::atomic<int>* progress = nullptr) {
        const auto folder = util::data_sub("emulators") + "\\packages";
        util::ensure_dir(folder);
        apk = folder + "\\" + preset.key + ".apk";
        std::string saved;
        if (remote.ok && remote.size > 0 && local_file_size(apk) == remote.size &&
            util::read_file(apk + ".signature", saved) && saved == remote.signature()) return true;
        const auto part = apk + "." + util::random_hex(8) + ".part";
        if (!CoreManager::download_file(preset.apk_url, part, progress, &st, &stopping_) ||
            (remote.ok && remote.size > 0 && local_file_size(part) != remote.size)) {
            DeleteFileW(util::utf8_to_wide(part).c_str());
            err = "下载完整游戏安装包失败";
            return false;
        }
        DeleteFileW(util::utf8_to_wide(apk + ".signature").c_str());
        if (!MoveFileExW(util::utf8_to_wide(part).c_str(), util::utf8_to_wide(apk).c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(util::utf8_to_wide(part).c_str());
            err = "保存游戏安装包失败";
            return false;
        }
        if (remote.ok) util::write_file(apk + ".signature", remote.signature());
        return true;
    }

    bool build_clean_game_base_impl(const std::string& game, bool require_hot, std::string& err,
                                    std::atomic<int>* progress = nullptr) {
        const auto* preset = EmulatorManager::find_game_preset(game);
        if (!preset) { err = "未知游戏类型"; return false; }
        MumuCore::VmLock operation("game-package-" + game);
        if (!operation.acquired) { err = "此游戏有更新操作正在进行"; return false; }
        emulators_->load();
        const AppSettings st = app_settings();
        const auto active = emulators_->default_base_id(game);
        if (!require_hot && !active.empty()) return true;
        CoreManager::RemoteFileInfo remote;
        bool probed_apk = false;
        arknights_resources::Version version;
        arknights_resources::Files files;
        std::string hot, local;
        EmulatorInstance source;
        if (game == "arknights" && arknights_resources::parse_version(
                CoreManager::fetch_url(arknights_resources::version_url, 6000, &st), version)) {
            EmulatorInstance row;
            if (!active.empty() && emulators_->get(active, row) && row.resource_revision == version.resources) {
                remote = CoreManager::probe_remote_file(preset->apk_url, 10000, &st);
                probed_apk = true;
                if (!remote.ok || remote.size <= 1) { err = "暂时无法确认官方 APK 版本"; return false; }
                if (row.game_sig == remote.signature()) return true;
            }
            for (const auto& row : emulators_->list()) {
                if (stopping_) return true;
                if (row.game != game || row.is_base || row.frozen || !row.adb_online) continue;
                if (emulators_->arknights_snapshot(row, version, files, hot, local)) { source = row; break; }
            }
        }
        if (!source.id.empty()) {
            const auto trusted = CoreManager::fetch_url(
                std::string(arknights_resources::catalog_root) + version.resources + "/" + arknights_resources::hot_list,
                15000, &st);
            if (trusted != hot) {
                if (require_hot) { err = "方舟热更清单尚未与官网一致"; return false; }
                source = EmulatorInstance{}; // Manual repair can still publish an APK-only clean base.
            }
        }
        if (require_hot && source.id.empty()) return true; // Wait for a completed update on an online instance.
        if (!probed_apk) remote = CoreManager::probe_remote_file(preset->apk_url, 10000, &st);
        if (require_hot && (!remote.ok || remote.size <= 1)) { err = "暂时无法确认官方 APK 版本"; return false; }
        std::string apk;
        if (!package_for_base(*preset, remote, st, apk, err, progress)) return false;
        if (progress) *progress = -1;
        if (stopping_) return true;
        EmulatorInstance built;
        if (source.id.empty())
            return emulators_->rebuild_base_from_apk(game, apk, remote.ok ? remote.signature() : "", built, err);
        return emulators_->rebuild_base_from_apk(game, apk, remote.ok ? remote.signature() : "", built, err,
            version.resources, [&](const EmulatorInstance& candidate, std::string& why) {
                return emulators_->seed_arknights(source, candidate, version, files, hot, local, why, &stopping_);
            });
    }
    void game_resources_loop() {
        while (!stopping_) {
            {
                std::unique_lock<std::mutex> lock(sched_wait_mtx_);
                if (sched_cv_.wait_for(lock, std::chrono::minutes(2), [this] { return stopping_.load(); })) break;
            }
            try {
                const auto rows = emulators_->list();
                if (std::none_of(rows.begin(), rows.end(), [](const auto& row) {
                        return row.game == "arknights" && !row.is_base && !row.frozen && row.adb_online;
                    })) continue;
                std::string err;
                if (!build_clean_game_base_impl("arknights", true, err)) util::trace("[emu-base] hot update: " + err);
            } catch (const std::exception& e) { util::trace(std::string("[emu-base] hot update: ") + e.what()); }
        }
    }

    bool ensure_emulator_game_latest_impl(const std::string& emu_id, std::string& err,
                                          const std::string& exec_hint = std::string()) {
        err.clear();
        if (!emulators_ || emu_id.empty()) return true;
        EmulatorInstance row;
        if (!emulators_->get_current(emu_id, row, err)) return false;
        if (row.frozen || row.is_base || row.game.empty()) return true;
        const auto* preset = EmulatorManager::find_game_preset(row.game);
        if (!preset || preset->apk_url.empty()) return true;
        const double now = util::now_sec();
        {
            std::lock_guard<std::mutex> lk(game_upd_mtx_);
            auto it = game_upd_checked_.find(emu_id);
            if (it != game_upd_checked_.end() && now - it->second < 60.0) return true;
        }
        auto done = [&]() {
            std::lock_guard<std::mutex> lk(game_upd_mtx_);
            game_upd_checked_[emu_id] = util::now_sec();
            return true;
        };
        const AppSettings st = app_settings();
        const auto remote = CoreManager::probe_remote_file(preset->apk_url, 10000, &st);
        if (!remote.ok) return done();
        const auto signature = remote.signature();
        EmulatorInstance parent, active;
        const bool has_parent = !row.base_image_id.empty() && emulators_->get(row.base_image_id, parent);
        const auto active_id = emulators_->default_base_id(row.game);
        const bool has_active = !active_id.empty() && emulators_->get(active_id, active);
        const auto current = row.game_sig.empty() && has_parent ? parent.game_sig : row.game_sig;
        const bool install = !current.empty() && current != signature;
        // Arknights swaps the base only after the matching public resources are ready.
        const bool rebuild = row.game != "arknights" &&
                             ((has_active && active.game_sig != signature) ||
                              (install && !has_active));
        if (!install && !rebuild) {
            if (row.game_sig != signature && !emulators_->set_game_signature(row.id, signature, err)) return false;
            return done();
        }
        MumuCore::VmLock operation("game-package-" + row.game);
        if (!operation.acquired) {
            if (!install) return true; // A base-only build never blocks an up-to-date instance.
            err = "此游戏有更新操作正在进行";
            return false;
        }
        util::trace("[game-update] APK " + row.game + " executor=" + exec_hint);
        std::string apk;
        if (!package_for_base(*preset, remote, st, apk, err)) return false;
        if (install && (!emulators_->start(row.id, err, 180) || !emulators_->install_apk(row.id, apk, err))) return false;
        if (install && !emulators_->set_game_signature(row.id, signature, err)) return false;
        if (rebuild) {
            EmulatorInstance rebuilt;
            if (!emulators_->rebuild_base_from_apk(row.game, apk, signature, rebuilt, err)) return false;
        }
        return done();
    }

    // 绑定的托管模拟器上若游戏进程未打开，自动拉起模拟器并发起游戏启动。
    bool ensure_bound_game_open(const ExecutorEntry& e, bool& opened, std::string& err) {
        opened = false;
        err.clear();
        if (!emulators_ || e.emulator_id.empty()) return true;
        EmulatorInstance inst;
        if (!emulators_->get(e.emulator_id, inst)) { err = "托管模拟器不存在"; return false; }
        std::string pkg;
        if (const auto* preset = EmulatorManager::find_game_preset(inst.game)) pkg = preset->package;
        if (pkg.empty()) {
            if (e.kind == "maa") pkg = "com.hypergryph.arknights";
            else if (e.kind == "maaend") pkg = "com.hypergryph.endfield";
            else if (e.kind == "src") pkg = "com.miHoYo.hkrpg";
        }
        if (pkg.empty()) return true;
        return emulators_->ensure_package_running(e.emulator_id, pkg, 30, opened, err);
    }

    // 托管模拟器：MAA / MaaEnd / StarRailCopilot 都走 adb 控制器。
    // 模拟器本身就是被控设备，不需要窗口句柄。
    void apply_worker_connect(const ExecutorEntry& e, mj::Value& conn, mj::Value& wcfg) const {
        const bool managed = (e.kind == "maa" || e.kind == "maaend" || e.kind == "src") && !e.emulator_id.empty();
        std::string bound_game;
        if (managed && emulators_) {
            EmulatorInstance inst;
            if (emulators_->get(e.emulator_id, inst)) {
                conn.set("mode", "adb");
                conn.set("adb_path", emulators_->adb_path());
                conn.set("address", inst.adb_serial());
                conn.set("config", "General");
                if (conn.get_str("touch_mode", "").empty()) conn.set("touch_mode", "maatouch");
                conn.set("emulator_launch", false);
                conn.set("managed_emulator_id", e.emulator_id);
                conn.set("hwnd", (int64_t)0);
                bound_game = inst.game;
            }
        }
        // 游戏包名透传：托管模拟器上要由 hub 预启动的游戏包（如 com.hypergryph.arknights）
        std::string pkg = conn.get_str("package_name", "");
        if ((e.kind == "maa" || e.kind == "src") && pkg.empty() && emulators_ && !e.emulator_id.empty()) {
            EmulatorInstance inst;
            if (emulators_->get(e.emulator_id, inst)) {
                if (const auto* gp = EmulatorManager::find_game_preset(inst.game)) pkg = gp->package;
            }
        }
        if ((e.kind == "maa" || e.kind == "src") && !pkg.empty()) wcfg.set("package_name", pkg);
        if (e.kind == "src") {
            if (pkg.empty()) pkg = "com.miHoYo.hkrpg";
            std::string server = conn.get_str("src_server", "");
            if (server.empty()) {
                if (bound_game == "starrail" || pkg == "com.miHoYo.hkrpg") server = "CN-Official";
                else if (pkg == "com.miHoYo.hkrpg.bilibili") server = "CN-Bilibili";
                else if (pkg == "com.HoYoverse.hkrpgvn") server = "VN-Official";
                else if (pkg == "com.HoYoverse.hkrpgoversea") server = "OVERSEA-Asia";
                else server = "CN-Official";
            }
            wcfg.set("package_name", pkg);
            wcfg.set("src_server", server);
            wcfg.set("game", bound_game);
        }
    }

    void restart_worker(const std::string& id) {
        std::shared_ptr<WorkerClient> old;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            auto it = executors_.find(id);
            if (it == executors_.end()) return;
            old = it->second.worker;
            it->second.worker.reset();
        }
        if (old) old->shutdown();
        spawn_worker(id);
    }

    // ================================================================ 调度
    // 统一 AutoHub 调度模型：{id,exec_id,kind,label,enabled,smart_agent,weekdays,times,hour,min,
    //                        force_start,close_game_after,config,source,last_run_date,last_run_time,last_run_slots}
    static bool normalize_schedule_entry(mj::Value& e, const std::vector<ExecutorEntry>& execs) {
        if (!e.is_object()) return false;
        bool changed = false;
        // Batch edits can round-trip a display snapshot; these fields are never configuration.
        for (const auto* key : {"sanity_preview", "smart_due", "smart_reason", "smart_trigger",
                               "smart_next_at", "smart_next_reason", "smart_summary", "smart_sanity_current",
                               "smart_sanity_projected", "smart_sanity_max", "smart_full_at", "smart_tasks_empty"}) {
            if (e.members().erase(key) != 0) changed = true;
        }
        if (e.get_str("id", "").empty()) {
            e.set("id", "sched-" + util::random_hex(6));
            changed = true;
        }
        std::string eid = e.get_str("exec_id", "");
        for (const auto& ex : execs) {
            if (ex.id != eid) continue;
            if (e.get_str("kind", "").empty()) { e.set("kind", ex.kind); changed = true; }
            std::string fixed_lbl = util::fix_mojibake(e.get_str("label", ""));
            if (fixed_lbl.empty() || fixed_lbl != e.get_str("label", "")) {
                e.set("label", fixed_lbl.empty() ? ex.label : fixed_lbl);
                changed = true;
            }
            break;
        }
        if (!e.has("times") || !e["times"].is_array() || e["times"].items().empty()) {
            mj::Value arr = mj::Value::array();
            int h = (int)e.get_int("hour", -1);
            int m = (int)e.get_int("min", -1);
            if (h >= 0 && h <= 23 && m >= 0 && m <= 59) {
                char buf[8];
                snprintf(buf, sizeof(buf), "%02d:%02d", h, m);
                arr.push(std::string(buf));
            } else {
                arr.push(std::string("04:00"));
                e.set("hour", 4);
                e.set("min", 0);
            }
            e.set("times", std::move(arr));
            changed = true;
        } else {
            // 同步首时段到 hour/min，兼容旧逻辑展示
            const std::string& t0 = e["times"].items()[0].as_string();
            size_t col = t0.find(':');
            if (col != std::string::npos && col > 0 && col + 1 < t0.size()) {
                int h = -1, m = -1;
                try {
                    h = std::stoi(t0.substr(0, col));
                    m = std::stoi(t0.substr(col + 1));
                } catch (...) {}
                if (h >= 0 && h <= 23 && m >= 0 && m <= 59) {
                    if (e.get_int("hour", -1) != h) { e.set("hour", (int64_t)h); changed = true; }
                    if (e.get_int("min", -1) != m) { e.set("min", (int64_t)m); changed = true; }
                }
            }
        }
        if (!e.has("weekdays") || !e["weekdays"].is_array() || e["weekdays"].items().empty()) {
            mj::Value wd = mj::Value::array();
            for (int d = 0; d < 7; ++d) wd.push((int64_t)d);
            e.set("weekdays", std::move(wd));
            changed = true;
        }
        if (!e.has("force_start")) { e.set("force_start", false); changed = true; }
        if (!e.has("close_game_after")) { e.set("close_game_after", false); changed = true; }
        if (!e.has("smart_agent") || !e["smart_agent"].is_bool()) {
            e.set("smart_agent", e.get_bool("smart_agent", false));
            changed = true;
        }
        // 智能代理禁用手动强制触发
        if (e.get_bool("smart_agent", false) && e.get_bool("force_start", false)) {
            e.set("force_start", false);
            changed = true;
        }
        return changed;
    }


    // 定时 → 执行器绑定：exec_id 仍指向现役执行器就不动；失效时按稳定线索重绑：
    // ① 同 kind 且 label 相同 ② source 的安装标签（':' 前）等于执行器 label 的 '@' 后缀
    // ③ 同 kind 只剩唯一执行器（重建默认执行器后最常见） ④ 多个同类候选不猜，保持未绑定。
    // 成功时改写 exec_id/kind/label 并返回 true。
    static bool bind_schedule_executor(mj::Value& e, const std::vector<ExecutorEntry>& execs,
                                       std::string* rule = nullptr) {
        if (!e.is_object()) return false;
        const std::string eid = e.get_str("exec_id", "");
        for (const auto& ex : execs)
            if (ex.id == eid) return false;
        const std::string kind = e.get_str("kind", "");
        const std::string label = e.get_str("label", "");
        const std::string source = e.get_str("source", "");
        std::vector<const ExecutorEntry*> cands;
        for (const auto& ex : execs)
            if (kind.empty() || ex.kind == kind) cands.push_back(&ex);
        if (cands.empty()) return false;
        const ExecutorEntry* pick = nullptr;
        const char* why = "";
        if (!label.empty()) {
            for (auto* c : cands)
                if (c->label == label) { pick = c; why = "label"; break; }
        }
        const size_t colon = source.find(':');
        if (!pick && colon != std::string::npos && colon > 0) {
            const std::string tag = source.substr(0, colon);
            for (auto* c : cands) {
                const size_t at = c->label.rfind('@');
                if (at != std::string::npos && c->label.substr(at + 1) == tag) {
                    pick = c;
                    why = "source";
                    break;
                }
            }
        }
        if (!pick && cands.size() == 1) { pick = cands[0]; why = "single"; }
        if (!pick) return false;
        e.set("exec_id", pick->id);
        e.set("kind", pick->kind);
        e.set("label", pick->label);
        if (rule) *rule = why;
        return true;
    }

    // 重绑所有指向失效执行器的定时；返回改绑条数。执行器增删改与调度 tick 前都会调用。
    int rebind_schedules() {
        const auto exec_list = executors();
        int changed = 0;
        {
            std::lock_guard<std::mutex> lk(sched_mtx_);
            if (!schedules_.has("entries") || !schedules_["entries"].is_array()) return 0;
            for (auto& e : schedules_["entries"].items()) {
                const std::string old_id = e.get_str("exec_id", "");
                std::string rule;
                if (!bind_schedule_executor(e, exec_list, &rule)) continue;
                util::trace("[sched] rebind " + e.get_str("id", "") + " " + old_id + " -> "
                            + e.get_str("exec_id", "") + " (" + rule + ")");
                ++changed;
            }
            if (changed) save_schedules_locked();
        }
        return changed;
    }

public:
    // 调度派发用的任务序列：以 GUI 一键长草的勾选（task-checks.json）为权威，
    // 与「Link Start!」的口径一致；任务先后沿用 task-lists.json 的队列顺序。
    //   有队列条目：按队列顺序只保留已勾选项（移出队列的任务不会再被定时跑）。
    //   无队列条目（旧版导入的执行器/未建队列）：用勾选列表本身。
    //   无勾选记录（旧执行器）：原样使用 task-lists.json 队列。
    //   结果按规范任务序排列；全空时返回空，由调度器记录跳过原因。
    static std::vector<std::string> resolve_schedule_queue(const std::string& exec_id,
                                                          const std::string& kind,
                                                          const mj::Value* lists,
                                                          const mj::Value& checks) {
        bool has_queue = false;
        std::vector<std::string> queue;
        if (lists && lists->is_object()) {
            if (auto* lst = lists->find(exec_id); lst && lst->is_array()) {
                has_queue = true;
                for (auto& t : lst->items())
                    if (t.is_string() && !t.as_string().empty()) queue.push_back(t.as_string());
            }
        }
        auto* arr = checks.find(exec_id);
        if (!arr || !arr->is_array()) return canonical_task_order(kind, std::move(queue));
        std::vector<std::string> checked;
        std::set<std::string> checked_set;
        for (auto& t : arr->items()) {
            if (!t.is_string()) continue;
            const std::string name = t.as_string();
            if (!name.empty() && checked_set.insert(name).second) checked.push_back(name);
        }
        if (has_queue) {
            // task-lists.json 已按用户拖拽后的 task_order_ 落盘，与 Link Start! 保持同序，
            // 不再用 canonical_task_order 强行覆盖中段顺序。
            std::vector<std::string> tasks;
            std::set<std::string> emitted;
            for (const auto& t : queue)
                if (checked_set.count(t) && emitted.insert(t).second) tasks.push_back(t);
            return tasks;
        }
        return canonical_task_order(kind, std::move(checked));
    }

private:
    std::vector<std::string> schedule_task_list_for(const std::string& exec_id,
                                                    const mj::Value* lists_cache = nullptr) const {
        mj::Value lists_local;
        if (!lists_cache) {
            std::string content;
            if (util::read_file(util::data_sub("state") + "\\task-lists.json", content)
                && mj::try_parse(content, lists_local) && lists_local.is_object())
                lists_cache = &lists_local;
        }
        std::string content;
        mj::Value checks;
        if (!util::read_file(util::data_sub("state") + "\\task-checks.json", content)
            || !mj::try_parse(content, checks) || !checks.is_object()) checks = mj::Value();
        ExecutorEntry e;
        const std::string kind = get_executor(exec_id, e) ? e.kind : "";
        return resolve_schedule_queue(exec_id, kind, lists_cache, checks);
    }

    void load_schedules() {
        std::string content;
        if (!util::read_file(util::data_sub("state") + "\\schedules.json", content)) return;
        mj::Value v;
        if (!mj::try_parse(content, v)) return;
        auto exec_list = executors();
        bool dirty = false;
        if (v.is_object() && v.has("entries") && v["entries"].is_array()) {
            for (auto& e : v["entries"].items()) {
                if (normalize_schedule_entry(e, exec_list)) dirty = true;
                const std::string old_id = e.is_object() ? e.get_str("exec_id", "") : "";
                std::string rule;
                if (bind_schedule_executor(e, exec_list, &rule)) {
                    util::trace("[sched] rebind " + e.get_str("id", "") + " " + old_id + " -> "
                                + e.get_str("exec_id", "") + " (" + rule + ")");
                    dirty = true;
                }
            }
        }
        {
            std::lock_guard<std::mutex> lk(sched_mtx_);
            schedules_ = std::move(v);
            if (dirty) save_schedules_locked();
        }
    }

    // 调用方已持有 sched_mtx_ 时用这个（save_schedules 内部还要加锁，
    // 持锁调用会导致同线程递归加锁（未定义行为）。
    // 磁盘 IO 在锁内做：schedules_ 体量小（几十条），换不来多少并发收益。
    void save_schedules_locked() {
        util::write_file(util::data_sub("state") + "\\schedules.json",
                         mj::Value::dump_pretty(schedules_));
    }

    void save_schedules() {
        std::lock_guard<std::mutex> lk(sched_mtx_);
        save_schedules_locked();
    }

    void scheduler_loop() {
        util::trace("[sched] scheduler_loop start");
        while (!stopping_) {
            {
                std::unique_lock<std::mutex> lk(sched_wait_mtx_);
                sched_cv_.wait_for(lk, std::chrono::seconds(10),
                                   [this] { return stopping_.load(); });
            }
            if (stopping_) break;
            try {
                scheduler_tick(/*async_exec=*/true);
                // 随执行器启停随时对账：先刷新模拟器真实状态，再按执行器忙闲同步。
                emulators_->refresh_status();
                reconcile_follow_emulators();
            } catch (const std::exception& e) {
                util::trace(std::string("[sched] tick exception: ") + e.what());
            } catch (...) {
                util::trace("[sched] tick unknown exception");
            }
        }
        util::trace("[sched] scheduler_loop exit");
        sched_done_ = true;
    }

    void load_task_params() {
        std::string content;
        if (!util::read_file(util::data_sub("state") + "\\task-params.json", content)) return;
        mj::Value v;
        if (!mj::try_parse(content, v)) return;
        std::lock_guard<std::mutex> lk(tp_mtx_);
        for (auto& e : v.members()) {
            if (!e.second.is_object()) continue;
            for (auto& t : e.second.members()) {
                if (!t.second.is_object()) continue;
                for (auto& kv : t.second.members()) {
                    task_params_[e.first][t.first][kv.first] = kv.second;
                }
            }
        }
    }

    void schedule_save_task_params() {
        // r24：节流状态整体收进 tp_mtx_（消除时间戳数据竞争）。被 800ms 窗口挡住的
        // 尾写记 tp_pending_，交给下一次放行或 Hub 析构兜底，不静默丢弃。
        std::lock_guard<std::mutex> lk(tp_mtx_);
        const uint64_t now = GetTickCount64();
        if (now - last_tp_save_ < 800) {
            tp_pending_ = true;
            // 兜底：持续高频写时也不让磁盘视图落后超过 60s
            if (last_tp_save_ && now - last_tp_save_ > 60000) {
                last_tp_save_ = now;
                tp_pending_ = false;
                save_task_params_locked();
            }
            return;
        }
        last_tp_save_ = now;
        tp_pending_ = false;
        save_task_params_locked();
    }

    void save_task_params() {
        std::lock_guard<std::mutex> lk(tp_mtx_);
        save_task_params_locked();
    }

    // 必须持 tp_mtx_ 调用：dump 与落盘都在锁内（r24），并发节流判据也在同锁下，
    // task-params.json 不会再被两条线程交错写坏。调用方（schedule/flush）都先过
    // 时间门槛，落盘内部不会再触发节流，无递归加锁风险。
    void save_task_params_locked() {
        mj::Value v = mj::Value::object();
        for (auto& e : task_params_) {
            mj::Value tasks = mj::Value::object();
            for (auto& t : e.second) {
                mj::Value kv_obj = mj::Value::object();
                for (auto& kv : t.second) kv_obj.set(kv.first, kv.second);
                tasks.set(t.first, std::move(kv_obj));
            }
            v.set(e.first, std::move(tasks));
        }
        util::write_file(util::data_sub("state") + "\\task-params.json",
                         mj::Value::dump_pretty(v));
    }

    // Lock order: Hub mtx_ -> executor-file mutex -> emulator registry lock.
    // Use the global namespace so terminal sessions sharing this install serialize too.
    class ExecutorFileLock {
    public:
        ExecutorFileLock() : handle_(CreateMutexW(nullptr, FALSE,
            (L"Global\\AutoHub_Executors_" + util::instance_key()).c_str())) {
            if (handle_) {
                const DWORD result = WaitForSingleObject(handle_, 5000);
                held_ = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
            }
        }
        ~ExecutorFileLock() {
            if (held_) ReleaseMutex(handle_);
            if (handle_) CloseHandle(handle_);
        }
        ExecutorFileLock(const ExecutorFileLock&) = delete;
        ExecutorFileLock& operator=(const ExecutorFileLock&) = delete;
        explicit operator bool() const { return held_; }
    private:
        HANDLE handle_;
        bool held_ = false;
    };

    static std::string executor_file_path() {
        return util::data_sub("state") + "\\executors.json";
    }

    static bool read_executor_file(std::string& bytes, bool& exists, mj::Value& entries) {
        const auto path = util::utf8_to_wide(executor_file_path());
        bytes.clear();
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        exists = file != INVALID_HANDLE_VALUE;
        if (!exists) {
            const DWORD err = GetLastError();
            entries = mj::Value::array();
            return err == ERROR_FILE_NOT_FOUND;
        }
        BY_HANDLE_FILE_INFORMATION info{};
        bool ok = GetFileInformationByHandle(file, &info) &&
            !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
        char buf[4096];
        while (ok) {
            DWORD n = 0;
            ok = ReadFile(file, buf, sizeof(buf), &n, nullptr) != FALSE;
            if (!ok || !n) break;
            bytes.append(buf, n);
        }
        CloseHandle(file);
        mj::Value doc;
        if (!ok || !mj::try_parse(bytes, doc) || !doc.is_object()) return false;
        const auto* arr = doc.find("executors");
        if (!arr || !arr->is_array()) return false;
        for (const auto& entry : arr->items()) {
            if (!entry.is_object() || entry.get_str("id", "").empty()) return false;
            if (const auto* binding = entry.find("emulator_id"); binding && !binding->is_string()) return false;
        }
        entries = *arr;
        return true;
    }

    void load_executors(bool prepare_workers = true) {
        ExecutorFileLock disk_lock;
        if (!disk_lock) {
            util::trace("[exec] load skipped: file lock busy");
            return;
        }
        mj::Value entries;
        if (!read_executor_file(executor_disk_bytes_, executor_disk_exists_, entries)) {
            util::trace("[exec] load skipped: executors.json unreadable");
            return;
        }
        executor_disk_loaded_ = true;
        for (const auto& e : entries.items()) {
            ExecutorEntry entry = ExecutorEntry::from_json(e);
            if (full_runtime_) entry.label = util::fix_mojibake(entry.label);
            if (full_runtime_ && prepare_workers) {
                CoreInfo latest = cores_->default_core(entry.kind);
                if (!latest.id.empty()) entry.core_id = latest.id;
                entry.config = build_worker_config(entry);
            } else if (full_runtime_ && entry.kind == "maaend") {
                EmulatorInstance instance;
                set_saved_maaend_close_mode(entry, !entry.emulator_id.empty() &&
                    emulators_->get(entry.emulator_id, instance));
            }
            executors_[entry.id] = entry;
        }
    }

    // 需持 mtx_：启动时锁竞争/读盘失败会让核验基线缺失，此后任何写操作都应先
    // 补取基线，而不是让整个进程生命周期内的执行器增删改被永久拒绝。
    void ensure_exec_state_loaded() {
        if (!executor_disk_loaded_) load_executors();
    }

    bool adb_owned_by_other_executor(const std::string& exec_id, const std::string& addr,
                                     std::string& owner_label, std::string& emu_name) const {
        owner_label.clear();
        emu_name.clear();
        if (addr.empty() || !emulators_) return false;
        const auto emus = emulators_->list();
        for (const auto& other : executors()) {
            if (other.id == exec_id || other.emulator_id.empty()) continue;
            for (const auto& inst : emus) {
                if (inst.id == other.emulator_id && inst.adb_serial() == addr) {
                    owner_label = other.label.empty() ? other.id : other.label;
                    emu_name = inst.name.empty() ? inst.id : inst.name;
                    return true;
                }
            }
        }
        return false;
    }

    // 解绑托管模拟器时清理残留的托管连接字段，避免回退继续连到原模拟器。
    void clear_stale_managed_connect_locked(ExecutorEntry& e, const std::string& old_emu_id,
                                            const mj::Value* new_connect_patch = nullptr) const {
        if (e.connect.is_object()) {
            if (e.connect.get_str("managed_emulator_id", "") == old_emu_id) {
                e.connect.members().erase("managed_emulator_id");
            }
            std::string old_serial;
            EmulatorInstance old_inst;
            if (emulators_ && emulators_->get(old_emu_id, old_inst)) old_serial = old_inst.adb_serial();
            const bool explicit_addr = new_connect_patch && new_connect_patch->has("address");
            if (!explicit_addr && !old_serial.empty() && e.connect.get_str("address", "") == old_serial) {
                e.connect.members().erase("address");
                e.connect.members().erase("adb_path");
            }
        }
    }

    // 绑定前置：只有 MAA / MaaEnd / SRC 能挂托管模拟器，实例必须真实存在且游戏类型匹配。
    bool validate_emulator_binding_locked(const ExecutorEntry& e, const std::string& emu_id,
                                          std::string& err) const {
        const std::string want_game = expected_game_for_kind(e.kind);
        if (want_game.empty()) {
            err = "只有 MAA / MaaEnd / StarRailCopilot 执行器可绑定托管模拟器";
            return false;
        }
        EmulatorInstance inst;
        if (!emulators_->get_current(emu_id, inst, err)) return false;
        if (inst.is_base || inst.frozen) {
            err = "基础镜像已冻结，不能被绑定或调用；请从基础镜像创建副本后再绑定";
            return false;
        }
        if (!inst.game.empty() && inst.game != want_game) {
            err = "模拟器游戏类型（" + inst.game + "）与执行器（" + e.kind + "）不匹配";
            return false;
        }
        const std::string base_id = emulators_->default_base_id(inst.game);
        if (!base_id.empty() && inst.base_image_id.empty()) {
            err = "只有基于基础镜像创建的模拟器才能被绑定执行器";
            return false;
        }
        return true;
    }

    // 一次性提交：新配置整体写临时文件再原子替换，落盘成功后才改进程内状态。
    // 受影响执行器正在启动中则拒绝，避免半新半旧。
    bool commit_executor_edits_locked(const std::map<std::string, ExecutorEntry>& changes,
                                      std::vector<std::string>& restart, std::string& err) {
        if (changes.empty()) return true;
        std::map<std::string, ExecutorEntry> staged = executors_;
        for (auto& kv : changes) {
            ExecutorEntry next = kv.second;
            auto old = staged.find(kv.first);
            if (!next.emulator_id.empty() &&
                (old == staged.end() || old->second.emulator_id != next.emulator_id) &&
                !validate_emulator_binding_locked(next, next.emulator_id, err)) return false;
            if (full_runtime_) next.config = build_worker_config(next);
            if (old != staged.end() && old->second.worker &&
                mj::Value::dump(old->second.config) != mj::Value::dump(next.config)) {
                restart.push_back(kv.first);
            }
            staged[kv.first] = next;
        }
        if (!persist_executors_locked(staged, err)) return false;
        for (auto& kv : changes) {
            auto it = staged.find(kv.first);
            if (it != staged.end()) executors_[kv.first] = it->second;
        }
        return true;
    }

    // Do not overwrite another process's committed changes with a stale snapshot.
    bool persist_executors_locked(const std::map<std::string, ExecutorEntry>& staged,
                                  std::string& err) {
        ExecutorFileLock disk_lock;
        if (!disk_lock) { err = "无法锁定执行器配置，请稍后重试"; return false; }
        // 兜底：上游入口都会先补取基线；真到这里说明基线仍缺失。重载后让调用方
        // 用新基线重试，避免拿陈旧 staged 快照覆盖磁盘。
        if (!executor_disk_loaded_) {
            load_executors();
            err = "执行器状态已重新加载，请重试本次操作";
            return false;
        }
        std::string bytes;
        bool exists = false;
        mj::Value entries;
        if (!executor_disk_loaded_ || !read_executor_file(bytes, exists, entries) ||
            exists != executor_disk_exists_ || bytes != executor_disk_bytes_) {
            err = "执行器配置无法核验或已由其他进程修改，请重新打开 AutoHub";
            return false;
        }
        // Refresh under the same cross-process lock as remove_emulator().
        for (const auto& kv : staged) {
            const auto& id = kv.second.emulator_id;
            auto old = executors_.find(kv.first);
            if (id.empty() || (old != executors_.end() && old->second.emulator_id == id)) continue;
            if (!validate_emulator_binding_locked(kv.second, id, err)) return false;
        }
        mj::Value doc = mj::Value::object();
        if (full_runtime_) {
            mj::Value arr = mj::Value::array();
            for (const auto& kv : staged) arr.push(kv.second.to_json());
            doc.set("executors", std::move(arr));
        } else {
            // Only change the binding; preserve unknown fields and other entries.
            if (!mj::try_parse(bytes, doc)) return false;
            for (auto& item : doc["executors"].items()) {
                const auto key = item.get_str("id", "");
                const auto prev = executors_.find(key);
                const auto next = staged.find(key);
                if (prev != executors_.end() && next != staged.end() &&
                    prev->second.emulator_id != next->second.emulator_id)
                    item.set("emulator_id", next->second.emulator_id);
            }
        }
        auto next_bytes = mj::Value::dump_pretty(doc);
        const auto path = executor_file_path();
        const auto tmp = path + ".staged-" + util::random_hex(16);
        const auto tmp_w = util::utf8_to_wide(tmp);
        if (!util::write_file(tmp, next_bytes) ||
            !MoveFileExW(tmp_w.c_str(), util::utf8_to_wide(path).c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(tmp_w.c_str());
            err = "保存执行器配置失败";
            return false;
        }
        executor_disk_bytes_ = std::move(next_bytes);
        executor_disk_exists_ = true;
        return true;
    }

    // LLM 配置以设置存储为唯一事实来源（UI 保存后立即生效）。
    // config.json 的 llm 段只保留旧版兼容：settings 未填 api_key 时回退；
    // temperature / max_tokens / timeout_sec 不在 AppSettings 里，继续读 config.json。
    void load_llm_config() {
        AppSettings st = settings_->get();
        llm_proxy_ = st;   // r24：把 HTTP/SOCKS5 代理设置一并交给 LlmPlanner::chat
        if (!st.llm_base_url.empty()) llm_cfg_.base_url = st.llm_base_url;
        llm_cfg_.api_key = st.llm_api_key;
        if (!st.llm_model.empty()) llm_cfg_.model = st.llm_model;
        if (auto* llm = config_.find("llm")) {
            if (llm_cfg_.api_key.empty()) llm_cfg_.api_key = llm->get_str("api_key", "");
            if (auto* t = llm->find("temperature"); t && t->is_number())
                llm_cfg_.temperature = t->as_double();   // 原先 get_int 把 0.2 截成 0
            llm_cfg_.max_tokens = (int)llm->get_int("max_tokens", (int64_t)llm_cfg_.max_tokens);
            llm_cfg_.timeout_sec = (int)llm->get_int("timeout_sec", (int64_t)llm_cfg_.timeout_sec);
        }
    }

    void schedule_save() {
        // r24：last_save_ 改原子；compare-exchange 保证只有一个线程进入落盘
        const uint64_t now = GetTickCount64();
        uint64_t prev = last_save_.load(std::memory_order_relaxed);
        if (now - prev < 1000) return;
        if (!last_save_.compare_exchange_strong(prev, now)) return;   // 有并发者已接管本轮
        save_state();
    }

    void save_state() {
        // r24：快照与落盘同锁。worker 回调线程可能有多路（每执行器一条 reader）
        // 并发调用；util::write_file 的 .tmp 撞车时会退化成非原子直写。
        std::lock_guard<std::mutex> lk(save_mtx_);
        mj::Value v = mj::Value::object();
        v.set("updated_at", util::now_sec());
        v.set("plans", plans(50));
        mj::Value data = mj::Value::object();
        {
            std::lock_guard<std::mutex> lk(data_mtx_);
            for (auto& kv : data_) data.set(kv.first, kv.second);
        }
        v.set("data", std::move(data));
        util::write_file(util::data_sub("state") + "\\state.json",
                         mj::Value::dump_pretty(v));
    }

    mj::Value config_;
    const bool full_runtime_;
    std::unique_ptr<AccountStore> accounts_;
    std::unique_ptr<CoreManager> cores_;
    std::unique_ptr<EmulatorManager> emulators_;
    std::unique_ptr<SettingsStore> settings_;
    LlmPlanner::Config llm_cfg_;
    AppSettings llm_proxy_;   // r24：chat 需要复用的代理/凭据快照

    mutable std::mutex mtx_;
    std::string executor_disk_bytes_;
    std::string last_exec_error_;
    bool executor_disk_exists_ = false;
    bool executor_disk_loaded_ = false;
    std::map<std::string, ExecutorEntry> executors_;

    std::mutex ev_mtx_;
    std::vector<std::shared_ptr<HubEvent>> events_;
    uint64_t event_seq_ = 0;   // protected by ev_mtx_
    std::mutex data_mtx_;
    std::map<std::string, mj::Value> data_;

    std::map<std::string, std::string> running_task_;   // exec_id -> 当前运行任务
    std::set<std::string> seq_running_;                 // 正在运行任务串的 exec_id
    std::set<std::string> exec_stop_flags_;             // 按执行器停止信号
    struct TrackedThread {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };

    void track_seq_thread(std::thread t, std::shared_ptr<std::atomic<bool>> done) {
        std::vector<std::thread> finished;
        {
            std::lock_guard<std::mutex> lk(tp_mtx_);
            for (auto it = seq_threads_.begin(); it != seq_threads_.end(); ) {
                if (it->done && it->done->load(std::memory_order_acquire)) {
                    if (it->thread.joinable()) finished.push_back(std::move(it->thread));
                    it = seq_threads_.erase(it);
                } else {
                    ++it;
                }
            }
            seq_threads_.push_back(TrackedThread{ std::move(t), std::move(done) });
        }
        for (auto& ft : finished) {
            if (ft.joinable()) ft.join();
        }
    }

    std::vector<TrackedThread> seq_threads_;            // 异步序列线程（tp_mtx_ 保护，析构全量 join）
    int active_seq_count_ = 0;                          // 异步任务串计数（tp_mtx_ 保护）
    std::condition_variable seq_cv_;
    std::mutex sched_wait_mtx_;
    std::condition_variable sched_cv_;
    std::map<std::string, std::map<std::string, std::string>> task_result_;
    mutable std::mutex tp_mtx_;
    std::map<std::string, std::map<std::string, std::map<std::string, mj::Value>>>
        task_params_;   // exec_id -> task -> key -> value
    uint64_t last_tp_save_ = 0;   // r24：仅在 tp_mtx_ 内读写
    bool tp_pending_ = false;     // r24：节流窗口内待落盘的尾写（tp_mtx_ 保护）
    bool tp_needs_flush_ = false; // r24：析构兜底标志（tp_mtx_ 保护）

    std::mutex plans_mtx_;
    std::vector<Plan> plans_;
    std::atomic<bool> stop_flag_{ false };
    std::atomic<bool> stopping_{ false };
    std::thread exec_thread_;   // r24：赋值前必须 detach 旧线程，否则 std::terminate
    std::atomic<uint64_t> last_save_{ 0 };   // r24：worker 回调/执行/backend 三线并发节流
    std::mutex save_mtx_;   // r24：序列化 state.json 的快照+落盘，防并发交错写

    // 调度器（构造起线程，析构 stopping_ + 有界等待回收）
    std::thread sched_thread_;
    std::thread resource_thread_;
    std::atomic<bool> sched_done_{ false };
    mj::Value schedules_ = mj::Value::object();   // schedules.json 镜像
    mutable std::mutex sched_mtx_;
    mj::Value smart_ = mj::Value::object();       // smart-agent.json 镜像（关注数值/触发基线）
    mutable std::mutex smart_mtx_;

    mutable std::mutex dev_mtx_map_lk_;
    std::map<std::string, std::shared_ptr<std::mutex>> dev_mtx_map_;
    std::mutex game_upd_mtx_;
    // 随执行器启停：同步在途集合、失败冷却、刚停止后的宽限（follow_sync_mtx_ 保护）
    mutable std::mutex follow_sync_mtx_;
    std::condition_variable follow_sync_cv_;
    std::set<std::string> follow_sync_inflight_;
    // 正在自动拉起模拟器的执行器集合（tp_mtx_ 保护）：拉起期间即算“工作状态”，
    // 让 UI 指示灯变蓝 / 显示「运行中」，并在日志输出「正在拉起模拟器」。
    mutable std::set<std::string> follow_launching_;
    std::map<std::string, double> follow_sync_retry_after_;
    std::map<std::string, double> follow_stop_grace_;
    std::mutex follow_op_map_mtx_;
    std::map<std::string, std::shared_ptr<FollowGate>> follow_gates_;
    std::map<std::string, double> game_upd_checked_;
};

} // namespace hub
