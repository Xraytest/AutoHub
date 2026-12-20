// 应用设置：更新代理、镜像源、LLM 配置（持久化到 state\settings.json）
#pragma once
#include <functional>
#include <string>

#include "json.hpp"
#include "util.hpp"

namespace hub {

struct AppSettings {
    // 更新代理
    std::string proxy_mode = "none";     // none | http | socks5
    std::string proxy_host = "127.0.0.1";
    int proxy_port = 7890;
    std::string proxy_user;              // 可选
    std::string proxy_pass;              // 可选
    // Mirror酱 CDK（可选，填了优先使用）
    std::string mirrorchyan_cdk;
    // LLM
    std::string llm_base_url = "https://api.deepseek.com";
    std::string llm_api_key;
    std::string llm_model = "deepseek-chat";
    bool llm_enabled = false;
    // 启动设置（官方 StartSettings）
    bool auto_start = false;          // 开机自动启动
    bool start_minimized = false;     // 启动后直接最小化
    bool start_run = false;           // 启动后直接运行
    // 更新设置（对齐 MAA 官方 Update 组：VersionType / UpdateSource / GitHubToken /
    // CheckOnStartup / CheckOnSchedule / AutoDownloadUpdatePackage / AutoInstallUpdatePackage）
    bool update_check_on_start = true;      // 启动时检查更新
    bool update_check_on_schedule = true;   // 定时检查（运行期间每 6 小时）
    bool update_auto_download = false;      // 自动下载更新包
    bool update_auto_install = false;       // 自动安装（下载后切换为默认核心）
    // 核心管理页每张核心卡的「自动更新」开关（r28）：该类核心是否参与自动更新；
    // 检查到新版后按 update_auto_download / update_auto_install 两级策略处理
    bool update_auto_maa = false;           // MAA 核心自动更新
    bool update_auto_maaend = false;        // MaaEnd 核心自动更新
    bool update_auto_src = false;           // StarRailCopilot 核心自动更新
    std::string update_version_type = "stable";  // 默认更新渠道（未单独设置的核心）：stable | beta | nightly
    std::string update_channel_maa;               // MAA 更新渠道：空=沿用默认；stable | beta | nightly
    std::string update_channel_maaend;            // MaaEnd 更新渠道：空=沿用默认；stable | beta
    std::string update_source = "auto";          // 更新源：auto | github | mirrorchyan
    std::string github_token;                    // GitHub API Token（提高限额）
    // 界面主题（官方 GuiSettings）：light | dark | system
    std::string theme = "light";
    // 定时计划页布局样式：double = 双列（默认，选双列即恒为双列）| single = 单列
    std::string sched_layout = "double";
    // 上次浏览页面与选中执行器记忆
    std::string last_page = "executor";
    std::string last_exec_id;
    // 自动战斗（Copilot）官方持久化选项：一图流 Token/开关、使用编队、一图流辅助编队
    std::string yituliu_token;
    bool yituliu_enabled = false;
    bool copilot_operbox_assist = false;
    bool copilot_use_formation = false;
    int copilot_formation_index = 1;
    // 推理后端（按核心类型区分）：auto | cpu | directml | webgpu
    // MAA 走 MaaCore 静态选项（OCR），MaaEnd 走 MaaFramework 资源选项。
    std::string inference_maa = "auto";
    std::string inference_maaend = "auto";

    static std::string normalize_inference_backend(const std::string& v) {
        if (v == "cpu" || v == "directml" || v == "webgpu") return v;
        return "auto";
    }

    static std::string normalize_update_channel(const std::string& v) {
        if (v == "beta" || v == "nightly") return v;
        return "stable";
    }

    // 按核心类型解析生效更新渠道。MAA 支持 stable/beta/nightly；MaaEnd 只有
    // stable/beta（nightly 视为预发布测试版）；SRC 上游只有正式版。
    std::string update_channel_for(const std::string& kind) const {
        if (kind == "src") return "stable";
        if (kind == "maa") {
            return normalize_update_channel(
                update_channel_maa.empty() ? update_version_type : update_channel_maa);
        }
        if (kind == "maaend") {
            std::string ch = normalize_update_channel(
                update_channel_maaend.empty() ? update_version_type : update_channel_maaend);
            return ch == "nightly" ? "beta" : ch;
        }
        return normalize_update_channel(update_version_type);
    }

