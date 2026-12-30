// AutoHub 原生窗口应用（Win32 + 自绘 GUI）
// 布局：左侧 = 执行器列表（可新建/删除，每个执行器 = 一个独立的 MAA/MaaEnd 实例）
//       主区 = 选中执行器的 MAA 风格实例页 / 全局页（账号管理、核心管理、智能规划、事件日志）
#pragma once
#include <atomic>
#include "util.hpp"   // ProcHandle / util 辅助
#include <functional>
#include <initializer_list>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "accounts.hpp"
#include "core_manager.hpp"
#include "gui.hpp"
#include "hub.hpp"
#include "json.hpp"
#include "stage_catalog.hpp"
#include "pixel_paint.hpp"
#include "util.hpp"
#include "config_import.hpp"

namespace hub {

// 任务勾选状态（按执行器）
struct TaskUiState {
    bool checked = false;
    bool once = false;          // 仅生效一次（官方右键语义，不写入配置）
    bool selected = false;      // 当前选中项（右侧展示其设置，对应 MAA 左列选中）
    bool open = false;
    std::map<std::string, mj::Value> params;
};

class AutoHubWindow {
public:
    AutoHubWindow(HINSTANCE hInst, mj::Value config, bool offscreen = false, bool no_backend = false);
    ~AutoHubWindow();

    bool create();
    // 离屏渲染指定页面到 PNG（窗口不可见，仅用于验证）
    bool render_to_file(const std::string& page, const std::string& png_path);
    // 调试用访问器（--dump-render 等待目录就绪）
    std::vector<ExecutorEntry> debug_executors() { return hub_->executors(); }
    mj::Value debug_catalog(const std::string& id, double ttl = 0) {
        return hub_->executor_catalog(id, ttl);
    }
    void debug_refresh_snapshot() { refresh_snapshot(); }
    void debug_refresh_snapshot_fast() { refresh_snapshot_fast(); }
    void debug_set_page(const std::string& page) { page_ = page; }
    void debug_set_prts_sub(int sub) { prts_sub_ = sub; prts_attr_new_ = false; }
    void debug_select_task(const std::string& task, const std::string& exec_id = "");
    void debug_select_exec(const std::string& exec_id);
    void debug_show_advanced() { advanced_view_ = true; }
    void debug_open_add_task();
    void debug_open_end_preset();
    void debug_apply_end_preset(const std::string& name);
    void debug_open_ctx_menu(const std::string& task);
    void debug_open_new_exec();
    void debug_open_core_download() { show_core_download_ = true; }
    void debug_open_emulator_config() { open_emulator_config(); }
    void debug_force_emulator_config_ready() {
        debug_emu_config_ready_ = true;
        new_emu_game_ = 0;
        emu_game_chosen_ = true;
        debug_emu_base_ready_ = true;
    }
    void debug_emulator_config_building() {
        show_emulator_config_ = true;
        new_emu_game_ = 2;
        emu_game_chosen_ = true;
        debug_emu_base_busy_ = true;
        debug_emu_base_progress_ = 42;
        debug_emu_base_stage_ = "下载游戏包";
    }
    void debug_open_new_emu();
    void debug_open_edit_schedule(bool smart_agent);
    void debug_open_sched_detail(const std::string& exec_id = "");
    void debug_open_sched_batch_edit();
    void debug_open_emu_preview(const std::string& id) { start_emu_preview(id); }
    static std::string task_type_name(const std::string& key);
    std::vector<std::string> debug_task_keys(const std::string& id);
    void debug_duplicate_task(const std::string& id, const std::string& key);
    // 离屏缩放性能基准：预置日志历史，模拟尺寸拖动与结束后的完整重绘
    void debug_seed_logs(int count);
    std::string debug_resize_bench(int steps = 48);
    // 离屏画布尺寸（真实窗口客户区为 800x600；不设置就按这个值建）
    void debug_set_client_size(int w, int h) { dump_w_ = w; dump_h_ = h; }
    // 离屏渲染专用：注入一条假的更新检查结果，用于核对「更新检查」面板的排版
    void debug_set_update_info(const UpdateInfo& ui) {
        std::lock_guard<std::mutex> lk(upd_mtx_);
        update_info_ = ui;
        has_update_info_ = true;
    }
    int run();

private:
    static LRESULT CALLBACK wnd_proc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle_msg(HWND, UINT, WPARAM, LPARAM);
    void on_paint(HDC dc, RECT client);
    void paint_client(HDC target, RECT rc);

