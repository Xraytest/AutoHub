// 适配器接口：MAA / MaaEnd 统一抽象
#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "json.hpp"

namespace hub {

struct AdapterEvent {
    std::string app;        // maa | maaend
    std::string source;     // 原始 message / msg id
    std::string category;   // connection | task | node | subtask | info | error
    std::string what;
    std::string task;
    int64_t task_id = 0;
    mj::Value details = mj::Value::object();
    std::string raw;
};

struct AppStatus {
    std::string kind;
    std::string name;
    std::string install_dir;
    std::string version;
    std::string core_dll;
    bool available = false;
    std::string error;          // 加载/发现错误
    std::string conn = "unknown";   // unknown|disconnected|connecting|connected|failed
    std::string run = "idle";       // idle|running|stopping|failed
    std::string last_error;
    // 控制器
    std::string ctrl_mode;
    int64_t ctrl_hwnd = 0;
    // 适配器实际解析后的方法位标志（-1 = 未解析，回退到配置原值）
    int64_t screencap_method = -1;
    int64_t mouse_method = -1;
    int64_t keyboard_method = -1;
    int res_w = 0, res_h = 0;
    std::string uuid;
    std::string resource_hash;
    int64_t task_count = 0;
    std::string log_state;      // MaaCore 侧日志目录是否设置成功
    // 游戏客户端与 Agent 连接实况（MaaEnd <-> 终末地 / MAA Win32）
    bool game_running = false;
    std::string game_title;
    int agents_alive = 0;
    int agents_total = 0;
    bool offline_abort = false; // 资源载入异常/OfflineConfirm 弹窗导致任务链中止
};

class IAdapter {
public:
    virtual ~IAdapter() = default;

    virtual bool discover(const mj::Value& cfg) = 0;
    virtual bool load() = 0;
    virtual void unload() = 0;
    virtual bool connect() = 0;
    virtual void disconnect() = 0;
    virtual bool is_connected() = 0;
    virtual bool run_task(const std::string& task, const mj::Value& params, int64_t& out_task_id) = 0;
    virtual bool stop() = 0;
    virtual bool is_running() = 0;
    virtual AppStatus status() const = 0;
    virtual std::vector<mj::Value> task_catalog() const = 0;
    // 官方预置任务分组（按界面顺序，[{name,label,order,default_expand}]）；无分组返回空数组
    virtual mj::Value task_groups() const { return mj::Value::array(); }
    // 官方任务预设队列（MaaEndCore tasks/preset：name/label/description/tasks[{name,enabled,option}]）
    virtual mj::Value task_presets() const { return mj::Value::array(); }

    // 无头诊断：只构造 {"entry":..., "override":{...}}，不 post。
    // MaaEnd 的任务名到 pipeline 节点要靠这层映射，没连设备也能先在本地核对构造结果；
    // 不支持的执行器返回 false。
    virtual bool build_override(const std::string& task, const mj::Value& params, mj::Value& out) {
        (void)task; (void)params; (void)out;
        return false;
    }

    // 任务前置准备。MaaEnd 的 pretask（LaunchGamePC 等）由 agent 子进程完成，
    // 不是 pipeline 节点，直接 post 给 tasker 会秒失败；这一步负责把设备带到
    // 可执行任务的现场。返回 false 只记录，不阻断整串任务。
    virtual bool prepare(const mj::Value& params, std::string& err) {
        (void)params; (void)err;
        return true;
    }

    // 取出并清空事件队列（worker 循环调用）
    virtual std::vector<AdapterEvent> drain_events() = 0;

protected:
    void emit(AdapterEvent ev) {
        std::lock_guard<std::mutex> lk(ev_mtx_);
        ev.app = kind_;
        events_.push_back(std::move(ev));
        // 与 Hub 事件保留量对齐：一次 MaaEnd 全套约 3k sink 事件，worker 只在处理
        // RPC 命令后 drain_events()，1000 上限会在密集节点事件突发时丢掉较早事件。
        if (events_.size() > 20000) events_.erase(events_.begin(), events_.begin() + 10000);
    }

    mutable std::mutex ev_mtx_;
    std::vector<AdapterEvent> events_;
    std::string kind_;
};

} // namespace hub