    mj::Value to_json() const {
        mj::Value v = mj::Value::object();
        mj::Value p = mj::Value::object();
        p.set("mode", proxy_mode);
        p.set("host", proxy_host);
        p.set("port", proxy_port);
        p.set("user", proxy_user);
        p.set("pass", proxy_pass);
        v.set("proxy", std::move(p));
        v.set("mirrorchyan_cdk", mirrorchyan_cdk);
        mj::Value l = mj::Value::object();
        l.set("enabled", llm_enabled);
        l.set("base_url", llm_base_url);
        l.set("api_key", llm_api_key);
        l.set("model", llm_model);
        v.set("llm", std::move(l));
        // 启动 / 更新设置
        mj::Value st = mj::Value::object();
        st.set("auto_start", auto_start);
        st.set("start_minimized", start_minimized);
        st.set("start_run", start_run);
        st.set("update_check_on_start", update_check_on_start);
        st.set("update_check_on_schedule", update_check_on_schedule);
        st.set("update_auto_download", update_auto_download);
        st.set("update_auto_install", update_auto_install);
        st.set("update_auto_maa", update_auto_maa);
        st.set("update_auto_maaend", update_auto_maaend);
        st.set("update_auto_src", update_auto_src);
        st.set("update_version_type", update_version_type);
        st.set("update_channel_maa", update_channel_maa);
        st.set("update_channel_maaend", update_channel_maaend);
        st.set("update_source", update_source);
        st.set("github_token", github_token);
        v.set("startup_update", std::move(st));
        v.set("theme", theme);
        mj::Value ui = mj::Value::object();
        ui.set("last_page", last_page);
        ui.set("last_exec_id", last_exec_id);
        ui.set("sched_layout", sched_layout);
        v.set("ui", std::move(ui));
        mj::Value cp = mj::Value::object();
        cp.set("yituliu_token", yituliu_token);
        cp.set("yituliu_enabled", yituliu_enabled);
        cp.set("operbox_assist", copilot_operbox_assist);
        cp.set("use_formation", copilot_use_formation);
        cp.set("formation_index", copilot_formation_index);
        v.set("copilot", std::move(cp));
        mj::Value inf = mj::Value::object();
        inf.set("maa", inference_maa);
        inf.set("maaend", inference_maaend);
        v.set("inference", std::move(inf));
        return v;
    }

    static AppSettings from_json(const mj::Value& v) {
        AppSettings s;
        if (auto* p = v.find("proxy")) {
            s.proxy_mode = p->get_str("mode", "none");
            s.proxy_host = p->get_str("host", "127.0.0.1");
            s.proxy_port = (int)p->get_int("port", 7890);
            s.proxy_user = p->get_str("user", "");
            s.proxy_pass = p->get_str("pass", "");
        }
        s.mirrorchyan_cdk = v.get_str("mirrorchyan_cdk", "");
        if (auto* l = v.find("llm")) {
            s.llm_enabled = l->get_bool("enabled", false);
            s.llm_base_url = l->get_str("base_url", s.llm_base_url);
            s.llm_api_key = l->get_str("api_key", "");
            s.llm_model = l->get_str("model", s.llm_model);
        }
        if (auto* su = v.find("startup_update")) {
            s.auto_start = su->get_bool("auto_start", false);
            s.start_minimized = su->get_bool("start_minimized", false);
            s.start_run = su->get_bool("start_run", false);
            s.update_check_on_start = su->get_bool("update_check_on_start", true);
            s.update_check_on_schedule = su->get_bool("update_check_on_schedule", true);
            s.update_auto_download = su->get_bool("update_auto_download", false);
            s.update_auto_install = su->get_bool("update_auto_install", false);
            s.update_auto_maa = su->get_bool("update_auto_maa", false);
            s.update_auto_maaend = su->get_bool("update_auto_maaend", false);
            s.update_auto_src = su->get_bool("update_auto_src", false);
            s.update_version_type = su->get_str("update_version_type", "stable");
            std::string cm = su->get_str("update_channel_maa", "");
            std::string ce = su->get_str("update_channel_maaend", "");
            s.update_channel_maa = cm.empty() ? "" : normalize_update_channel(cm);
            s.update_channel_maaend = ce.empty() ? "" : normalize_update_channel(ce);
            if (s.update_channel_maaend == "nightly") s.update_channel_maaend = "beta";
            s.update_source = su->get_str("update_source", "auto");
            s.github_token = su->get_str("github_token", "");
        }
        s.theme = v.get_str("theme", "light");
        if (auto* ui = v.find("ui")) {
            s.last_page = ui->get_str("last_page", "executor");
            s.last_exec_id = ui->get_str("last_exec_id", "");
            // 只认 single；缺省和异常值都回到默认双列
            s.sched_layout = ui->get_str("sched_layout", "double") == "single" ? "single" : "double";
        }
        if (auto* cp = v.find("copilot")) {
            s.yituliu_token = cp->get_str("yituliu_token", "");
            s.yituliu_enabled = cp->get_bool("yituliu_enabled", false);
            s.copilot_operbox_assist = cp->get_bool("operbox_assist", false);
            s.copilot_use_formation = cp->get_bool("use_formation", false);
            s.copilot_formation_index = (int)cp->get_int("formation_index", 1);
            if (s.copilot_formation_index < 1 || s.copilot_formation_index > 4) s.copilot_formation_index = 1;
        }
        if (auto* inf = v.find("inference")) {
            s.inference_maa = normalize_inference_backend(inf->get_str("maa", "auto"));
            s.inference_maaend = normalize_inference_backend(inf->get_str("maaend", "auto"));
        }
        return s;
    }