    // 页面
    // 原生标题栏：窗口标题对齐官方 UpdateWindowTitle（实例名 + 连接地址）
    void sync_window_title();
    std::wstring win_title_;      // 上次写入的标题，避免每帧 SetWindowTextW
    bool topmost_ = false;
    bool auto_reload_ = false;   // 官方 EnableAutoReload（自动重载资源）
    // 任务切换过渡动画（官方 TransitioningContentControl 简化实现）
    std::string panel_anim_task_;      // 正在动画的任务
    std::string panel_anim_exec_;      // 动画所属执行器
    double panel_anim_t0_ = 0;         // 动画开始时间（秒）
    int panel_anim_dir_ = 1;           // 1=向下进入, -1=向上进入
    static constexpr double PANEL_ANIM_MS = 140.0;
    void draw_top_tabs(RECT r);
    // 左侧栏：执行器列表 + 所有非执行器页面入口（账号/核心/规划/日志/设置）
    void draw_left_rail(RECT r);
    static constexpr int RAIL_W = 190;
    // 右下角 GIF 挂件（官方 GifImage：100x100、可拖拽、右键切换）
    void draw_gif_widget(RECT client);
    int gif_x_ = -1, gif_y_ = -1;          // -1 = 默认右下角
    bool gif_dragging_ = false;
    int gif_drag_dx_ = 0, gif_drag_dy_ = 0;
    bool gif_hidden_ = true;   // 默认隐藏（无内置 GIF 资源，避免遮挡内容）
    // 执行器列表：一个执行器 = 一个独立的 MAA/MaaEnd 实例，常驻左侧栏
    void draw_executor_list(RECT r);
    static constexpr int EXEC_ROW_H = 26;
    // 右列日志区（官方 TaskQueueView Column=2）
    void draw_log_column(RECT area, const std::string& id, const std::string& kind);
    void merge_log_history(const mj::Value& events);
    void clear_log_history(const std::string& id, int64_t cleared_ts);
    void poll_wait_and_stop();
    void page_welcome(RECT content);
    void page_executor(RECT content);
    void draw_add_task_overlay(RECT area, const std::string& id, const std::string& kind,
                               bool busy = false);
    void draw_post_action(RECT area, const std::string& id);
    void draw_preset_overlay(RECT area, const std::string& id, bool busy);
    bool apply_maaend_preset(const std::string& id, const mj::Value& preset, bool notify = true);
    void draw_task_ctx_menu();
    void draw_rename_box(RECT area, const std::string& id);
    void draw_new_exec_overlay();
    void draw_edit_exec_overlay();
    void draw_exec_ctx_menu();
    void open_edit_executor(const std::string& id);
    void save_nav_state();
    void draw_power_countdown_overlay();
    static void execute_power_action(const std::string& kind);
    void save_task_alias();
    void load_task_alias();
    void save_task_order();
    void load_task_order();
    std::string kind_of(const std::string& id) const;
    void save_post_action(const std::string& id);
    std::wstring post_action_desc(const std::string& id);
    void load_post_action();
    mj::Value post_action_copy(const std::string& id);
    bool run_post_actions(const std::string& id, const mj::Value& pa);
    void apply_startup_connect(const std::string& id);
    void save_task_list();
    void load_task_list();       // MAA 1:1 实例页
    void save_task_checks();     // 左列勾选状态（官方队列状态会持久化）
    void load_task_checks();
    void sync_task_checks(const std::string& id,
                          const std::vector<std::pair<std::string, mj::Value>>& tasks);
    std::string next_task_key(const std::string& id, const std::string& type) const;
    void duplicate_task(const std::string& id, const std::string& key);
    void remove_task(const std::string& id, const std::string& key);
    void request_remove_task(const std::string& id, const std::string& key);
    void add_task_instance(const std::string& id, const std::string& type);
    void clear_once_states(const std::string& id);
    std::vector<std::pair<std::string, mj::Value>> ordered_task_entries(
        const std::string& id, const std::vector<mj::Value>& catalog);
    // 官方 CopilotView（自动战斗）
    void page_copilot(RECT content);
    // 官方 ToolboxView（小工具）
    void page_toolbox(RECT content);
    void page_schedules(RECT content);
    void page_schedule_detail(RECT content, const mj::Value& snap);
    void draw_edit_schedule_overlay();
    void draw_batch_edit_schedule_overlay();
    void open_edit_schedule(const mj::Value* entry = nullptr, const std::string& default_exec = "");
    std::string browse_file_dialog(const wchar_t* title, const wchar_t* filter);
    std::string browse_folder_or_config_dialog();
    static std::string read_clipboard_utf8(HWND owner);

    struct CopilotFileEntry {
        std::string cat;   // main | sss | paradox | local
        std::string path;
        std::string title;
        std::string stage;
        std::string details;
        std::string opers_summary;
        std::string minimum_required;
        bool metadata_valid = false;
    };
    static bool read_copilot_metadata(const std::string& path, CopilotFileEntry& entry);
    void refresh_copilot_list(const std::string& maa_install_dir, bool force = false);
    void inspect_copilot_file(const std::string& path);
    bool resolve_copilot_params(const std::string& id, mj::Value& params,
                                std::string& error) const;
    void action_fetch_copilot_code(const std::string& code_or_url);
    void open_external_url(const std::string& url);
    void copilot_sync_operbox(const std::string& exec_id);
    void copilot_rate_web(int web_id, int rating);
    void push_ui_log(const std::string& exec_id, const std::string& text, const char* category = "info");

    std::string copilot_path_;
    std::map<std::string, bool> copilot_opt_;
    std::string copilot_stage_;
    int copilot_type_ = 0;            // 0=Copilot 1=SSSCopilot 2=ParadoxCopilot
    int copilot_tab_ = 0;             // 0=主线/故事集 1=保全派驻 2=悖论模拟 3=其他活动
    int copilot_loop_ = 1;
    int copilot_support_ = 1;         // 0=不用 1=补漏(按需) 2=随机
    bool copilot_use_support_ = false;// 借助战开关（对齐 MAA：勾选后才选策略）
    std::string copilot_support_name_;
    bool copilot_use_list_ = false;   // 多作业模式
    std::vector<std::string> cp_list_paths_;   // 作业列表（文件路径，按添加顺序）
    std::vector<std::string> cp_list_names_;   // 对应「关卡名」覆盖（空 = 用 JSON 关卡名）
    std::vector<bool> cp_list_checked_;        // 是否参与多作业执行（官方 IsChecked）
    std::vector<bool> cp_list_raid_;           // 是否突袭（官方 IsRaid）
    std::vector<bool> cp_list_nav_override_;   // 是否用名称覆盖导航名
    int cp_list_sel_ = -1;
    // 追加自定干员（官方 UserAdditional：name / skill 0..3 / module 0..4）
    std::string cp_add_name_in_;
    int cp_add_skill_in_ = 0;
    int cp_add_module_in_ = 0;        // 0=不使用模组 1=χ 2=γ 3=α 4=Δ
    bool cp_add_edit_ = false;
    std::vector<std::string> cp_add_name_;
    std::vector<int> cp_add_skill_;
    std::vector<int> cp_add_module_;
    // 官方 Copilot 剩余功能
    bool copilot_use_formation_ = false;   // 使用编队
    int copilot_formation_index_ = 1;      // 编队 1..4
    bool copilot_enable_operbox_ = false;  // 使用一图流数据辅助编队
    bool copilot_loop_enabled_ = false;    // 循环次数开关（保全/其他活动单作业）
    int copilot_web_id_ = 0;               // 来自 PRTS 的作业 ID（>0 显示评价）
    bool copilot_rated_ = false;           // 本次已评价
    std::string copilot_video_url_;        // 视频链接（doc.details 中 BV/av）
    std::string copilot_map_url_;          // 自动战斗地图坐标
    std::string copilot_fetched_for_;      // 自动拉取防重复（路径框内的代码）
    bool copilot_prefs_loaded_ = false;    // 首次进入 Copilot 页从设置载入
    bool cp_list_loaded_ = false;          // 首次进入 Copilot 页加载作业列表
    // 一图流辅助编队（设置写在 Copilot 页内，持久化到 settings.json）
    bool yituliu_enabled_ = false;         // 从一图流获取干员数据（官方 EnableOperBoxYituliuApi）
    std::string yituliu_token_;            // 一图流 OpenAPI Token
    bool operbox_usable_ = false;          // data/OperBoxData.json 可用（source=yituliu 且有 skills）
    std::string operbox_sync_text_;        // 上次同步时间 MM/dd HH:mm:ss
    bool operbox_syncing_ = false;
    bool operbox_cfg_open_ = false;        // 展开一图流配置区
    bool operbox_state_inited_ = false;
    double operbox_state_checked_ = 0.0;
    std::string operbox_sync_note_;        // 同步结果提示
    bool copilot_clip_auto_ = false;
    std::string copilot_last_clip_;
    std::string copilot_scan_dir_;
    bool copilot_scanned_ = false;
    bool copilot_scanning_ = false;
    std::string copilot_inspecting_path_;
    mutable std::mutex copilot_mtx_;
    std::vector<CopilotFileEntry> copilot_files_;
    std::string copilot_preview_path_;
    std::string copilot_type_bound_path_;
    CopilotFileEntry copilot_preview_;
    std::string fetched_copilot_path_;   // msg_mtx_ 保护：神秘代码拉取回传给 UI 线程
    int fetched_copilot_web_id_ = 0;     // msg_mtx_ 保护：拉取到的 PRTS 作业 ID
    std::vector<std::string> fetched_copilot_set_paths_;   // msg_mtx_ 保护：作业集拉取结果

    // ToolboxView（小工具）
    int toolbox_tab_ = 0;             // 0=公招 1=仓库与干员 2=生息演算 3=小游戏 4=视频识别
    int tb_ra_theme_ = 0;             // 0=Tales 1=Fire
    int tb_ra_mode_ = 0;              // 0=无存档 1=读档
    std::string tb_ra_tools_;
    int tb_ra_batches_ = 16;
    int tb_ra_inc_ = 0;
    bool tb_ra_clear_store_ = false;
    // 小游戏（对齐 MAA GUI Toolbox → 小游戏：按官方分组选条目 + 对应选项）
    std::string tb_mg_selected_ = "SS@Store@Begin";
    std::string tb_mg_mid_for_;            // 中列缓存对应的小游戏条目（切换条目时复位滚动与高度）
    bool tb_mg_shop_instrument_ = false;   // 活动商店常用黑名单：数据增补仪
    bool tb_mg_shop_stick_ = false;        // 数据增补条
    bool tb_mg_shop_lmd_ = false;          // 龙门币
    bool tb_mg_shop_furniture_ = false;    // 家具零件
    bool tb_mg_shop_other_ = false;        // 其他自定义商品
    std::string tb_mg_shop_blacklist_;     // 其他自定义商品（分号分隔）
    bool tb_mg_use_normal_token_ = false;  // 自动提升潜能：中坚信物不足时使用普通信物
    int tb_mg_secret_ending_ = 0;          // 隐秘战线结局 A..E
    std::string tb_mg_secret_event_;       // 隐秘战线优先系列事件（空/支援作战平台/游侠/诡影迷踪）
    int tb_mg_sp_season_ = 1;              // 卫戍协议主题 0=盟约 1=规程
    int tb_mg_sp_mode_ = 0;                // 0=刷角标 1=刷分
    int tb_mg_sp_target_ = 0;              // 0=金色角标(3) 1=彩色角标(6)
    int tb_mg_sp_runs_ = 60;               // 目标通关局数
    // 小游戏·生息演算（官方 ReclamationUserControl 选项）
    int tb_mg_ra_theme_ = 1;               // 0=Fire 1=Tales 2=RelaunchAnchor
    int tb_mg_ra_mode_ = 1;                // 0=无存档 1=有存档 16=RA1 32=RA15 48=RA4
    std::string tb_mg_ra_tools_;
    int tb_mg_ra_inc_ = 0;                 // 0=连点 1=长按
    int tb_mg_ra_batches_ = 16;
    bool tb_mg_ra_clear_store_ = true;
    // 小游戏·像素画自动填色
    pixel_paint::Image pp_source_;
    pixel_paint::Prepared pp_prepared_;
    pixel_paint::Options pp_opts_;
    pixel_paint::ConvertResult pp_result_;
    bool pp_has_source_ = false;
    bool pp_has_result_ = false;
    std::string pp_status_;
    HBITMAP pp_preview_bmp_ = nullptr;
    bool pp_swipe_ = true;
    int pp_grid_delay_ = 0;
    bool pp_drag_active_ = false;
    POINT pp_drag_start_{ 0, 0 };
    float pp_drag_orig_x_ = 0, pp_drag_orig_y_ = 0, pp_drag_orig_w_ = 1, pp_drag_orig_h_ = 1;
    std::string pp_pending_path_;          // 拖拽/剪贴板/文件选择后待载入
    std::string pp_pending_text_;          // 剪贴板文字待渲染
    bool pp_pending_clipboard_ = false;    // 待读取剪贴板图片/文件
    int toolbox_log_w_ = 0;
    std::string tb_video_path_;
    int tb_depot_sub_ = 0;            // 0=仓库物品 1=干员Box