    // 生成 WinHTTP 的代理参数字符串（空 = 不使用命名代理）
    // HTTP 代理: "http=host:port"（同时用于 https）
    // SOCKS5:   "socks=host:port"（Win10 1903+ 支持 socks= 前缀）
    std::wstring winhttp_proxy() const {
        if (proxy_mode == "none" || proxy_host.empty() || proxy_port <= 0) return L"";
        std::wstring w = util::utf8_to_wide(proxy_host) + L":" + std::to_wstring(proxy_port);
        if (proxy_mode == "socks5") return L"socks=" + w;
        return L"http=" + w;
    }
    std::wstring winhttp_bypass() const {
        return L"localhost;127.0.0.1;<local>";
    }
};

class SettingsStore {
public:
    explicit SettingsStore(std::string state_dir) : dir_(std::move(state_dir)) { load(); }

    AppSettings get() const {
        std::lock_guard<std::mutex> lk(mtx_);
        return s_;
    }

    // 保存失败要让调用方感知（原先 update 丢弃写盘结果，UI 永远提示"已保存"）
    bool update(const std::function<void(AppSettings&)>& fn) {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            fn(s_);
        }
        return save();
    }

private:
    void load() {
        std::lock_guard<std::mutex> lk(mtx_);
        std::string path = dir_ + "\\settings.json";
        std::string content;
        if (util::read_file(path, content)) {
            mj::Value v;
            if (mj::try_parse(content, v)) {
                s_ = AppSettings::from_json(v);
                return;
            }
            // 主文件损坏：留证据再尝试备份（原子写后不应再发生，兼容修复旧损伤）
            MoveFileExW(util::utf8_to_wide(path).c_str(),
                        util::utf8_to_wide(path + ".corrupt").c_str(),
                        MOVEFILE_REPLACE_EXISTING);
        } else if (!util::file_exists(path)) {
            return;   // 首次运行：安静地用默认值
        }
        // 上一份好内容兜底
        std::string bak;
        if (util::read_file(dir_ + "\\settings.json.bak", bak) && !bak.empty()) {
            mj::Value v;
            if (mj::try_parse(bak, v)) {
                s_ = AppSettings::from_json(v);
                util::write_file(path, mj::Value::dump_pretty(s_.to_json()));
                return;
            }
        }
    }

    bool save() {
        std::lock_guard<std::mutex> lk(mtx_);
        std::string path = dir_ + "\\settings.json";
        // 滚动备份：覆盖前把上一份内容留作 .bak（load 失败时的恢复源）
        if (util::file_exists(path))
            CopyFileW(util::utf8_to_wide(path).c_str(),
                      util::utf8_to_wide(path + ".bak").c_str(), FALSE);
        return util::write_file(path, mj::Value::dump_pretty(s_.to_json()));
    }

    std::string dir_;
    mutable std::mutex mtx_;
    AppSettings s_;
};

} // namespace hub