    // 统一 AutoHub 定时计划页与编辑弹窗
    int sched_filter_ = 0;            // 0=全部 1=已启用 2=MAA 3=MaaEnd
    std::set<std::string> sched_collapsed_;   // 兼容旧状态（新界面改为进入详情）
    bool sched_detail_open_ = false;          // 当前进入某执行器的全部定时详情
    std::string sched_detail_exec_;            // 详情对应的执行器 id
    std::set<std::string> sched_selected_;     // 详情中勾选的定时 id（批量操作）
    bool sched_batch_del_armed_ = false;       // 批量删除二次确认
    bool show_batch_sched_ = false;
    bool batch_sched_enabled_apply_ = false;
    bool batch_sched_enabled_ = true;
    bool batch_sched_times_apply_ = false;
    std::string batch_sched_times_ = "04:00";
    bool batch_sched_wd_apply_ = false;
    bool batch_sched_wd_[7] = { true, true, true, true, true, true, true };
    bool batch_sched_force_apply_ = false;
    bool batch_sched_force_ = false;
    bool batch_sched_close_apply_ = false;
    bool batch_sched_close_ = false;
    bool batch_sched_config_apply_ = false;
    std::string batch_sched_config_ = "Default";
    std::string batch_sched_error_;
    bool show_edit_sched_ = false;
    std::string edit_sched_id_;
    int edit_sched_exec_idx_ = 0;
    std::vector<std::string> edit_sched_exec_ids_;
    bool edit_sched_enabled_ = true;
    bool edit_sched_agent_ = false;
    std::string edit_sched_times_ = "04:00";
    bool edit_sched_wd_[7] = { true, true, true, true, true, true, true };
    bool edit_sched_force_ = false;
    bool edit_sched_close_ = false;
    std::string edit_sched_config_ = "Default";
    std::string edit_sched_source_;
    bool edit_sched_exec_orphan_ = false;    // 打开编辑时原执行器已不存在
    bool edit_sched_exec_touched_ = false;   // 本次编辑中用户重新选过执行器
    void page_executors(RECT content);
    void draw_core_download_overlay();
    void draw_emulator_config_overlay();
    void page_cores(RECT content);
    void page_emulators(RECT content);
    void draw_emu_management_overlay(RECT client);
    void open_emulator_config();
    void open_new_emu();
    bool start_emu_base_build(const std::string& game);
    void run_emu_base_build(const std::string& game);
    bool queue_emu_management(bool create, std::string game = {}, std::string name = {},
                              int cpu_cores = 4, int ram_mb = 5120);
    void draw_emu_preview_overlay();
    void start_emu_preview(const std::string& id);
    void stop_emu_preview();
    bool emu_preview_active() const { return !emu_preview_id_.empty(); }
    void set_account_binding_notice(const std::string& notice);
    void refresh_account_profiles();
    void page_prts(RECT content);
    void draw_prts_planner(RECT content);
    void draw_prts_attrs(RECT content);
    void draw_prts_stage_research(RECT content);
    void page_events(RECT content);
    void page_settings(RECT content);

    // MAA 官方任务显示名（取自 MaaWpfGui Res/Localizations/zh-cn.xaml）
    std::wstring display_name(const std::string& kind, std::string task);
    // MaaEnd 任务名→官方 label（取自 interface 的 locales），随快照变化重建

    const std::map<std::string, std::wstring>& end_labels();
    std::map<std::string, std::wstring> end_label_;
    std::string end_label_sig_;

    // 后台
    void backend_loop();
    void poll_task_states();
    bool post_action(std::function<void()> fn, const std::string& busy_text);
    bool post_emu_action(const std::string& emu_id, const std::string& pending_text,
                         std::function<void()> fn, const std::string& busy_text);
    void defer_ui(std::function<void()> fn);
    void refresh_snapshot();
    void refresh_snapshot_fast();   // 即时快照：只读持久化文件，启动首帧用
    void refresh_stage_activity();
    void ensure_stage_catalog(const std::string& id);
    std::string stage_server(const std::string& id) const;
    void set_notice(const std::string& s);

    // 动作
    void action_create_executor();
    void action_save_edit_executor();
    void action_delete_executor(const std::string& id);
    void action_connect(const std::string& id);
    void action_disconnect(const std::string& id);
    void action_run(const std::string& id, const std::string& task, const mj::Value& params);
    void action_run_checked(const std::string& id);
    void action_run_from(const std::string& id, const std::string& from_task);
    std::vector<std::pair<std::string, mj::Value>> collect_checked_steps(
        const std::string& id, const std::string& from_task = "");
    void launch_ui_sequence(const std::string& id,
                            std::vector<std::pair<std::string, mj::Value>> steps,
                            const char* label_notice);
    void action_propose(const std::string& goal, const std::string& planner);
    void action_execute(const std::string& plan_id);
    void action_reject(const std::string& plan_id);
    void action_stop_exec();
    void action_check_update(const std::string& core_id);
    void action_auto_update(const std::string& kind);   // 一键：检查 → 下载 → 设为默认
    void action_save_settings();
    void action_import_config();

    // 数据辅助（返回拷贝：快照会被后台线程整体替换，指针会悬空）
    bool find_executor(const std::string& id, mj::Value& out) const;
    bool is_exec_busy(const std::string& id, const mj::Value& ex) const;
    int scale_dpi(int px) const { return dpi_ == 96 ? px : MulDiv(px, dpi_, 96); }
    int unscale_dpi(int px) const { return dpi_ == 96 ? px : MulDiv(px, 96, dpi_); }
    RECT logical_client_rect() const {
        RECT cl{ 0, 0, 0, 0 };
        if (hwnd_) GetClientRect(hwnd_, &cl);
        return { 0, 0, unscale_dpi(cl.right), unscale_dpi(cl.bottom) };
    }
    void refresh_system_theme();
    std::vector<mj::Value> catalog_of(const std::string& kind) const;
    // 执行器的官方预置任务分组（MaaEnd interface.json group；MAA 为空）
    std::vector<mj::Value> task_groups_of(const std::string& id) const;
    std::vector<mj::Value> task_presets_of(const std::string& id) const;
    mj::Value snapshot_fields(std::initializer_list<const char*> keys) const;
    mj::Value snapshot_exec_data(const std::string& id) const;
    // 取 executor 的 catalog 并按 task_order_（用户拖拽顺序）重排；
    // action_run_from / action_run_checked 共用同一排序口径（与左列显示一致）。
    std::vector<mj::Value> ordered_catalog_items(const std::string& id);
    // 两处「已勾选则运行」循环体逐字节相同（r9 合并）：命中勾选→组参数→运行→
    // 「仅一次」复位。返回本次是否成功启动。定义在 app_window.cpp 类外，规避 LTCG
    // 隐式 inline 双份发射（见 review-20261112-lighten 第三节末行教训）。
    bool run_item_if_checked(const std::string& id, const std::string& name);

    HINSTANCE hInst_ = nullptr;
    HWND hwnd_ = nullptr;
    std::unique_ptr<Hub> hub_;
    mj::Value config_;
    bool offscreen_ = false;    // 离屏模式：窗口永不显示（仅测试/渲染用）
    bool no_backend_ = false;   // 离屏基准：不启动后台 worker 与刷新定时器
    int dump_w_ = 0, dump_h_ = 0;   // 离屏客户区尺寸，0 = 用真实窗口的 800x600

    int topbar_h_ = 36;   // 官方 TabItem 高度约 30，加内边距
    int dpi_ = 96;        // 当前窗口 DPI（离屏模式固定 96）

    gui::Gui gui_;
    gui::Input input_;
    HDC mem_dc_ = nullptr;
    HBITMAP mem_bmp_ = nullptr;
    HGDIOBJ mem_old_bmp_ = nullptr;
    void* mem_bits_ = nullptr;
    SIZE mem_size_{ 0, 0 };
    bool in_size_move_ = false;     // 交互式移动/缩放模态循环中（WM_ENTERSIZEMOVE）
    bool move_sized_ = false;       // 本轮交互循环内已发生 WM_SIZE
    uint64_t full_paints_ = 0;
    uint64_t preview_paints_ = 0;
    uint64_t log_layout_rebuilds_ = 0;
    uint64_t log_wrap_rebuilds_ = 0;
    uint64_t last_move_paint_ms_ = 0;
    std::function<void()> deferred_ui_;

    // UI 状态
    std::string page_ = "executor";        // executor | accounts | cores | planner | events
    std::string selected_exec_;
    std::map<std::string, std::map<std::string, TaskUiState>> task_ui_;
    // 首次打开某执行器时按官方预设初始化勾选
    std::map<std::string, bool> task_ui_seeded_;
    // 终末地「添加新任务」面板中折叠的官方分组（执行器 id → 折叠的分组名）
    std::map<std::string, std::set<std::string>> task_group_collapsed_;
    // 任务面板参数同步控制（r24 P0：不再每帧从 Hub 拷贝参数并写回 task-params.json）
    std::string panel_synced_key_;      // 上次同步的 "exec|task"
    std::set<std::string> panel_loaded_; // 已从 Hub 同步过参数的 (exec,task)
    bool panel_params_stale_ = true;    // 导入配置等外部写入后置脏，下一帧重新加载
    std::mutex stage_mtx_;
    std::string stage_activity_text_;
    uint64_t stage_activity_revision_ = 0;
    double stage_activity_checked_ = 0.0;
    std::string stage_catalog_key_;
    std::string stage_catalog_loading_key_;
    bool stage_catalog_ready_ = false;
    stage_catalog::StageCatalog stage_catalog_pending_;
    stage_catalog::StageCatalog stage_catalog_;
    std::map<std::string, float> scroll_;
    // 滚动区内容高度（上一帧实测；scroll_ 的键一一对应）
    std::map<std::string, int> content_h_;
    // 左列拖拽排序（对应 MAA 的 dd:DragDrop）
    std::map<std::string, std::vector<std::string>> task_order_;  // 执行器 -> 任务顺序
    std::string drag_pending_task_;  // 按下待判定的任务（超过 4px 才进入拖拽）
    int drag_start_y_ = -1;
    std::string drag_task_;          // 正在拖拽的任务名
    int drag_y_ = -1;                // 拖拽中的鼠标 y
    int drop_before_ = -1;           // 插入位置索引
    bool task_split_open_ = false;   // 左列底部 SplitButton（反选 / 清空）展开菜单
    // 任务设置区视图切换：false=常规设置 true=高级设置（官方 ButtonGroup）
    bool advanced_view_ = false;
    // 任务项右键菜单（官方 ContextMenu）
    bool ctx_menu_open_ = false;
    int ctx_menu_x_ = 0, ctx_menu_y_ = 0;
    std::string ctx_menu_task_;
    std::string ctx_menu_exec_;
    std::string renaming_task_;
    std::string rename_exec_;
    std::string rename_buf_;
    std::map<std::string, std::string> task_alias_;   // exec|task -> 别名

    // 新建执行器表单
    // 「完成后动作设置」浮层（官方 TaskQueue.PostAction.Settings）
    bool show_post_action_ = false;
    mutable std::mutex pa_mtx_;
    std::map<std::string, mj::Value> post_action_;
    std::string pending_power_action_;
    double pending_power_deadline_ = 0.0;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    // 「添加新任务」浮层（官方左列底部 TaskQueue.AddTask）
    bool show_add_task_ = false;
    // MaaEnd「官方预设队列」浮层：基于 MaaEndCore 内置 tasks/preset 一键替换当前队列
    bool show_preset_modal_ = false;
    // r32：帧初「有浮层开着」快照。用来区分「本帧刚按下打开浮层」的那次按键，
    // 否则浮层的「点外部关闭」会在同一帧把它自己关掉。
    bool modal_open_prev_ = false;
    std::string add_task_filter_;
    // exec_id -> 左列显示的任务集（空 = 显示全部）
    std::map<std::string, std::set<std::string>> task_list_;
    // 执行器 -> 已勾选任务；没有记录 = 首次使用，默认全部勾选
    std::map<std::string, std::set<std::string>> task_checks_;
    std::map<std::string, std::set<std::string>> task_ui_init_;
    bool show_new_exec_ = false;
    bool show_core_download_ = false;   // 引导页「去下载核心」弹出式下载窗口
    bool show_emulator_config_ = false; // 引导页「去配置模拟器」弹出式配置窗口
    bool debug_emu_config_ready_ = false; // 离屏渲染用：强制展示第二步表单
    int new_kind_ = 0;
    std::string new_label_;
    // 编辑执行器浮层 & 左侧列表右键菜单
    bool exec_ctx_open_ = false;
    int exec_ctx_x_ = 0, exec_ctx_y_ = 0;
    std::string exec_ctx_id_;
    bool show_edit_exec_ = false;
    std::string edit_exec_id_;
    std::string edit_exec_kind_;
    std::string edit_label_;
    int edit_emu_idx_ = 0;
    std::vector<std::string> edit_emu_ids_;
    std::string edit_conn_adb_;
    std::string edit_conn_addr_;
    std::string edit_conn_cfg_;
    int edit_conn_touch_ = 0;             // 0=maatouch 1=minitouch 2=adb
    int edit_end_sc_ = 0;                 // 0=screendc 1=framepool 2=dxgidesktopdup 3=gdi 4=printwindow
    int edit_end_mm_ = 0;                 // 0=seize 1=sendmessage 2=postmessage 3=legacyevent
    int edit_end_km_ = 0;                 // 0=seize 1=sendmessage 2=postmessage 3=legacyevent
    bool edit_confirm_del_ = false;
    // 绑定下拉在打开弹窗时冻结 id 与标签：快照变化不会让选项和保存值错位
    std::vector<std::wstring> edit_emu_labels_;
    bool edit_emu_changed_ = false;   // 只有用户改过才提交 emulator_id
    bool edit_saving_ = false;        // UI 线程：已提交保存，等待结果
    // 上次页面记忆 + MAA 日志清空时间戳
    std::string last_saved_page_;
    std::string last_saved_exec_;
    std::map<std::string, int64_t> maa_log_cleared_ts_;
    // 每个执行器独立保留日志历史，避免 Hub 的全局事件缓冲被其他执行器挤掉。
    std::mutex log_mtx_;
    std::map<std::string, std::vector<mj::Value>> log_history_;
    uint64_t last_log_event_seq_ = 0;   // 已并入 log_history_ 的 Hub 事件序号
    std::set<std::string> log_seen_;
    std::set<std::string> log_follow_tail_;
    // 日志列行缓存：格式化与折行只对新增事件做一次，避免每帧重解析/重量宽。
    // 仅 UI 线程读写（log_history_ 本身仍由 log_mtx_ 保护）。
    struct LogRow { std::wstring time, text; COLORREF col = 0; int height = 26; };
    struct LogBaseRow { std::wstring time, text; COLORREF col = 0; };
    struct LogRowsCache {
        bool valid = false;        // 格式化基行对主题/清空时间戳有效
        bool rows_valid = false;   // 折行结果对 maxw 有效
        int maxw = -1;
        COLORREF theme_bg = 0;
        int64_t cleared_ts = 0;
        size_t processed = 0;      // 已处理的历史事件条数
        size_t wrapped_base = 0;   // rows 已覆盖的 base 行数
        std::string last_id;       // 第 processed 条事件的 id，用于确认前缀未变
        std::vector<LogBaseRow> base;   // 与窗口宽度无关的格式化结果
        std::vector<LogRow> rows;       // 按当前 maxw 折行后的可见行
    };
    std::map<std::string, LogRowsCache> log_rows_cache_;
    // 右键「等待并停止」：等到本次 StageDrops 或 10 分钟上限。
    std::string wait_stop_exec_;
    double wait_stop_started_ = 0.0;
    static constexpr double WAIT_STOP_TIMEOUT_SEC = 600.0;
    // 一次性状态由序列线程交回 UI 线程清理，原始 checked 始终保持不变。
    std::mutex once_mtx_;
    std::set<std::string> once_completed_;
    std::string confirm_remove_exec_;
    std::string confirm_remove_task_;
    // 执行器管理表单
    int exec_form_kind_ = 0;
    std::string exec_form_label_;
    std::string exec_del_confirm_;
    // 设置表单
    int set_proxy_mode_ = 0;      // 0 none 1 http 2 socks5
    std::string set_proxy_host_ = "127.0.0.1";
    std::string set_proxy_port_ = "7890";
    std::string set_proxy_user_, set_proxy_pass_;
    std::string set_cdk_;
    std::string set_llm_url_ = "https://api.deepseek.com";
    std::string set_llm_key_, set_llm_model_ = "deepseek-chat";
    bool set_llm_enabled_ = false;
    // 启动设置（官方 StartSettings）
    std::string set_theme_ = "light";   // 界面主题 light|dark|system
    bool set_auto_start_ = false;
    bool set_start_min_ = false;
    bool set_start_run_ = false;
    // 更新设置（官方 VersionUpdateSettings）
    bool set_upd_check_ = true;
    bool set_upd_sched_ = true;
    bool set_upd_dl_ = false;
    bool set_upd_install_ = false;
    int  set_upd_channel_ = 0;   // 0=正式版 1=测试版 2=Nightly
    int  set_upd_source_ = 0;    // 0=自动 1=GitHub 2=Mirror酱
    std::string set_gh_token_;
    bool settings_loaded_ = false;
    int set_inf_maa_ = 0;       // 0=自动 1=CPU 2=DirectML 3=WebGPU
    int set_inf_maaend_ = 0;    // 同上（按核心类型分别保存）
    std::map<std::string, int> settings_nav_anchors_;   // 设置分组 → 内容滚动偏移
    std::string settings_nav_active_;                   // 点击跳转后保持选中的分类
    float settings_nav_target_scroll_ = -1.0f;
    // 规划
    int planner_sel_ = 0;
    std::string goal_ = "清理所有执行器的今日日常，理智/体力富余时继续刷关";
    std::string last_plan_json_;
    // PRTS 子页面 / 全属性配置
    int prts_sub_ = 0;
    std::atomic<bool> account_binding_changed_{false}; // 后台绑定成功，通知绘制线程刷新参数
    std::string prts_attr_sig_;
    std::string prts_attr_report_;
    std::string prts_attr_sel_;
    std::string prts_attr_buf_id_;
    std::string prts_attr_label_, prts_attr_identifier_, prts_attr_notes_;
    std::string prts_attr_login_phone_, prts_attr_login_password_;
    bool prts_attr_auto_login_ = false;
    int prts_attr_game_ = 0;      // 0=MAA 1=MaaEnd
    int prts_attr_server_ = 0;
    int prts_attr_match_ = 0;
    bool prts_attr_enabled_ = true;
    bool prts_attr_new_ = false;
    std::string prts_new_label_, prts_new_identifier_, prts_new_notes_;
    std::string prts_new_login_phone_, prts_new_login_password_;
    bool prts_new_auto_login_ = false;
    int prts_new_game_ = 0, prts_new_server_ = 0, prts_new_match_ = 0;
    std::string prts_stage_input_;
    int prts_stage_kind_ = 0;
    std::wstring prts_stage_notice_;
    std::string prts_stage_ops_;
    int prts_stage_exec_idx_ = 0;
    std::vector<std::string> prts_stage_exec_ids_;
    bool prts_stage_running_ = false;
    bool prts_stage_loaded_ = false;
    std::string prts_stage_report_;
    std::string prts_stage_error_;
    std::string prts_stage_saved_path_;
    std::mutex prts_stage_mtx_;
    // 核心
    std::string core_msg_;
    std::string account_binding_notice_;
    std::mutex msg_mtx_;   // 保护后台写入、界面读取的提示状态
    UpdateInfo update_info_;
    std::map<std::string, UpdateInfo> update_infos_;
    std::mutex upd_mtx_;   // 保护 update_info_ / has_update_info_（backend 写、UI 读）
    bool has_update_info_ = false;

    mutable std::mutex snap_mtx_;
    mj::Value snap_ = mj::Value::object();
    uint64_t snap_version_ = 0;
    uint64_t snap_seen_ = 0;

    std::thread backend_;
    std::atomic<bool> running_{ false };
    std::mutex action_mtx_;
    std::deque<std::pair<std::function<void()>, std::string>> actions_;

    // 下载进度 / 更新串行化
    std::atomic<int> dl_progress_{ -1 };
    std::atomic<bool> update_checking_{ false };
    double last_update_check_ = 0;
    bool startup_checked_ = false;   // backend 线程独占：启动检查是否已尝试过
    std::string dl_stage_;
    std::map<std::string, double> last_auto_conn_;

    // 自托管模拟器工厂状态
    std::string emu_msg_;
    // msg_mtx_ 保护：按实例的「已受理/进行中」提示，以及后端当前动作文案
    std::map<std::string, std::string> emu_pending_;
    std::string action_now_;
    int edit_save_state_ = 0;   // 0=无 1=成功 2=失败
    std::string edit_save_err_;
    std::string emu_management_pending_;  // msg_mtx_
    bool show_new_emu_ = false;
    int new_emu_game_ = 0;
    int new_emu_cpu_ = 4;
    int new_emu_ram_mb_ = 5120;
    std::string new_emu_name_;
    std::string emu_confirm_del_;
    std::string emu_confirm_name_;
    double last_emu_refresh_ = 0.0;
    bool emu_game_chosen_ = false;          // 当前弹窗已选定游戏并触发镜像准备
    std::atomic<bool> emu_base_busy_{ false };
    std::atomic<int> emu_base_progress_{ -1 };
    std::string emu_base_game_;             // msg_mtx_
    std::string emu_base_stage_;            // msg_mtx_
    std::string emu_base_error_;            // msg_mtx_
    bool debug_emu_base_ready_ = false;
    bool debug_emu_base_busy_ = false;
    int debug_emu_base_progress_ = -1;
    std::string debug_emu_base_stage_;

    // 模拟器画面预览：关闭只收起预览，模拟器继续在后台运行
    std::string emu_preview_id_;
    std::thread emu_preview_thread_;
    std::atomic<bool> emu_preview_run_{ false };
    std::mutex emu_frame_mtx_;
    HBITMAP emu_frame_bmp_ = nullptr;
    int emu_frame_w_ = 0;
    int emu_frame_h_ = 0;

    // 画面预览的触控映射：把预览区里的点击/拖动换算成设备坐标后发给 adb input
    RECT emu_dst_{};              // 上一帧画面在客户区的位置（逻辑像素）
    int emu_dev_w_ = 0;           // 设备画面宽（=emu_frame_w_ 绘制时的快照）
    int emu_dev_h_ = 0;
    std::string emu_touch_serial_;
    bool emu_touch_active_ = false;
    POINT emu_touch_start_{};
    uint64_t emu_touch_start_ms_ = 0;
    // scrcpy 预览通道：优先用它（低延迟视频 + 自带触控），不可用时回退到 adb 抓帧
    HANDLE emu_scrcpy_proc_ = nullptr;     // scrcpy 进程句柄（只用存活判断和结束）
    std::thread emu_scrcpy_watch_;
    std::atomic<bool> emu_scrcpy_run_{ false };
    std::string emu_scrcpy_title_;
    bool start_emu_scrcpy(const std::string& id, const std::string& serial);
    void stop_emu_scrcpy();
    static std::string find_scrcpy_exe();

    bool emu_touch_begin(int x, int y);
    void emu_touch_end(int x, int y);
    void emu_touch_send(bool tap, int x0, int y0, int x1, int y1, int ms);

    static const UINT WM_APP_SNAP = WM_APP + 1;
    static const UINT WM_APP_IMPORT = WM_APP + 2;   // backend 线程完成导入 -> UI 线程合并任务列表
    static const UINT WM_APP_TRAY = WM_APP + 3;     // r25：托盘回调（NIM v4：事件=LOWORD(lParam)）
    static const UINT WM_APP_DEFERRED = WM_APP + 4; // 延后到 WM_PAINT 之外执行的模态对话框
    static const UINT_PTR TIMER_REFRESH = 1;
    // ---- r25：系统托盘（此前全仓没有一次 Shell_NotifyIcon，关窗=进程结束） ----
    static const WORD kTrayId = 1;                  // 本窗口唯一图标 uID
    static const int IDM_TRAY_SHOW = 0x4D01;        // 托盘右键菜单：显示主界面
    static const int IDM_TRAY_EXIT = 0x4D02;        // 托盘右键菜单：真正退出
    bool tray_added_ = false;                       // NIM_ADD 成功，负责 NIM_DELETE
    bool tray_exiting_ = false;                     // 托盘「退出」置位：WM_CLOSE 不再拦截
    bool tray_hint_shown_ = false;                  // 首次隐藏到托盘时发一条气泡
    UINT wm_taskbar_created_ = 0;                   // Explorer 重启重建托盘图标
    UINT wm_activate_ = 0;                          // 单实例再次启动时唤醒已驻留窗口
    int tray_retry_ticks_ = 0;                      // 开机自启时壳尚未就绪的重试计数
    HICON tray_icon_ = nullptr;                     // 托盘当前引用的小图标
    HICON tray_big_ = nullptr;                      // WM_SETICON(ICON_BIG) 持有的自绘图标
    HICON tray_small_ = nullptr;                    // WM_SETICON(ICON_SMALL) + 托盘图标
    static HICON make_icon(int sx, int sy);         // GDI 自绘，无 .rc/.ico 资源
    void tray_add();
    void tray_remove();
    void tray_show();
    void tray_menu(POINT pos);
    void tray_balloon(const wchar_t* title, const wchar_t* text);

    // 导入动作的跨线程交接：backend 线程写入（import_mtx_ 保护），
    // UI 线程在 WM_APP_IMPORT 里取走并合并进 task_list_
    std::mutex import_mtx_;
    mj::Value import_task_lists_;   // { exec_id: [任务名...] }
    // 上次导入选过的安装目录（记住位置，下次直接停在那）
    std::string import_path_ = "C:\\Program Files";
};

} // namespace hub
