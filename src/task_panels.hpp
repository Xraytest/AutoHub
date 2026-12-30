// MAA 官方任务设置面板（1:1 复刻 MaaWpfGui/Views/UserControl/TaskQueue/*.xaml）
// 每个面板对应官方的一个 TaskUserControl，标签取自官方 zh-cn 本地化。
#pragma once
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "gui.hpp"
#include "json.hpp"
#include "stage_catalog.hpp"

namespace hub {

using gui::CheckState;

// 面板绘制上下文：把 Gui + 布局矩形 + 参数读写传进去
using ParamMap = std::map<std::string, mj::Value>;

struct PanelCtx {
    gui::Gui& g;
    int x, y, right;      // 内容区左边界、当前 y、右边界
    ParamMap& params;     // 任务参数（读/写）
    const std::string& exec_id;
    const std::string& task;
    std::string kind;        // maa | maaend | src
    bool advanced = false;   // 官方「常规设置 / 高级设置」两页：同一面板只画其中一页
    std::function<std::string(const wchar_t*, const wchar_t*)> pick_file = nullptr;
    std::function<void(const std::string&, const wchar_t*, const wchar_t*)> pick_file_async = nullptr;
    std::function<const stage_catalog::StageCatalog*()> stage_catalog = nullptr;
    // 滚动可视区下边界 + 最后一个「完整落在可视区内」的控件底边：
    // 画完后把 safe_bottom..visible_bottom 这段回填背景，避免末行控件被裁成半截。
    int visible_bottom = 0x3fffffff;
    int safe_bottom = 0;
    void note_bottom(int b) {
        if (b <= visible_bottom && b > safe_bottom) safe_bottom = b;
    }
    // r24：dirty 感知写入。控件没被操作时不再回写 params，避免用帧初值覆盖
    // 外部（backend 导入线程）刚写入 Hub 的参数；未改动帧由调用方对比
    // before/params 决定零持久化写回。

    // 便捷读取
    bool get_bool(const std::string& k, bool def = false) const {
        auto it = params.find(k);
        if (it == params.end()) return def;
        const mj::Value& v = it->second;
        return (v.is_bool() || v.is_number()) ? v.as_bool() : def;
    }
    void set_bool(const std::string& k, bool v, bool dirty = true) {
        if (dirty) params[k] = mj::Value(v);
    }
    bool get_once(const std::string& k) const {
        auto it = params.find(std::string("__once_") + k);
        return it != params.end() && it->second.as_bool();
    }
    void set_once(const std::string& k, bool v, bool dirty = true) {
        if (!dirty) return;
        if (v) params[std::string("__once_") + k] = mj::Value(true);
        else params.erase(std::string("__once_") + k);
    }
    int get_int(const std::string& k, int def = 0) const {
        auto it = params.find(k);
        if (it == params.end()) return def;
        const mj::Value& v = it->second;
        return v.is_number() ? (int)v.as_int() : def;
    }
    void set_int(const std::string& k, int v, bool dirty = true) {
        if (dirty) params[k] = mj::Value((int64_t)v);
    }
    std::string get_str(const std::string& k, const std::string& def = "") const {
        auto it = params.find(k);
        if (it == params.end()) return def;
        const mj::Value& v = it->second;
        return v.is_string() ? v.as_string() : def;
    }
    void set_str(const std::string& k, const std::string& v, bool dirty = true) {
        if (dirty) params[k] = mj::Value(v);
    }
    // 绕过 set_* 的写入若也要参与脏判定，可用此入口（dirty=false 时不改 params）
    bool touch(const std::string& k, const mj::Value& v, bool dirty = true) {
        if (dirty) params[k] = v;
        return dirty;
    }

    // 用官方 catalog 声明的 default 预填充尚未设置的参数
    // （官方面板打开时就应显示默认值，而不是空白/0）
    void apply_defaults(const std::vector<mj::Value>* specs) {
        if (!specs) return;
        for (auto& p : *specs) {
            std::string key = p.get_str("name", "");
            if (key.empty() || !p.has("default")) continue;
            if (params.find(key) != params.end()) continue;
            mj::Value d = p["default"];
            // MAA 用 INT_MAX 表示"无限"；归一化为 -1，UI 显示"无限"
            if (d.is_number() && d.as_int() >= 2147483647) {
                params[key] = mj::Value((int64_t)-1);
            } else {
                params[key] = d;
            }
        }
    }
};

// ---- 通用小部件 ----
inline void pc_group_title(PanelCtx& c, const std::wstring& title) {
    c.g.group_title(c.x, c.y, title);
    c.note_bottom(c.y + 15);
}

// 左侧标签：放得下单行；放不下时按宽折成两行（最多两行，第二行省略），
// 不再把「每次执行时最大招募次数」这类标签截成半句省略号。
inline void pc_label(PanelCtx& c, RECT r, const std::wstring& label) {
    const int avail = r.right - r.left;
    if (label.empty() || avail <= 0) return;
    HFONT f = c.g.font_small;
    if (c.g.text_size(label, f).cx <= avail) {
        c.g.text_clipped(r, label, c.g.theme.dim, f);
        return;
    }
    std::wstring l1, l2;
    int used = 0;
    for (wchar_t ch : label) {
        int cw = c.g.text_size(std::wstring(1, ch), f).cx;
        if (l2.empty()) {
            if (!l1.empty() && used + cw > avail) { l2 += ch; used = cw; }
            else { l1 += ch; used += cw; }
        } else {
            l2 += ch;
        }
    }
    if (c.g.text_size(l2, f).cx > avail) l2 = c.g.ellipsize(l2, avail, f);
    int cy = c.g.text_size(L"Ag", f).cy;
    int top = r.top + ((r.bottom - r.top) - cy * 2) / 2;
    if (top < r.top) top = r.top;
    c.g.text_clipped({ r.left, top, r.right, top + cy }, l1, c.g.theme.dim, f);
    c.g.text_clipped({ r.left, top + cy, r.right, top + cy * 2 }, l2, c.g.theme.dim, f);
}

// 三态勾选：左键开/关，右键「仅生效一次」（官方语义，运行后复位、不写配置）
inline void pc_check(PanelCtx& c, const std::string& key, const std::wstring& label,
                     const std::wstring& tip = L"") {
    CheckState st = c.get_once(key) ? CheckState::Once
                                    : (c.get_bool(key) ? CheckState::On : CheckState::Off);
    const int y0 = c.y;
    // 官方 CheckBox 规格：Height=30 Margin=6
    RECT r{ c.x, c.y + 3, c.right, c.y + 3 + 24 };
    int lines = 1;
    bool chg = c.g.checkbox3((c.exec_id + ":" + c.task + ":" + key).c_str(), r, label, st, &lines);
    // r24：勾选真正变化才写 params——每帧无条件写会把 backend 线程（配置导入）
    // 刚写入的值用帧初旧缓存覆盖回去
    c.set_bool(key, st == CheckState::On, chg);
    c.set_once(key, st == CheckState::Once, chg);
    // 官方 CheckBox Margin="0,10"：控件 20px 高 + 上下各 10px = 40px 节奏，
    // 但有 tip 时官方把 tip 压在控件下方同一节奏内，故整体按 26px 步进；
    // 窄列下长标签换行时再加一行高度，避免压住下一项
    // 官方 MAA 面板行距 42（控件 30 + Margin 12）；这里控件 24 高，
    // 取 36 步进让项与项之间留出同样的 12px 呼吸感
    c.y += 36 + (lines > 1 ? 16 : 0);
    c.note_bottom(y0 + 3 + 24 + (lines > 1 ? 16 : 0));
    if (!tip.empty()) {
        c.g.tip_line(c.x + 24, c.y, c.right, tip);
        c.y += 15;
        c.note_bottom(c.y + 1);
    }
}

inline void pc_number(PanelCtx& c, const std::string& key, const std::wstring& label,
                      int def = 0, int step = 1, int lo = 0, int hi = 9999) {
    int v = c.get_int(key, def);
    const int y0 = c.y;
    // 官方中列：标签在左、输入框在右，同一行（非竖排）
    const int LBL = 108;
    pc_label(c, { c.x, c.y, c.x + LBL - 8, c.y + 24 }, label);
    RECT r{ c.x + LBL, c.y, c.right, c.y + 24 };
    int before = v;
    c.g.number_input((c.exec_id + ":" + c.task + ":" + key).c_str(), r, L"", v, step, lo, hi);
    c.set_int(key, v, v != before);
    c.y += 36;
    c.note_bottom(y0 + 24);
}

inline void pc_text(PanelCtx& c, const std::string& key, const std::wstring& label,
                    const std::wstring& hint = L"") {
    std::string v = c.get_str(key);
    const int y0 = c.y;
    // 官方中列：标签在左、输入框在右，同一行
    const int LBL = 108;
    pc_label(c, { c.x, c.y, c.x + LBL - 8, c.y + 24 }, label);
    RECT r{ c.x + LBL, c.y, c.right, c.y + 24 };
    std::string before = v;
    c.g.text_input((c.exec_id + ":" + c.task + ":" + key).c_str(), r, v,
                   hint.empty() ? nullptr : hint.c_str());
    c.set_str(key, v, v != before);
    c.y += 36;
    c.note_bottom(y0 + 24);
}

inline void pc_file(PanelCtx& c, const std::string& key, const std::wstring& label,
                    const std::wstring& hint = L"",
                    const wchar_t* filter = L"JSON\0*.json\0All Files\0*.*\0") {
    std::string v = c.get_str(key);
    std::string before = v;
    const int y0 = c.y;
    const int LBL = 78;
    const int BTN = 46;
    pc_label(c, { c.x, c.y, c.x + LBL - 4, c.y + 24 }, label);
    RECT r{ c.x + LBL, c.y, c.right - BTN - 4, c.y + 24 };
    c.g.text_input((c.exec_id + ":" + c.task + ":" + key).c_str(), r, v,
                   hint.empty() ? nullptr : hint.c_str());
    RECT br{ c.right - BTN, c.y, c.right, c.y + 24 };
    if (c.g.button((c.exec_id + ":" + c.task + ":" + key + ":pick").c_str(),
                   br, L"\u6d4f\u89c8", 0, (bool)c.pick_file_async || (bool)c.pick_file)) {
        if (c.pick_file_async) {
            c.pick_file_async(key, label.c_str(), filter);
        } else {
            std::string picked = c.pick_file(label.c_str(), filter);
            if (!picked.empty()) v = picked;
        }
    }
    c.set_str(key, v, v != before);
    c.y += 36;
    c.note_bottom(y0 + 24);
}

inline void pc_radio(PanelCtx& c, const std::string& key,
                     const std::vector<std::wstring>& opts, int def = 0) {
    int cur = c.get_int(key, def);
    const int y0 = c.y;
    RECT r{ c.x, c.y, c.right, c.y + 30 };
    int hit = c.g.combo((c.exec_id + ":" + c.task + ":" + key).c_str(), r, opts, cur);
    if (hit >= 0) cur = hit;
    c.set_int(key, cur, cur != c.get_int(key, def));
    c.y += 36;
    c.note_bottom(y0 + 30);
}

// MaaEnd 单选条：选项标签为本地化文案，落盘值为官方 case 名（可被 apply_option 直接命中），
// 同时兼容 preset 规范化后的本地化标签、旧版数字索引与 catalog 默认标签。
inline std::string pc_choice_key(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        if (c == ' ' || c == '\t' || c == '_' || c == '-') continue;
        o += (char)toupper(c);
    }
    return o;
}

inline void pc_radio_choice(PanelCtx& c, const std::string& key,
                            const std::vector<std::wstring>& labels,
                            const std::vector<std::string>& case_names, int def = 0) {
    const int n = (int)labels.size();
    int cur = (def >= 0 && def < n) ? def : 0;
    bool migrate_num = false;
    auto it = c.params.find(key);
    if (it != c.params.end()) {
        if (it->second.is_string()) {
            const std::string v = it->second.as_string();
            const std::string nv = pc_choice_key(v);
            for (int i = 0; i < n; ++i) {
                std::string l = util::wide_to_utf8(labels[(size_t)i]);
                std::string cn = (size_t)i < case_names.size() ? case_names[(size_t)i] : "";
                if (v == l || pc_choice_key(l) == nv || (!cn.empty() && (v == cn || pc_choice_key(cn) == nv))) {
                    cur = i;
                    break;
                }
            }
        } else if (it->second.is_number()) {
            int k = (int)it->second.as_int((int64_t)def);
            if (k >= 0 && k < n) { cur = k; migrate_num = true; }
        }
    }
    const int y0 = c.y;
    RECT r{ c.x, c.y, c.right, c.y + 28 };
    int hit = c.g.combo((c.exec_id + ":" + c.task + ":" + key).c_str(), r, labels, cur);
    int chosen = (hit >= 0 && hit < n) ? hit : cur;
    if (chosen >= 0 && chosen < n && ((hit >= 0 && hit != cur) || migrate_num)) {
        if ((size_t)chosen < case_names.size()) c.set_str(key, case_names[(size_t)chosen]);
        else c.set_str(key, util::wide_to_utf8(labels[(size_t)chosen]));
    }
    c.y += 36;
    c.note_bottom(y0 + 28);
}

inline void pc_combo_idx(PanelCtx& c, const std::string& key, const std::wstring& label,
                         const std::vector<std::wstring>& opts, int cur, int& out_idx) {
    const int y0 = c.y;
    const int LBL = 82;
    if (!label.empty()) {
        pc_label(c, { c.x, c.y, c.x + LBL - 6, c.y + 28 }, label);
    }
    RECT r{ label.empty() ? c.x : (c.x + LBL), c.y, c.right, c.y + 28 };
    int hit = c.g.combo((c.exec_id + ":" + c.task + ":" + key).c_str(), r, opts, cur);
    out_idx = (hit >= 0) ? hit : cur;
    c.y += 36;
    c.note_bottom(y0 + 28);
}

inline void pc_combo(PanelCtx& c, const std::string& key, const std::wstring& label,
                     const std::vector<std::wstring>& opts, int def = 0) {
    int before = c.get_int(key, def);
    int cur = before;
    pc_combo_idx(c, key, label, opts, before, cur);
    c.set_int(key, cur, cur != before);
}

inline int lookup_client_idx(const PanelCtx& c) {
    static const char* kCl[] = { "Official", "Bilibili", "txwy", "YoStarEN", "YoStarJP", "YoStarKR" };
    auto it = c.params.find("client_type");
    if (it == c.params.end()) return 0;
    if (it->second.is_number()) {
        int idx = (int)it->second.as_int(0);
        return (idx >= 0 && idx < 6) ? idx : 0;
    }
    if (it->second.is_string()) {
        const std::string& s = it->second.as_string();
        for (int i = 0; i < 6; ++i) if (s == kCl[i]) return i;
    }
    return 0;
}

inline bool task_has_advanced(const std::string& task) {
    return task == "Fight" || task == "Depot" || task == "DepotMaintain";
}

inline int pc_select(PanelCtx& c, const std::string& key,
                     const std::vector<std::wstring>& opts, int def = 0) {
    int cur = c.get_int(key, def);
    const int y0 = c.y;
    RECT r{ c.x, c.y, c.right, c.y + 30 };
    std::string id = c.exec_id + ":" + c.task + ":" + key;
    int hit = c.g.combo(id.c_str(), r, opts, cur);
    if (hit >= 0) cur = hit;
    c.set_int(key, cur, cur != c.get_int(key, def));
    c.y += 36;
    c.note_bottom(y0 + 30);
    return cur;
}

inline bool panel_generic(PanelCtx& c, const std::vector<mj::Value>* specs);

// ---- SRC（StarRailCopilot）通用面板 ----
// 参数元数据由 src_adapter 从核心 module/config/argument/args.json 与
// module/config/i18n/zh-CN.json 加载：分组标题/说明、字段标签/帮助、枚举选项
// 均与官方一致；选项显示中文本地化标签，落盘仍写上游配置值。
inline std::string pc_src_scalar_key(const mj::Value& v) {
    if (v.is_bool()) return v.as_bool() ? "true" : "false";
    if (v.is_int()) return std::to_string(v.as_int());
    if (v.is_number()) {
        char buf[40];
        snprintf(buf, sizeof(buf), "%g", v.as_double());
        return buf;
    }
    if (v.is_string()) return v.as_string();
    return "";
}

inline std::vector<std::wstring> pc_wrap_lines(gui::Gui& g, const std::wstring& text,
                                               int avail, HFONT f, int max_lines) {
    std::vector<std::wstring> out;
    if (text.empty() || avail <= 0 || max_lines <= 0) return out;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find(L'\n', pos);
        std::wstring para = text.substr(pos, nl == std::wstring::npos ? std::wstring::npos : nl - pos);
        if (!para.empty()) {
            std::wstring line;
            int used = 0;
            for (wchar_t ch : para) {
                if (ch == L'\r') continue;
                int cw = g.text_size(std::wstring(1, ch), f).cx;
                if (used + cw > avail && !line.empty()) {
                    out.push_back(line);
                    line.clear();
                    used = 0;
                }
                line += ch;
                used += cw;
            }
            if (!line.empty()) out.push_back(line);
        }
        if (nl == std::wstring::npos) break;
        pos = nl + 1;
    }
    if ((int)out.size() > max_lines) {
        out.resize((size_t)max_lines);
        out.back() = g.ellipsize(out.back() + L"\u2026", avail, f);
    } else if (!out.empty() && g.text_size(out.back(), f).cx > avail) {
        out.back() = g.ellipsize(out.back(), avail, f);
    }
    return out;
}

inline bool panel_src(PanelCtx& c, const std::vector<mj::Value>* specs) {
    if (!specs || specs->empty()) {
        c.g.tip_line(c.x, c.y, c.right, L"\u8be5\u4efb\u52a1\u65e0\u53ef\u914d\u7f6e\u53c2\u6570");
        c.note_bottom(c.y + 16);
        c.y += 20;
        return true;
    }
    bool grouped = false;
    for (auto& p : *specs) {
        if (p.has("group")) { grouped = true; break; }
    }
    if (!grouped) return panel_generic(c, specs);

    const int total_w = c.right - c.x;
    const int ctrl_w = total_w >= 340 ? 200 : (total_w >= 270 ? 160 : (std::max)(100, total_w * 45 / 100));
    const int gap = 8;
    const int lbl_w = (std::max)(72, total_w - ctrl_w - gap);
    std::string cur_group;
    bool first_group = true;

    for (auto& p : *specs) {
        const std::string key = p.get_str("name", "");
        if (key.empty()) continue;
        const std::string group = p.get_str("group", "");
        if (group != cur_group) {
            cur_group = group;
            if (!first_group) c.y += 8;
            first_group = false;
            const std::wstring glabel = gui::widen(p.get_str("group_label", group));
            c.g.text(c.x, c.y + 1, glabel, c.g.theme.text, c.g.font_bold);
            c.y += 20;
            c.g.divider({ c.x, c.y, c.right, c.y + 1 });
            c.y += 6;
            const std::wstring ghelp = gui::widen(p.get_str("group_help", ""));
            if (!ghelp.empty()) {
                auto gl = pc_wrap_lines(c.g, ghelp, total_w, c.g.font_small, 4);
                for (auto& l : gl) {
                    c.g.text_clipped({ c.x, c.y, c.right, c.y + 16 }, l, c.g.theme.dim, c.g.font_small);
                    c.y += 15;
                }
                c.y += 2;
            }
            c.y += 2;
            c.note_bottom(c.y);
        }

        const std::string type = p.get_str("type", "string");
        const std::wstring label = gui::widen(p.get_str("description", key));
        const std::wstring help = gui::widen(p.get_str("help", ""));
        const std::string id = c.exec_id + ":" + c.task + ":" + key;

        if (type == "bool") {
            const int y0 = c.y;
            CheckState st = c.get_once(key) ? CheckState::Once
                          : (c.get_bool(key, p.get_bool("default", false))
                                 ? CheckState::On : CheckState::Off);
            RECT r{ c.x, c.y + 2, c.right, c.y + 26 };
            int lines = 1;
            bool chg = c.g.checkbox3(id.c_str(), r, label, st, &lines);
            c.set_bool(key, st == CheckState::On, chg);
            c.set_once(key, st == CheckState::Once, chg);
            c.y += 26 + (lines > 1 ? 16 : 0);
            if (!help.empty()) {
                auto hl = pc_wrap_lines(c.g, help, c.right - (c.x + 24), c.g.font_small, 3);
                for (auto& l : hl) {
                    c.g.text_clipped({ c.x + 24, c.y, c.right, c.y + 16 }, l, c.g.theme.dim, c.g.font_small);
                    c.y += 15;
                }
            }
            c.y += 8;
            c.note_bottom(y0 + 26);
            continue;
        }

        const int row_top = c.y;
        int ly = row_top;
        auto ll = pc_wrap_lines(c.g, label, lbl_w, c.g.font_small, 2);
        for (auto& l : ll) {
            c.g.text_clipped({ c.x, ly, c.x + lbl_w, ly + 16 }, l, c.g.theme.text, c.g.font_small);
            ly += 15;
        }
        if (!help.empty()) {
            auto hl = pc_wrap_lines(c.g, help, lbl_w, c.g.font_small, 3);
            for (auto& l : hl) {
                c.g.text_clipped({ c.x, ly, c.x + lbl_w, ly + 16 }, l, c.g.theme.dim, c.g.font_small);
                ly += 15;
            }
        }
        RECT cr{ c.x + lbl_w + gap, row_top, c.right, row_top + 28 };
        int row_bottom = cr.bottom + 2;

        if (type == "select") {
            std::vector<std::wstring> labels;
            std::vector<mj::Value> vals;
            if (const mj::Value* opts = p.find("options"); opts && opts->is_array()) {
                for (auto& o : opts->items()) {
                    std::string lab = o.get_str("label", "");
                    const mj::Value* ov = o.find("value");
                    mj::Value val = ov ? *ov : mj::Value(lab);
                    if (lab.empty()) lab = pc_src_scalar_key(val);
                    labels.push_back(gui::widen(lab));
                    vals.push_back(std::move(val));
                }
            }
            auto pit = c.params.find(key);
            std::string cur_key;
            if (pit != c.params.end()) cur_key = pc_src_scalar_key(pit->second);
            else if (p.has("default")) cur_key = pc_src_scalar_key(p["default"]);
            int cur_idx = -1;
            for (size_t i = 0; i < vals.size(); ++i) {
                if (pc_src_scalar_key(vals[i]) == cur_key ||
                    (i < labels.size() && util::wide_to_utf8(labels[i]) == cur_key)) {
                    cur_idx = (int)i;
                    break;
                }
            }
            if (cur_idx < 0) {
                if (!cur_key.empty()) {
                    labels.push_back(gui::widen(cur_key));
                    vals.push_back(pit != c.params.end() ? pit->second
                                                         : (p.has("default") ? p["default"] : mj::Value(cur_key)));
                    cur_idx = (int)labels.size() - 1;
                } else {
                    cur_idx = 0;
                }
            }
            int hit = labels.empty() ? -1
                    : c.g.combo(id.c_str(), cr, labels, cur_idx, L"", false, labels.size() > 12);
            int chosen = (hit >= 0 && hit < (int)vals.size()) ? hit : cur_idx;
            if (chosen >= 0 && chosen < (int)vals.size()) {
                auto it = c.params.find(key);
                if (it == c.params.end() ||
                    pc_src_scalar_key(it->second) != pc_src_scalar_key(vals[(size_t)chosen])) {
                    c.params[key] = vals[(size_t)chosen];
                }
            }
        } else if (type == "number") {
            int v = c.get_int(key, (int)p.get_int("default", 0));
            const int before = v;
            c.g.number_input(id.c_str(), cr, L"", v, 1, -999999, 999999);
            c.set_int(key, v, v != before);
        } else if (type == "text") {
            std::string v = c.get_str(key, p.get_str("default", ""));
            const std::string before = v;
            cr.bottom = cr.top + c.g.textarea_height(v, cr.right - cr.left);
            row_bottom = cr.bottom + 2;
            c.g.textarea(id.c_str(), cr, v, nullptr);
            c.set_str(key, v, v != before);
        } else {
            std::string v = c.get_str(key, p.get_str("default", ""));
            const std::string before = v;
            c.g.text_input(id.c_str(), cr, v, nullptr);
            c.set_str(key, v, v != before);
        }
        c.y = (std::max)(row_bottom, ly) + 8;
        c.note_bottom(row_bottom);
    }
    return true;
}

// ================================================================ 各任务面板
// 每个函数把官方面板的控件按顺序画出；返回 false 表示该任务无专属面板。

// ---- StartUp：开始唤醒 ----
inline bool panel_startup(PanelCtx& c) {
    // 官方 StartUpTaskUserControl：12 个控件
    pc_group_title(c, L"\u8d26\u53f7\u4e0e\u542f\u52a8");
    c.y += 16;
    pc_check(c, "account_name_set", L"\u8d26\u53f7\u5207\u6362",
             L"\u542f\u7528\u540e\u6309\u4e0b\u65b9\u586b\u5199\u7684\u8d26\u53f7\u540d\u5207\u6362");
    if (c.get_bool("account_name_set")) {
        pc_text(c, "account_name", L"\u8d26\u53f7\u540d", L"\u767b\u5f55\u540d\u7247\u6bb5\uff08\u7559\u7a7a\u4e0d\u5207\u6362\uff09");
    }
    pc_check(c, "start_game_enabled", L"\u662f\u5426\u542f\u52a8\u5ba2\u6237\u7aef");
    c.y += 4;

    pc_group_title(c, L"\u5ba2\u6237\u7aef\u7c7b\u578b");
    c.y += 16;
    {
        static const std::vector<std::wstring> clients = {
            L"\u5b98\u670d", L"Bilibili", L"txwy", L"YoStarEN", L"YoStarJP", L"YoStarKR"
        };
        int before = lookup_client_idx(c);
        int cur = before;
        pc_combo_idx(c, "client_type", L"", clients, before, cur);
        if (cur != before) c.set_int("client_type", cur);
    }
    c.y += 4;

    pc_group_title(c, L"\u8fde\u63a5");
    c.y += 16;
    pc_check(c, "auto_detect", L"\u81ea\u52a8\u68c0\u6d4b\u8fde\u63a5");
    pc_check(c, "always_auto_detect", L"\u6bcf\u6b21\u91cd\u65b0\u68c0\u6d4b");
    c.y += 4;
    pc_text(c, "adb_path", L"ADB \u8def\u5f84", L"\u7559\u7a7a\u4f7f\u7528\u9ed8\u8ba4");
    pc_text(c, "connect_address", L"\u8fde\u63a5\u5730\u5740",
            L"\u5982 127.0.0.1:16384\uff1b\u7559\u7a7a\u4e3a\u81ea\u52a8");
    pc_check(c, "auto_launch_emulator", L"\u81ea\u52a8\u62c9\u8d77\u6a21\u62df\u5668",
             L"\u8bbe\u5907\u672a\u5c31\u7eea\u65f6\u5148\u542f\u52a8\u6a21\u62df\u5668\u518d\u8fde"
             L"\uff08\u5bf9\u9f50 MAA\u300c\u542f\u52a8\u8bbe\u7f6e\u300d\uff09");
    if (c.get_bool("auto_launch_emulator")) {
        pc_text(c, "emulator_path", L"\u6a21\u62df\u5668\u8def\u5f84",
                L"MuMu Core 留空，其他模拟器填路径");
        pc_text(c, "emulator_args", L"\u542f\u52a8\u547d\u4ee4",
                L"其他模拟器的启动参数");
        pc_number(c, "emulator_wait_sec", L"\u542f\u52a8\u7b49\u5f85\u79d2", 90, 10, 10, 300);
    }
    c.y += 4;
    pc_group_title(c, L"\u6a21\u62df\u5668\u589e\u5f3a");
    c.y += 16;
    pc_check(c, "mumu_extras", L"\u542f\u7528 MuMu \u622a\u56fe\u589e\u5f3a");
    pc_check(c, "mumu_bridge", L"MuMu \u7f51\u7edc\u6865\u63a5\u6a21\u5f0f");
    pc_check(c, "ld_extras", L"\u542f\u7528 LD \u622a\u56fe\u589e\u5f3a");
    pc_check(c, "ld_manual_index", L"\u624b\u52a8\u586b\u5199 \u300c\u5b9e\u4f8b\u7f16\u53f7\u300d");
    c.y += 4;
    pc_group_title(c, L"\u622a\u56fe\u4e0e\u8f93\u5165");
    c.y += 16;
    pc_radio(c, "screencap_method", { L"\u9ed8\u8ba4", L"\u540e\u53f0", L"\u76f4\u8fde" }, 0);
    pc_radio(c, "touch_mode", { L"\u9ed8\u8ba4", L"MuMu", L"\u5176\u4ed6" }, 0);
    return true;
}


// ---- Fight：理智作战 ----
// 官方 FightTaskUserControl 是「常规 / 高级」两页互斥的 StackPanel：
//   常规 = 2 列 Grid（左列 MinWidth=100 放标签/复选框，右列 * 放输入控件，
//          控件 Height=30 + Margin=6 → 行距 42）
//   高级 = 单列复选框流（CheckBox Margin="0,10"）
inline bool panel_fight(PanelCtx& c) {
    const int RH = 42, M = 6;
    // 官方左列 Width="Auto" MinWidth="100"：最长的标签（候选关卡 / 使用源石*）也在 100
    // 之内，所以实测恒为 100 —— 右列所有控件因此对齐成同一条竖线。
    const int LC = 100;
    auto cell_l = [&]() { return RECT{ c.x + M, c.y + M, c.x + LC, c.y + RH - M }; };
    auto cell_r = [&]() { return RECT{ c.x + LC + M, c.y + M, c.right - M, c.y + RH - M }; };
    // 官方左列标签：controls:TextBlock 居中，格右端再压一个 TooltipBlock「?」
    auto label_cell = [&](const std::wstring& s) {
        int w = c.g.text_size(s, c.g.font).cx;
        c.g.text(c.x + (LC - w) / 2, c.y + (RH - c.g.text_size(L"Ag", c.g.font).cy) / 2, s,
                 c.g.theme.text, c.g.font);
        c.g.icon_tip({ c.x + LC - 18, c.y + 4, c.x + LC - 6, c.y + 16 }, c.g.theme.faint);
    };
    // 官方 hc:NumericUpDown：Width=70、Margin=6、HorizontalAlignment=Left —— 不撑满右列
    auto num_box = [&](const std::string& key, int& v, int lo, int hi, int top) {
        c.g.number_input((c.exec_id + ":" + c.task + ":" + key).c_str(),
                         { c.x + LC + M, top, c.x + LC + M + 70, top + 30 }, L"", v, 1, lo, hi);
        c.note_bottom(top + 30);
    };
    auto cb_num = [&](const std::string& key, const std::wstring& label,
                      const std::string& nkey, int def, int lo, int hi) {
        CheckState st = c.get_once(key) ? CheckState::Once
                        : (c.get_bool(key) ? CheckState::On : CheckState::Off);
        int lines = 1;
        bool chg = c.g.checkbox3((c.exec_id + ":" + c.task + ":" + key).c_str(), cell_l(), label, st, &lines);
        c.set_bool(key, st == CheckState::On, chg);
        c.set_once(key, st == CheckState::Once, chg);
        int before = c.get_int(nkey, def);
        int nv = before;
        if (nv < lo) nv = def;          // 历史脏值（旧的「-1=无限」）显示官方默认，仅改动时回写
        int disp_before = nv;
        num_box(nkey, nv, lo, hi, c.y + M);
        if (nv != disp_before) c.set_int(nkey, nv);
        c.note_bottom(c.y + RH - M + (lines > 1 ? 16 : 0));
        c.y += RH + (lines > 1 ? 16 : 0);
    };

    if (!c.advanced) {
        // Grid.Row=0：使用药剂 / 使用源石 / 指定次数
        cb_num("use_medicine", L"使用药剂", "medicine", 0, 0, 999);
        // 官方：未允许源石保存状态时，「使用源石」标签尾部带一个 *
        cb_num("use_stone",
               c.get_bool("allow_stone_save") ? L"使用源石" : L"使用源石*",
               "stone", 0, 0, 999);
        cb_num("perform_battles", L"指定次数", "times", 999, 1, 999);

        // Grid.Row=1 row0：指定材料复选框 + 右列可搜索的材料下拉框
        CheckState mat_st = c.get_once("assigned_material") ? CheckState::Once
                            : (c.get_bool("assigned_material") ? CheckState::On : CheckState::Off);
        {
            bool mat_chg = c.g.checkbox3((c.exec_id + ":" + c.task + ":assigned_material").c_str(), cell_l(),
                                         L"指定材料", mat_st);
            c.set_bool("assigned_material", mat_st == CheckState::On, mat_chg);
            c.set_once("assigned_material", mat_st == CheckState::Once, mat_chg);
            c.g.icon_tip({ c.x + LC - 18, c.y + 4, c.x + LC - 6, c.y + 16 }, c.g.theme.faint);
            static const char* kMats[] = {
                "固源岩", "固源岩组", "提纯源岩", "糖组", "聚酸酯组", "异铁组",
                "酮凝集组", "全新装置", "扭转醇", "轻锰矿", "研磨石", "RMA70-12",
                "凝胶", "炽合金", "晶体元件", "半自然溶剂", "化合切削液", "转质盐组",
                "数据增补条", "数据增补仪"
            };
            std::vector<std::wstring> mats;
            mats.push_back(L"不选择");                 // 官方第一项：空值项，显示「不选择」
            for (auto* m : kMats) mats.push_back(gui::widen(m));
            std::string mat = c.get_str("drop_item");
            int cur = mat.empty() ? 0 : -1;
            for (int i = 1; i < (int)mats.size(); ++i)
                if (mats[i] == gui::widen(mat)) { cur = i; break; }
            int pick = c.g.combo((c.exec_id + ":" + c.task + ":drop_item").c_str(), cell_r(), mats, cur,
                                 L"选择材料", true, true);
            if (pick >= 0) c.set_str("drop_item", pick == 0 ? std::string() : kMats[pick - 1]);
            c.note_bottom(c.y + RH - M);
            c.y += RH;
        }
        // Grid.Row=1 row1：官方绑 IsSpecifiedDrops —— 未勾选「指定材料」时整行不出现。
        // 左列是竖排 hc:ButtonGroup（MaxWidth=88），右列是垂直居中的数量 NumericUpDown。
        if (mat_st == CheckState::On || mat_st == CheckState::Once) {
            const int GH = 60, SUB = GH + 2 * M;
            int cur = c.get_int("drop_mode", 0);
            int hit = c.g.option_strip((c.exec_id + ":" + c.task + ":drop_mode").c_str(),
                                       { c.x + M, c.y + M, c.x + M + 88, c.y + M + GH },
                                       { L"刷取数量", L"目标库存" }, cur, true, true);
            if (hit >= 0 && hit != cur) c.set_int("drop_mode", hit);
            int q0 = c.get_int("drop_quantity", 1);
            int q = q0 < 1 ? 1 : q0;
            int q_disp = q;
            num_box("drop_quantity", q, 1, 999999, c.y + (SUB - 30) / 2);
            if (q != q_disp) c.set_int("drop_quantity", q);
            c.note_bottom(c.y + M + GH);
            c.y += SUB;
        }

        // Grid.Row=2：代理倍率（官方 Visibility = !HideSeries）
        if (!c.get_bool("hide_series")) {
            label_cell(L"代理倍率");
            std::vector<std::wstring> opts = { L"AUTO", L"×1", L"×2", L"×3",
                                               L"×4", L"×5", L"×6" };
            int sv = c.get_int("series", -1);
            int cur = (sv < 0 || sv > 6) ? 0 : sv;
            int got = c.g.combo((c.exec_id + ":" + c.task + ":series").c_str(), cell_r(), opts, cur);
            if (got >= 0) c.set_int("series", got == 0 ? -1 : got);
            c.note_bottom(c.y + RH - M);
            c.y += RH;
        }

        // Grid.Row=3：StagePlan。左列标签随备选模式在 关卡 / 候选关卡 之间切换，
        // 添加按钮始终可见：未启用时点击直接开启备选并加入当前关卡。
        bool alt = c.get_bool("use_alternate_stage");
        bool custom_stage = c.get_bool("use_custom_stage");
        bool hide_unavailable = c.get_bool("hide_unavailable_stage");
        const stage_catalog::StageCatalog fallback_catalog = [&] {
            stage_catalog::StageCatalog fallback;
            fallback.stages = stage_catalog::default_stages();
            return fallback;
        }();
        const stage_catalog::StageCatalog* catalog = c.stage_catalog ? c.stage_catalog() : nullptr;
        if (!catalog || catalog->stages.empty()) catalog = &fallback_catalog;
        std::vector<std::string> cands;
        {
            std::string csv = c.get_str("candidate_stages");
            size_t p = 0;
            while (p < csv.size()) {
                size_t q = csv.find(',', p);
                std::string tok = csv.substr(p, q == std::string::npos ? std::string::npos : q - p);
                if (!tok.empty()) cands.push_back(tok);
                if (q == std::string::npos) break;
                p = q + 1;
            }
        }
        const int ROWH = 32;
        int n = alt ? (int)cands.size() + 1 : 1;
        int list_h = alt ? (std::max)(75, n * ROWH + 4) : ROWH;
        int total = (std::max)(RH + 36, list_h + 2 * M);
        label_cell(alt ? L"候选关卡" : L"关卡");
        RECT lb{ c.x + LC + M, c.y + M, c.right - M, c.y + M + list_h };
        if (alt) c.g.round_rect(lb, c.g.theme.card_bg, c.g.theme.border, 4);
        std::vector<std::string> plan((size_t)n);
        plan[0] = c.get_str("stage");
        for (int i = 1; i < n; ++i) plan[i] = cands[(size_t)i - 1];
        struct CandidateDrag { bool active = false; int from = -1; int target = -1; };
        static std::map<std::string, CandidateDrag> candidate_drags;
        std::string drag_key = c.exec_id + ":" + c.task;
        CandidateDrag& drag = candidate_drags[drag_key];
        if (!alt) drag = CandidateDrag{};
        const gui::Input& in = c.g.input();
        int del = -1;
        for (int i = 0; i < n; ++i) {
            RECT row = alt ? RECT{ lb.left + 2, lb.top + 2 + i * ROWH, lb.right - 2,
                                   lb.top + 2 + i * ROWH + 30 }
                           : RECT{ lb.left, lb.top, lb.right, lb.top + 30 };
            RECT ir = row;
            RECT handle{};
            if (drag.active) {
                if (n > 1) {
                    drag.target = (in.mouse.y - (lb.top + 2)) / ROWH;
                    if (drag.target < 0) drag.target = 0;
                    if (drag.target >= n) drag.target = n - 1;
                }
                if (drag.from == i) c.g.fill(row, c.g.theme.primary_light);
            }
            if (alt) {
                handle = { ir.left, ir.top + 5, ir.left + 14, ir.bottom - 5 };
                ir.left += 16;
                ir.right -= 20;
                bool handle_hov = c.g.hovered(handle);
                if (handle_hov || (drag.active && drag.from == i))
                    c.g.round_rect(handle, c.g.theme.hover, c.g.theme.hover, 3);
                c.g.text(handle.left + 3, handle.top + 2, L"≡", c.g.theme.dim, c.g.font_small);
                if (handle_hov && in.pressed) {
                    drag.active = true;
                    drag.from = i;
                    drag.target = i;
                    c.g.cancel_active();
                    c.g.clear_focus();
                }
            }
            std::string widget_id = c.exec_id + ":" + c.task + ":stage" + std::to_string(i);
            if (custom_stage) {
                c.g.text_input(widget_id.c_str(), ir, plan[i],
                               i == 0 ? L"如 1-7" : nullptr);
            } else {
                auto choices = stage_catalog::choices_for(*catalog, plan[i], hide_unavailable);
                std::vector<std::wstring> labels;
                labels.reserve(choices.size());
                int selected = -1;
                for (size_t k = 0; k < choices.size(); ++k) {
                    labels.push_back(gui::widen(choices[k].display));
                    if (choices[k].value == plan[i]) selected = (int)k;
                }
                int picked = c.g.combo(widget_id.c_str(), ir, labels, selected,
                                      L"请选择关卡", false, true);
                if (picked >= 0 && picked < (int)choices.size()) plan[i] = choices[(size_t)picked].value;
            }
            if (alt && i > 0) {
                RECT xr{ ir.right + 4, ir.top + 8, ir.right + 18, ir.bottom - 8 };
                if (c.g.hovered(xr)) {
                    c.g.text(xr.left + 1, ir.top + 6, L"×", c.g.theme.dim, c.g.font);
                    if (c.g.click_in(xr)) del = i;
                }
            }
            c.note_bottom(row.bottom);
        }
        if (drag.active && drag.target >= 0 && drag.target < n) {
            int line_y = lb.top + 2 + drag.target * ROWH;
            c.g.fill({ lb.left + 16, line_y - 1, lb.right - 22, line_y + 1 }, c.g.theme.primary);
        }
        if (drag.active && !in.down) {
            if (drag.from >= 0 && drag.target >= 0
                && drag.from < n && drag.target < n && drag.from != drag.target) {
                std::string moved = plan[(size_t)drag.from];
                plan.erase(plan.begin() + drag.from);
                plan.insert(plan.begin() + drag.target, std::move(moved));
            }
            drag = CandidateDrag{};
        }
        cands.clear();
        for (int i = 1; i < n; ++i) cands.push_back(plan[(size_t)i]);
        if (del > 0 && del - 1 < (int)cands.size()) cands.erase(cands.begin() + (del - 1));
        RECT bb{ c.x + M, c.y + total - RH + M, c.x + LC - M, c.y + total - M };
        if (c.g.button((c.exec_id + ":" + c.task + ":add_candidate").c_str(), bb,
                       alt ? L"添加候选" : L"添加备选", 0, !plan[0].empty())) {
            c.set_bool("use_alternate_stage", true);
            cands.push_back(plan[0]);
        }
        c.note_bottom(bb.bottom);
        c.set_str("stage", plan[0]);
        {
            std::string csv;
            for (size_t i = 0; i < cands.size(); ++i) { if (i) csv += ","; csv += cands[i]; }
            c.set_str("candidate_stages", csv);
        }
        c.y += total + 8;
        return true;
    }

    // ---------------- 高级设置 ----------------
    pc_check(c, "use_custom_stage", L"\u624b\u52a8\u8f93\u5165\u5173\u5361\u540d");
    pc_check(c, "dr_grandet", L"\u535a\u6717\u53f0\u6a21\u5f0f",
             L"\u7406\u667a\u4e3a 0 \u65f6\u4ecd\u8bd5\u8fdb\u5165\u5173\u5361\uff0c\u5229\u7528\u5bbf\u820d\u6062\u590d");
    pc_check(c, "use_expire_medicine", L"\u65e0\u9650\u5403 N \u5929\u5185\u8fc7\u671f\u7684\u7406\u667a\u836f");
    if (c.get_bool("use_expire_medicine")) {
        // 官方：子项以 └ 缩进，后面跟一个 Width=60 的 NumericUpDown
        c.g.text(c.x + 24, c.y + 4, L"\u2514", c.g.theme.text, c.g.font);
        int d = c.get_int("medicine_expire_days", 7);
        c.g.number_input((c.exec_id + ":" + c.task + ":medicine_expire_days").c_str(),
                         { c.x + 40, c.y, c.x + 114, c.y + 24 }, L"", d, 1, 1, 30);
        c.set_int("medicine_expire_days", d);
        c.note_bottom(c.y + 24);
        c.y += 30;
    }
    pc_check(c, "use_weekly_expire_medicine",
             L"\u6d3b\u52a8\u7ed3\u675f\u524d 48H \u5403\u5f53\u5468\u8fc7\u671f\u7406\u667a\u836f");
    pc_check(c, "hide_series", L"\u9690\u85cf\u4ee3\u7406\u500d\u7387");
    pc_check(c, "allow_stone_save", L"\u5141\u8bb8\u4f7f\u7528\u6e90\u77f3\u4fdd\u5b58\u72b6\u6001");
    pc_check(c, "hide_unavailable_stage", L"\u4e0b\u62c9\u6846\u4e2d\u9690\u85cf\u5f53\u65e5\u4e0d\u5f00\u653e\u5173\u5361");
    c.y += 4;
    // 过期活动关卡重置为（官方带 Title 的 ComboBox）
    {
        c.g.text(c.x, c.y + 3, L"\u8fc7\u671f\u6d3b\u52a8\u5173\u5361\u91cd\u7f6e\u4e3a",
                 c.g.theme.dim, c.g.font_small);
        c.note_bottom(c.y + 16);
        c.y += 20;
        int pick = c.g.combo(
            (c.exec_id + ":" + c.task + ":stage_reset_mode").c_str(),
            { c.x, c.y, c.right, c.y + 30 },
            { L"\u4e0d\u91cd\u7f6e", L"\u5f53\u524d/\u4e0a\u6b21", L"\u6307\u5b9a\u5173\u5361" },
            c.get_int("stage_reset_mode", 0));
        if (pick >= 0) c.set_int("stage_reset_mode", pick);
        c.note_bottom(c.y + 30);
        c.y += 36;
        // 「指定关卡」此前没有目标输入，选项形同虚设——补上；hub 侧消费
        // stage_reset_target（exec_worker 关卡链的末位）
        if (c.get_int("stage_reset_mode", 0) == 2) {
            std::string tgt = c.get_str("stage_reset_target", "");
            const stage_catalog::StageCatalog fallback_catalog = [&] {
                stage_catalog::StageCatalog fallback;
                fallback.stages = stage_catalog::default_stages();
                return fallback;
            }();
            const stage_catalog::StageCatalog* catalog = c.stage_catalog ? c.stage_catalog() : nullptr;
            if (!catalog || catalog->stages.empty()) catalog = &fallback_catalog;
            auto choices = stage_catalog::choices_for(*catalog, tgt, false);
            std::vector<std::wstring> labels;
            int selected = -1;
            for (size_t i = 0; i < choices.size(); ++i) {
                labels.push_back(gui::widen(choices[i].display));
                if (choices[i].value == tgt) selected = (int)i;
            }
            int picked = c.g.combo((c.exec_id + ":" + c.task + ":stage_reset_target").c_str(),
                                   { c.x, c.y, c.right, c.y + 30 }, labels, selected,
                                   L"\u91cd\u7f6e\u540e\u7684\u5173\u5361", false, true);
            if (picked >= 0 && picked < (int)choices.size()) tgt = choices[(size_t)picked].value;
            c.set_str("stage_reset_target", tgt);
            c.note_bottom(c.y + 30);
            c.y += 36;
        }
    }
    pc_check(c, "use_alternate_stage", L"\u542f\u7528\u591a\u5173\u5361\u5907\u9009");
    pc_check(c, "report_to_penguin", L"\u4e0a\u62a5\u6389\u843d\u7edf\u8ba1\u5230\u4f01\u9e45\u7269\u6d41");
    pc_check(c, "use_weekly_plan", L"\u542f\u7528\u5468\u8ba1\u5212");
    return true;
}


// ---- Infrast：基建换班 ----
inline bool panel_infrast(PanelCtx& c) {
    // 官方 InfrastTaskUserControl
    pc_group_title(c, L"\u57fa\u5efa\u6a21\u5f0f");
    c.y += 16;
    pc_radio(c, "mode", { L"\u9ed8\u8ba4\u57fa\u5efa", L"\u81ea\u5b9a\u4e49\u57fa\u5efa",
                          L"\u8f6e\u6362\u57fa\u5efa" }, 0);
    if (c.get_int("mode", 0) == 1) {
        pc_combo(c, "builtin_plan", L"\u5185\u7f6e\u914d\u7f6e",
                 { L"\u4e0d\u4f7f\u7528",
                   L"153 \u4e00\u5929 3 \u6362",
                   L"153 \u4e00\u5929 4 \u6362",
                   L"243 \u4e00\u5929 3 \u6362",
                   L"243 \u4e00\u5929 4 \u6362",
                   L"252 \u4e00\u5929 3 \u6362",
                   L"333 \u6413\u7389 3 \u6362" }, 0);
        pc_file(c, "custom_infrast_file", L"\u6392\u73ed\u6587\u4ef6",
                L"\u7559\u7a7a\u4f7f\u7528\u5185\u7f6e\u914d\u7f6e");
        pc_number(c, "plan_index", L"\u6392\u73ed\u65b9\u6848\u7d22\u5f15", 0, 1, 0, 15);
    } else {
        pc_combo(c, "builtin_plan", L"\u5185\u7f6e\u914d\u7f6e",
                 { L"\u9ed8\u8ba4\u65b9\u6848",
                   L"153 \u4e00\u5929 3 \u6362",
                   L"243 \u4e00\u5929 3 \u6362",
                   L"333 \u4e00\u5929 3 \u6362" }, 0);
    }
    c.y += 4;

    pc_group_title(c, L"\u65e0\u4eba\u673a");
    c.y += 16;
    pc_combo(c, "drones_idx", L"\u65e0\u4eba\u673a\u7528\u9014",
             { L"\u4e0d\u4f7f\u7528", L"\u8d38\u6613\u7ad9",
               L"\u5236\u9020\u7ad9", L"\u53d1\u7535\u7ad9",
               L"\u529e\u516c\u5ba4", L"\u52a0\u5de5\u7ad9",
               L"\u4f1a\u5ba2\u5ba4" }, 0);
    pc_number(c, "dorm_threshold", L"\u5bbf\u820d\u5fc3\u60c5\u9608\u503c", 30, 5, 0, 100);
    c.y += 6;

    // 换班设施多选 + 上下排序（数组序即换班优先级）
    pc_group_title(c, L"\u6362\u73ed\u8bbe\u65bd");
    c.y += 20;
    c.g.tip_line(c.x, c.y, c.right, L"\u6392\u5e8f\u5373\u6362\u73ed\u4f18\u5148\u7ea7\uff08\u60ac\u505c\u53ef\u4e0a\u4e0b\u8c03\u6574\uff09");
    c.note_bottom(c.y + 16);
    c.y += 18;
    const wchar_t* facs[] = { L"\u63a7\u5236\u4e2d\u67a2", L"\u5236\u9020\u7ad9",
                              L"\u8d38\u6613\u7ad9", L"\u53d1\u7535\u7ad9",
                              L"\u4f1a\u5ba2\u5ba4", L"\u529e\u516c\u5ba4",
                              L"\u8bad\u7ec3\u5ba4", L"\u52a0\u5de5\u7ad9" };
    std::vector<int> order;
    {
        auto it = c.params.find("facility_order");
        bool seen[8] = {};
        if (it != c.params.end() && it->second.is_array()) {
            for (auto& el : it->second.items()) {
                int idx = (int)el.as_int(-1);
                if (idx >= 0 && idx < 8 && !seen[idx]) {
                    seen[idx] = true;
                    order.push_back(idx);
                }
            }
        }
        for (int k = 0; k < 8; ++k) if (!seen[k]) order.push_back(k);
    }
    int swap_pos = -1, swap_dir = 0;
    int full_w = (c.right - c.x) - 4;
    for (int row = 0; row < 8; ++row) {
        int k = order[row];
        int fx = c.x;
        int fy = c.y + row * 24;
        RECT row_r{ fx, fy, fx + full_w, fy + 22 };
        bool rhov = c.g.hovered(row_r);
        std::string key = std::string("facility_") + std::to_string(k);
        bool v = c.get_bool(key);
        CheckState st = v ? CheckState::On : CheckState::Off;
        int cbr_right = rhov ? (row_r.right - 46) : row_r.right;
        RECT fr{ fx, fy, cbr_right, fy + 22 };
        bool chg = c.g.checkbox3((c.exec_id + ":" + c.task + ":" + key).c_str(), fr, facs[k], st);
        c.set_bool(key, st == CheckState::On, chg);
        if (rhov) {
            RECT up_r{ row_r.right - 44, fy + 1, row_r.right - 24, fy + 21 };
            RECT dn_r{ row_r.right - 22, fy + 1, row_r.right - 2, fy + 21 };
            if (row > 0 && c.g.button((c.exec_id + ":fac-up-" + std::to_string(k)).c_str(), up_r, L"\u2191", 0)) {
                swap_pos = row; swap_dir = -1;
            }
            if (row < 7 && c.g.button((c.exec_id + ":fac-dn-" + std::to_string(k)).c_str(), dn_r, L"\u2193", 0)) {
                swap_pos = row; swap_dir = 1;
            }
        }
        c.note_bottom(fy + 22);
    }
    if (swap_pos >= 0 && swap_pos + swap_dir >= 0 && swap_pos + swap_dir < 8) {
        std::swap(order[swap_pos], order[swap_pos + swap_dir]);
        mj::Value arr = mj::Value::array();
        for (int idx : order) arr.push((int64_t)idx);
        c.touch("facility_order", arr, true);
    }
    c.y += 8 * 24 + 6;
    // 官方 全选 / 清空
    RECT all_b{ c.x, c.y, c.x + 100, c.y + 26 };
    RECT clr_b{ c.x + 108, c.y, c.x + 208, c.y + 26 };
    if (c.g.button((c.exec_id + ":infrast-all").c_str(), all_b, L"\u5168\u9009", 0)) {
        for (int k = 0; k < 8; ++k) c.set_bool(std::string("facility_") + std::to_string(k), true);
    }
    if (c.g.button((c.exec_id + ":infrast-clear").c_str(), clr_b, L"\u6e05\u7a7a", 0)) {
        for (int k = 0; k < 8; ++k) c.set_bool(std::string("facility_") + std::to_string(k), false);
    }
    c.note_bottom(c.y + 26);
    c.y += 34;

    pc_group_title(c, L"\u4f1a\u5ba2\u5ba4\u4e0e\u5bbf\u820d");
    c.y += 16;
    pc_check(c, "reception_message_board", L"\u4f1a\u5ba2\u5ba4\u4fe1\u606f\u677f\u6536\u53d6\u4fe1\u7528");
    pc_check(c, "reception_clue_exchange", L"\u8fdb\u884c\u7ebf\u7d22\u4ea4\u6d41");
    pc_check(c, "reception_send_clue", L"\u8d60\u9001\u7ebf\u7d22");
    pc_check(c, "dorm_trust", L"\u5bbf\u820d\u7a7a\u4f59\u4f4d\u7f6e\u8e6d\u4fe1\u8d56");
    pc_check(c, "dorm_filter_not_stationed", L"\u4e0d\u5c06\u5df2\u8fdb\u9a7b\u7684\u5e72\u5458\u653e\u5165\u5bbf\u820d");
    c.y += 4;

    pc_group_title(c, L"\u8de8\u8bbe\u65bd\u7ec4\u5408");
    c.y += 16;
    pc_check(c, "use_pinus_sylvestris", L"\u4f7f\u7528\u7ea2\u677e\u9a91\u58eb\u56e2\u8de8\u8bbe\u65bd\u7ec4\u5408");
    pc_check(c, "use_perception_information", L"\u4f7f\u7528\u611f\u77e5\u4fe1\u606f\u8de8\u8bbe\u65bd\u7ec4\u5408");
    pc_check(c, "use_worldly_plight", L"\u4f7f\u7528\u4eba\u95f4\u70df\u706b\u8de8\u8bbe\u65bd\u7ec4\u5408");
    pc_check(c, "use_abyssal_hunter", L"\u4f7f\u7528\u6df1\u6d77\u730e\u4eba\u8de8\u8bbe\u65bd\u7ec4\u5408");
    pc_check(c, "use_weekly_plan", L"\u542f\u7528\u5468\u8ba1\u5212");
    c.y += 4;
    pc_group_title(c, L"\u4e13\u7cbe\u4e0e\u8865\u8d27");
    c.y += 16;
    pc_check(c, "continue_training", L"\u7ee7\u7eed\u5f53\u524d\u4e13\u7cbe\u8bad\u7ec3");
    pc_check(c, "replenish", L"\u6e90\u77f3\u788e\u7247\u81ea\u52a8\u8865\u8d27");
    pc_check(c, "fiammetta_recovery_enabled", L"\u4f7f\u7528\u83f2\u4e9a\u6885\u5854\u6062\u590d\u5fc3\u60c5");
    if (c.get_bool("fiammetta_recovery_enabled")) {
        pc_text(c, "fiammetta_targets", L"\u83f2\u4e9a\u6885\u5854\u5e72\u5458",
                L"\u591a\u4e2a\u7528\u5206\u53f7\u5206\u9694");
    }
    return true;
}


// ---- Recruit：自动公招 ----
inline bool panel_recruit(PanelCtx& c) {
    pc_group_title(c, L"招募次数");
    c.y += 16;
    pc_number(c, "times", L"每次执行时最大招募次数", 4, 1, 1, 999);
    pc_check(c, "refresh", L"自动刷新 3 星 Tags");
    pc_check(c, "force_refresh", L"无招聘许可时继续尝试刷新 Tags");
    pc_number(c, "level3_permit_reserve", L"3 星保留招聘许可", 0, 1, 0, 999);
    c.y += 6;
    pc_group_title(c, L"自动确认星级");
    c.y += 16;
    // 官方：CheckBox + 两个 NumericUpDown(Width=55) 同行
    {
        // 两个数字框按官方收窄到 52px（仍容 3 位数+步进箭头），给「自动确认 N 星」留出整行文字，
        // 否则标签会被折成两行并压到下一行星级。
        const int NB = 52;
        const int GAP = 4;
        int split = c.right - (NB * 2 + GAP);
        auto row_star = [&](const std::string& key, const std::wstring& label,
                            const std::string& k1, const std::string& k2) {
            bool v = c.get_bool(key);
            CheckState st = c.get_once(key) ? CheckState::Once
                                            : (v ? CheckState::On : CheckState::Off);
            int lines = 1;
            c.g.checkbox3((c.exec_id + ":Recruit:" + key).c_str(),
                          { c.x, c.y, split - 2, c.y + 22 }, label, st, &lines);
            c.set_bool(key, st == CheckState::On);
            c.set_once(key, st == CheckState::Once);
            int a = c.get_int(k1, 0), b = c.get_int(k2, 0);
            c.g.number_input((c.exec_id + ":Recruit:" + k1).c_str(),
                             { split, c.y - 2, split + NB, c.y + 24 }, L"", a, 1, 0, 999);
            c.g.number_input((c.exec_id + ":Recruit:" + k2).c_str(),
                             { split + NB + GAP, c.y - 2, c.right, c.y + 24 }, L"", b, 1, 0, 999);
            c.set_int(k1, a);
            c.set_int(k2, b);
            c.note_bottom(c.y + 24 + (lines > 1 ? 16 : 0));
            c.y += 28 + (lines > 1 ? 16 : 0);
        };
        row_star("confirm_3", L"自动确认 3 星", "star3_a", "star3_b");
        row_star("confirm_4", L"自动确认 4 星", "star4_a", "star4_b");
        row_star("confirm_5", L"自动确认 5 星", "star5_a", "star5_b");
        row_star("confirm_6", L"自动确认 6 星", "star6_a", "star6_b");
    }
    pc_check(c, "auto_expedite", L"自动使用加急许可");
    c.y += 4;

    pc_group_title(c, L"Tag 策略");
    c.y += 20;
    // 官方 hc:ComboBox「公招多选 Tag 的策略」
    c.g.text(c.x, c.y + 4, L"公招多选 Tag 的策略", c.g.theme.dim, c.g.font_small);
    c.note_bottom(c.y + 16);
    c.y += 22;
    pc_radio(c, "select_strategy", { L"策略 1", L"策略 2", L"策略 3" }, 0);
    // 官方 CheckBox「3 星 Tag 时的 Tag 倾向」
    pc_check(c, "tag_preference_3star", L"3 星 Tag 时的 Tag 倾向");
    pc_text(c, "select_tags", L"点击的 Tag 等级", L"如 5;4;3");
    pc_radio(c, "high_priority", { L"稀有度优先", L"组合优先" }, 0);
    pc_text(c, "preserve_tags", L"保留指定词条", L"多个用分号分隔");
    return true;
}

// ---- Mall：信用收支 ----
inline bool panel_mall(PanelCtx& c) {
    pc_group_title(c, L"访问与战斗");
    c.y += 16;
    pc_check(c, "visit_friends", L"访问好友");
    pc_check(c, "only_once_a_day", L"一日只执行一次");
    pc_check(c, "credit_fight", L"借助战打 OF-1 赚信用");
    c.y += 6;
    pc_group_title(c, L"信用交易所");
    c.y += 16;
    pc_check(c, "shopping", L"信用交易所自动购物");
    pc_check(c, "only_buy_discount", L"只购买打折的信用商品");
    pc_check(c, "force_shopping_if_credit_full", L"信用溢出时无视黑名单");
    pc_number(c, "reserve_max_credit", L"信用点低于该值时停止购买", 300, 10, 0, 3000);
    c.y += 6;
    pc_group_title(c, L"过滤");
    c.y += 16;
    pc_text(c, "buy_first_str", L"优先购买", L"子串即可，分号分隔");
    pc_text(c, "blacklist_str", L"黑名单", L"子串即可，分号分隔");
    return true;
}

// ---- Award：领取奖励 ----
inline bool panel_award(PanelCtx& c) {
    pc_group_title(c, L"领取项");
    c.y += 16;
    pc_check(c, "award", L"领取每日/每周任务奖励");
    pc_check(c, "mail", L"领取所有邮件奖励");
    pc_check(c, "recruit", L"进行限定池赠送的每日免费单抽");
    pc_check(c, "orundum", L"领取幸运墙的每日合成玉奖励");
    pc_check(c, "mining", L"领取限时开采许可的每日合成玉奖励");
    pc_check(c, "special_access", L"领取周年赠送月卡奖励");
    pc_check(c, "sign_in_event", L"领取限时签到活动奖励",
             L"仅支持常见横向版型；其他版型不支持，可能无法正常运作");
    return true;
}

// ---- Roguelike：自动肉鸽 ----
inline bool panel_roguelike(PanelCtx& c) {
    pc_group_title(c, L"\u57fa\u7840");
    c.y += 16;
    {
        static const char* kTh[] = {
            "Phantom", "Mizuki", "Sami", "Sarkaz", "JieGarden", "BlackFlow"
        };
        int th_cur = 2; // Sami 默认
        auto it = c.params.find("theme");
        if (it != c.params.end()) {
            if (it->second.is_number()) th_cur = (int)it->second.as_int(2);
            else if (it->second.is_string()) {
                for (int i = 0; i < 6; ++i) if (it->second.as_string() == kTh[i]) { th_cur = i; break; }
            }
        }
        if (th_cur < 0 || th_cur >= 6) th_cur = 2;
        int th_hit = th_cur;
        pc_combo_idx(c, "theme", L"\u4e3b\u9898",
                     { L"\u5080\u5f71\u4e0e\u7329\u7ea2\u5b64\u94bb",
                       L"\u6c34\u6708\u4e0e\u6df1\u84dd\u4e4b\u6811",
                       L"\u63a2\u7d22\u8005\u7684\u94f6\u51c7\u6b62\u5883",
                       L"\u8428\u5361\u5179\u7684\u65e0\u7ec8\u5947\u8bed",
                       L"\u754c\u56ed",
                       L"\u9ed1\u6f6e (BlackFlow)" },
                     th_cur, th_hit);
        if (th_hit != th_cur) c.set_int("theme", th_hit);
    }
    pc_radio(c, "difficulty", { L"\u7b80\u5355", L"\u666e\u901a", L"\u56f0\u96be" }, 0);
    pc_radio(c, "mode", { L"\u7ecf\u5178", L"\u6295\u8d44", L"\u5237\u5f00\u5c40",
                          L"\u6708\u5ea6\u5c0f\u961f" }, 0);
    {
        static const char* kSq[] = {
            "\xe6\x8c\x87\xe6\x8c\xa5\xe5\x88\x86\xe9\x98\x9f", // 指挥分队
            "\xe9\x9b\x86\xe7\xbe\xa4\xe5\x88\x86\xe9\x98\x9f", // 集群分队
            "\xe5\x90\x8e\xe5\x8b\xa4\xe5\x88\x86\xe9\x98\x9f", // 后勤分队
            "\xe7\x9f\x9b\xe5\xa4\xb4\xe5\x88\x86\xe9\x98\x9f"  // 矛头分队
        };
        int sq_cur = 0;
        auto it = c.params.find("squad");
        if (it != c.params.end()) {
            if (it->second.is_number()) sq_cur = (int)it->second.as_int(0);
            else if (it->second.is_string()) {
                for (int i = 0; i < 4; ++i) if (it->second.as_string() == kSq[i]) { sq_cur = i; break; }
            }
        }
        int sq_hit = c.g.combo((c.exec_id + ":Roguelike:squad").c_str(),
                               { c.x, c.y, c.right, c.y + 30 },
                               { L"\u6307\u6325\u5206\u961f", L"\u96c6\u7fa4\u5206\u961f",
                                 L"\u540e\u52e4\u5206\u961f", L"\u77db\u5934\u5206\u961f" },
                               sq_cur);
        if (sq_hit >= 0 && sq_hit != sq_cur) c.set_int("squad", sq_hit);
        c.note_bottom(c.y + 30);
        c.y += 36;
    }
    c.y += 6;
    pc_group_title(c, L"\u5f00\u5c40");
    c.y += 16;
    pc_text(c, "core_char", L"\u5f00\u5c40\u5e72\u5458", L"\u5e72\u5458\u540d\u79f0");
    pc_check(c, "start_with_elite_two",
             L"\u51f9 \u300c\u5f00\u5c40\u5e72\u5458\u300d\u76f4\u5347\u7cbe\u4e8c");
    pc_check(c, "only_start_with_elite_two",
             L"\u53ea\u51f9 \u300c\u5f00\u5c40\u5e72\u5458\u300d\u76f4\u5347\u7cbe\u4e8c\uff0c\u4e0d\u8fdb\u884c\u4f5c\u6218");
    pc_text(c, "start_with_select_list", L"\u5237\u5f00\u5c40\u671f\u671b\u5956\u52b1",
            L"\u591a\u4e2a\u7528\u5206\u53f7\u5206\u9694");
    c.y += 6;
    pc_group_title(c, L"\u6295\u8d44\u4e0e\u7ed3\u675f");
    c.y += 16;
    pc_check(c, "investment_enabled", L"\u6295\u8d44\u6e90\u77f3\u952d");
    pc_check(c, "investment_with_more_score",
             L"\u6295\u8d44\u6a21\u5f0f\u542f\u7528\u8d2d\u7269\u3001\u62db\u52df\u3001\u8fdb 2 \u5c42");
    pc_number(c, "start_times_limit",
              L"\u5f00\u59cb\u63a2\u7d22 N \u6b21\u540e\u505c\u6b62\u4efb\u52a1", 0, 1, 0, 999);
    pc_number(c, "gold_times_limit",
              L"\u6295\u8d44 N \u4e2a\u6e90\u77f3\u952d\u540e\u505c\u6b62\u4efb\u52a1", 0, 1, 0, 9999);
    pc_number(c, "stop_on_gold_limit",
              L"\u5907\u7528\u6e90\u77f3\u952d\u4e0a\u9650\u65f6\u505c\u6b62", 0, 100, 0, 99999);
    c.y += 6;
    pc_group_title(c, L"\u884c\u4e3a");
    c.y += 16;
    pc_check(c, "refresh_trader_with_dice", L"\u5237\u65b0\u5546\u5e97\uff08\u6307\u8def\u9cde\uff09");
    pc_check(c, "use_non_friend_support", L"\u53ef\u4ee5\u4f7f\u7528\u975e\u597d\u53cb\u52a9\u6218");
    pc_check(c, "stop_at_final_boss", L"\u5728\u7b2c\u4e94\u5c42 BOSS \u524d\u6682\u505c");
    pc_check(c, "stop_at_max_level", L"\u6ee1\u7ea7\u540e\u81ea\u52a8\u505c\u6b62");
    pc_check(c, "monthly_squad_auto_iterate", L"\u6708\u5ea6\u5c0f\u961f\u81ea\u52a8\u5207\u6362");
    pc_check(c, "deep_exploration_auto_iterate", L"\u6df1\u5165\u8c03\u67e5\u81ea\u52a8\u5207\u6362");
    return true;
}

// ---- MaaEnd AccountSwitch ----
inline bool panel_account_switch(PanelCtx& c) {
    pc_group_title(c, L"账号切换");
    c.y += 16;
    pc_check(c, "enabled", L"启用账号切换", L"使用执行器绑定的账号");
    return true;
}

// 分派：返回 true 表示已用专属面板绘制
// ================================================================ MaaEnd 任务面板
// 选项名与标签取自本机 MaaEnd cores 的 tasks/*.json + locales/*/zh_cn.json

// ---- 日常奖励领取 ----
inline bool panel_end_daily(PanelCtx& c) {
    pc_group_title(c, L"\u9886\u53d6\u9879");
    c.y += 16;
    pc_check(c, "DailyTaskRewards", L"\u6bcf\u65e5\u4efb\u52a1\u5956\u52b1");
    pc_check(c, "DailyEmailRewards", L"\u90ae\u4ef6/\u6682\u5b58\u533a\u5956\u52b1");
    pc_check(c, "DailyClaimDeliveryJobsRewards", L"\u8f6c\u4ea4\u59d4\u6258\u5956\u52b1");
    pc_check(c, "DailyEventRewards", L"\u6d3b\u52a8\u5956\u52b1");
    pc_check(c, "DailyProtocolPassRewards", L"\u901a\u884c\u8bc1\u5956\u52b1");
    pc_check(c, "DailyActivityFullWarning", L"\u6d3b\u8dc3\u5ea6\u672a\u6ee1\u65f6\u544a\u8b66");
    c.y += 6;
    pc_group_title(c, L"\u6bcf\u65e5\u4efb\u52a1");
    c.y += 16;
    pc_check(c, "DailyTaskUpgradeWeapon", L"\u5347\u7ea7\u6b66\u5668");
    pc_check(c, "DailyTaskAssemble", L"\u5236\u9020\u88c5\u5907");
    pc_check(c, "DailyTaskLevelUpOperator", L"\u5e72\u5458\u5347\u7ea7");
    pc_number(c, "LevelUpOperatorMaxLevelThreshold", L"\u7b49\u7ea7\u8bbe\u7f6e", 0, 1, 0, 90);
    pc_check(c, "DailyTaskCreation", L"\u7b80\u6613\u5236\u4f5c");
    return true;
}

// ---- 自动采集 ----
inline bool panel_end_collect(PanelCtx& c) {
    pc_group_title(c, L"\u91c7\u96c6\u533a\u57df");
    c.y += 16;
    pc_check(c, "AutoCollectValleyIV", L"\u56db\u53f7\u8c37\u5730");
    pc_check(c, "AutoCollectValleyIVRareRoutes", L"\u7a00\u6709\u91c7\u96c6\u7269");
    pc_check(c, "AutoCollectValleyIVCommonRoutes", L"\u4e00\u822c\u91c7\u96c6\u7269");
    pc_check(c, "AutoCollectWuling", L"\u6b66\u9675");
    pc_check(c, "AutoCollectWulingRareRoutes", L"\u7a00\u6709\u91c7\u96c6\u7269");
    pc_check(c, "AutoCollectWulingCommonRoutes", L"\u4e00\u822c\u91c7\u96c6\u7269");
    c.y += 6;
    pc_group_title(c, L"\u6a21\u5f0f");
    c.y += 16;
    pc_radio_choice(c, "AutoCollectMode",
                    { L"\u6309\u52fe\u9009\u91c7\u96c6\u7269\u91c7\u96c6", L"\u6309\u76ee\u6807\u5e93\u5b58\u91c7\u96c6" },
                    { "Always", "TargetInventory" }, 0);
    pc_number(c, "AutoCollectTargetInventory", L"\u76ee\u6807\u5e93\u5b58", 0, 1, 0, 99999);
    pc_check(c, "AutoCollectStashBackpackSubTask", L"\u4efb\u52a1\u524d\u540e\u5b58\u653e\u80cc\u5305");
    return true;
}

// ---- 协议空间 ----
inline bool panel_end_protocol(PanelCtx& c) {
    pc_group_title(c, L"\u6218\u6597");
    c.y += 16;
    pc_check(c, "AutoFightSetting", L"\u81ea\u52a8\u6218\u6597\u8bbe\u7f6e");
    pc_radio_choice(c, "ProtocolSpaceTeamChoose",
                    { L"\u9ed8\u8ba4", L"01", L"02", L"03", L"04", L"05", L"06", L"07" },
                    { "ProtocolSpaceTeamChooseDefault", "ProtocolSpaceTeamChoose01",
                      "ProtocolSpaceTeamChoose02", "ProtocolSpaceTeamChoose03",
                      "ProtocolSpaceTeamChoose04", "ProtocolSpaceTeamChoose05",
                      "ProtocolSpaceTeamChoose06", "ProtocolSpaceTeamChoose07" }, 0);
    pc_radio_choice(c, "ProtocolSpaceMode",
                    { L"\u6309\u6b21\u6570\u5237\u53d6", L"\u76ee\u6807\u5e93\u5b58" },
                    { "ByCount", "TargetInventory" }, 0);
    pc_number(c, "ProtocolSpaceSuccessCount",
              L"\u884c\u52a8\u6210\u529f\u6b21\u6570\u4e0a\u9650", 0, 1, 0, 999);
    pc_number(c, "ProtocolSpaceFailedCount",
              L"\u884c\u52a8\u5931\u8d25\u6b21\u6570\u4e0a\u9650", 0, 1, 0, 999);
    c.y += 6;
    pc_group_title(c, L"\u5176\u4ed6");
    c.y += 16;
    pc_number(c, "SupplyPlanLimits", L"\u57f9\u517b\u9053\u5177\u76ee\u6807", 0, 1, 0, 99999);
    return true;
}

// ---- 赠送干员礼物 ----
inline bool panel_end_gift(PanelCtx& c) {
    pc_group_title(c, L"\u8d60\u9001");
    c.y += 16;
    pc_text(c, "SelectOperator", L"\u8d60\u9001\u5e72\u5458", L"\u5e72\u5458\u540d\u79f0");
    pc_number(c, "GiftCount", L"\u8d60\u9001\u6570\u91cf", 1, 1, 1, 999);
    pc_check(c, "OnlyReceiveGift", L"\u53ea\u6536\u793c\u7269");
    pc_check(c, "AcceptAllGifts", L"\u63a5\u53d7\u5168\u90e8\u793c\u7269");
    return true;
}

// ---- 拜访好友 ----
inline bool panel_end_friends(PanelCtx& c) {
    pc_group_title(c, L"\u62dc\u8bbf\u89c4\u5219");
    c.y += 16;
    pc_check(c, "VisitFriendsRemark", L"\u4f18\u5148\u62dc\u8bbf\u5e26\u5907\u6ce8\u7684\u597d\u53cb");
    pc_check(c, "VisitFriendsPriorityRemarkEnable",
             L"\u4f18\u5148\u62dc\u8bbf\u6307\u5b9a\u597d\u53cb\uff08\u4f18\u5148\u7ea7\u66f4\u9ad8\uff09");
    pc_text(c, "VisitFriendsPriorityRemark", L"\u4f18\u5148\u62dc\u8bbf\u7684\u597d\u53cb",
            L"\u591a\u4e2a\u7528\u5206\u53f7\u5206\u9694");
    pc_check(c, "VisitFriendsPrioritySearchEnable",
             L"\u901a\u8fc7\u641c\u7d22\u6846\u5b9a\u4f4d\u4f18\u5148\u597d\u53cb");
    return true;
}

// ---- Depot：仓库识别（库存保持）----
inline bool panel_oper_progress(PanelCtx& c) {
    pc_group_title(c, L"\u5e72\u5458\u517b\u6210\u8ba1\u5212");
    c.y += 16;
    c.g.tip_line(c.x, c.y, c.right,
                 L"\u53ef\u5728\u65b9\u6210\u5728\u7ebf\u7f16\u8f91\u5668\u4e2d\u7ef4\u62a4\u8ba1\u5212\uff0c\u518d\u5c06\u5176\u4e2d\u7684\u5e72\u5458\u9879\u76ee\u586b\u5165\u4e0b\u65b9\u3002");
    c.note_bottom(c.y + 16);
    c.y += 34;
    pc_text(c, "operators", L"\u5e72\u5458\u9879\u76ee",
            L"\u591a\u4e2a\u5e72\u5458\u7528\u5206\u53f7\u5206\u9694\uff1b\u7cbe\u786e\u76ee\u6807\u53ef\u5865 JSON");
    return true;
}

inline bool panel_user_data_update(PanelCtx& c) {
    pc_group_title(c, L"\u66f4\u65b0\u6570\u636e");
    c.y += 16;
    pc_check(c, "update_oper_box", L"\u66f4\u65b0\u5e72\u5458\u8bc6\u522b\u6570\u636e");
    pc_check(c, "update_depot", L"\u66f4\u65b0\u4ed3\u5e93\u6570\u636e");
    pc_number(c, "trigger_interval", L"\u89e6\u53d1\u95f4\u9694\uff08\u5206\u949f\uff09", 0, 1, 0, 1440);
    return true;
}

inline bool panel_switch_theme(PanelCtx& c) {
    pc_group_title(c, L"\u4e3b\u9898\u5217\u8868");
    c.y += 16;
    pc_text(c, "themes", L"\u4e3b\u9898\u540d\u79f0",
            L"\u591a\u4e2a\u4e3b\u9898\u7528\u5206\u53f7\u6216\u6362\u884c\u5206\u9694");
    return true;
}

inline bool panel_depot(PanelCtx& c) {
    if (c.advanced) {
        pc_group_title(c, L"\u4efb\u52a1\u884c\u4e3a");
        c.y += 16;
        pc_check(c, "update_before_start", L"\u4efb\u52a1\u5f00\u59cb\u524d\u66f4\u65b0\u5e93\u5b58\u6570\u636e");
        pc_check(c, "skip_during_activity", L"\u6d3b\u52a8\u6719\u95f4\u8df3\u8fc7");
        pc_check(c, "skip_during_resource_collection",
                 L"\u8d44\u6e90\u91c7\u96c6\u9650\u65f6\u5168\u5929\u5f00\u653e\u6719\u95f4\u8df3\u8fc7");
        pc_check(c, "only_first_insufficient_plan", L"\u4ec5\u6265\u884c\u7b2c\u4e00\u4e2a\u5e93\u5b58\u4e0d\u8db3\u7684\u8ba1\u5212");
        pc_check(c, "sort_by_progress", L"\u6309\u5e93\u5b58\u8fbe\u6210\u7387\u6392\u5e8f\u6265\u884c");
        pc_check(c, "count_dual_chip_as_chip_pack", L"\u82af\u7247\u7ec4\u8ba1\u5165\u53cc\u82af\u7247\u6298\u7b97");
        pc_check(c, "use_48h_expire_medicine", L"\u4f7f\u7528 48 \u5c0f\u65f6\u5185\u8fc7\u671f\u7684\u7406\u667a\u8362");
        return true;
    }
    // 官方 DepotMaintainTaskUserControl：14 个控件
    pc_group_title(c, L"\u4efb\u52a1\u884c\u4e3a");
    c.y += 16;
    pc_check(c, "update_before_start", L"\u4efb\u52a1\u5f00\u59cb\u524d\u66f4\u65b0\u5e93\u5b58\u6570\u636e");
    pc_check(c, "skip_during_activity", L"\u6d3b\u52a8\u671f\u95f4\u8df3\u8fc7");
    pc_check(c, "skip_during_resource_collection",
             L"\u8d44\u6e90\u6536\u96c6\u9650\u65f6\u5168\u5929\u5f00\u653e\u671f\u95f4\u8df3\u8fc7");
    pc_check(c, "only_first_insufficient_plan", L"\u4ec5\u6267\u884c\u7b2c\u4e00\u4e2a\u5e93\u5b58\u4e0d\u8db3\u7684\u8ba1\u5212");
    pc_check(c, "sort_by_progress", L"\u6309\u5e93\u5b58\u8fbe\u6210\u7387\u6392\u5e8f\u6267\u884c");
    pc_check(c, "count_dual_chip_as_chip_pack", L"\u82af\u7247\u7ec4\u8ba1\u5165\u53cc\u82af\u7247\u6298\u7b97");
    c.y += 4;

    pc_group_title(c, L"\u5173\u5361");
    c.y += 16;
    pc_text(c, "stage", L"\u5173\u5361", L"\u7559\u7a7a\u4e3a \u5f53\u524d/\u4e0a\u6b21");
    pc_check(c, "use_custom_stage", L"\u624b\u52a8\u8f93\u5165\u5173\u5361\u540d");
    pc_check(c, "auto_series", L"AUTO \u4ee3\u7406\u500d\u7387");
    c.y += 4;

    pc_group_title(c, L"\u5236\u5242\u4e0e\u7269\u6599");
    c.y += 16;
    pc_check(c, "use_medicine", L"\u542f\u7528 \u300c\u4f7f\u7528\u836f\u5242\u300d",
             L"\u8be5\u9009\u9879\u53f3\u952e\u9009\u4e2d\u65f6\u4ec5\u751f\u6548\u4e00\u6b21");
    pc_check(c, "use_stone", L"\u542f\u7528 \u300c\u4f7f\u7528\u6e90\u77f3\u300d",
             L"\u8be5\u9009\u9879\u4ec5\u751f\u6548\u4e00\u6b21");
    pc_check(c, "use_48h_expire_medicine", L"\u4f7f\u7528 48 \u5c0f\u65f6\u5185\u8fc7\u671f\u7684\u7406\u667a\u836f");
    return true;
}


// ---- OperBox：干员识别 ----
inline bool panel_operbox(PanelCtx& c) {
    pc_group_title(c, L"\u8bc6\u522b\u8303\u56f4");
    c.y += 16;
    pc_check(c, "update_all", L"\u5168\u91cf\u8bc6\u522b");
    pc_check(c, "update_elite", L"\u7cbe\u82f1\u5316");
    pc_check(c, "update_level", L"\u5e72\u5458\u7b49\u7ea7");
    pc_check(c, "update_skill", L"\u6280\u80fd\u7b49\u7ea7");
    pc_check(c, "update_module", L"\u6a21\u7ec4");
    pc_check(c, "update_potential", L"\u6f5c\u80fd");
    c.y += 4;
    pc_group_title(c, L"\u517b\u6210\u76ee\u6807\uff08\u5bfc\u51fa\u4e0e\u5206\u6790\uff09");
    c.y += 16;
    pc_text(c, "target_oper", L"\u76ee\u6807\u5e72\u5458", L"\u591a\u4e2a\u7528\u5206\u53f7\u5206\u9694");
    pc_number(c, "target_elite", L"\u76ee\u6807\u7cbe\u82f1\u5316", 2, 1, 0, 2);
    pc_number(c, "target_level", L"\u76ee\u6807\u7b49\u7ea7", 60, 5, 1, 90);
    pc_number(c, "target_skill", L"\u76ee\u6807\u6280\u80fd\u7b49\u7ea7", 7, 1, 1, 10);
    return true;
}

// ---- Reclamation：生息演算 ----
inline bool panel_reclamation(PanelCtx& c) {
    pc_group_title(c, L"\u751f\u606f\u6f14\u7b97");
    c.y += 16;
    {
        int cur = 0;
        auto it = c.params.find("theme");
        if (it != c.params.end()) {
            if (it->second.is_number()) cur = (int)it->second.as_int(0);
            else if (it->second.is_string() && it->second.as_string() == "Fire") cur = 1;
        }
        int hit = c.g.combo((c.exec_id + ":Reclamation:theme").c_str(),
                            { c.x, c.y, c.right, c.y + 30 },
                            { L"\u6c99\u6d32\u9057\u95fb (Tales)", L"\u6c99\u4e2d\u4e4b\u706b (Fire)" },
                            cur);
        if (hit >= 0 && hit != cur) c.set_int("theme", hit);
        c.note_bottom(c.y + 30);
        c.y += 36;
    }
    pc_radio(c, "mode", { L"\u5237\u7e41\u8363(\u65e0\u5b58\u6863)", L"\u5237\u7e41\u8363(\u8bfb\u6863)" }, 0);
    c.y += 4;
    pc_group_title(c, L"\u5236\u4f5c\u4e0e\u5546\u5e97");
    c.y += 16;
    pc_text(c, "tools_to_craft", L"\u5236\u4f5c\u5de5\u5177", L"\u5206\u53f7\u5206\u9694\uff0c\u7559\u7a7a\u4e0d\u5236\u4f5c");
    pc_number(c, "num_craft_batches", L"\u5236\u4f5c\u8f6e\u6570", 16, 1, 1, 999);
    pc_radio(c, "increment_mode", { L"\u6309\u70b9\u51fb\u6b21\u6570", L"\u6309\u5929\u6570\u589e\u91cf" }, 0);
    pc_check(c, "clear_store", L"\u81ea\u52a8\u6e05\u7406\u5546\u5e97");
    return true;
}

// ---- Copilot：自动抄作业 ----
inline bool panel_copilot(PanelCtx& c) {
    pc_group_title(c, L"\u4f5c\u4e1a\u7c7b\u578b\u4e0e\u6587\u4ef6");
    c.y += 16;
    pc_combo(c, "copilot_type", L"\u4f5c\u4e1a\u7c7b\u578b",
             { L"\u666e\u901a\u5173\u5361", L"\u4fdd\u5168\u6d3e\u9a7b", L"\u6096\u8bba\u6a21\u62df" }, 0);
    pc_file(c, "copilot_file", L"\u4f5c\u4e1a\u6587\u4ef6", L"JSON \u6587\u4ef6\u8def\u5f84");
    pc_text(c, "stage_name", L"\u5173\u5361\u540d", L"\u7559\u7a7a\u6309\u4f5c\u4e1a\u5185\u5b9a\u4e49");
    pc_number(c, "loop_times", L"\u5faa\u73af\u6b21\u6570", 1, 1, 1, 999);
    c.y += 4;
    pc_group_title(c, L"\u4f5c\u4e1a\u9009\u9879");
    c.y += 16;
    pc_check(c, "formation", L"\u81ea\u52a8\u7f16\u961f");
    pc_check(c, "add_trust", L"\u8865\u5145\u4f4e\u4fe1\u8d56\u5e72\u5458");
    pc_check(c, "ignore_requirements", L"\u5ffd\u7565\u5e72\u5458\u7ec3\u5ea6\u8981\u6c42");
    pc_check(c, "use_sanity_potion", L"\u81ea\u52a8\u4f7f\u7528\u7406\u667a\u836f");
    pc_combo(c, "support_unit_usage", L"\u52a9\u6218\u7b56\u7565",
             { L"\u4e0d\u4f7f\u7528\u52a9\u6218", L"\u6309\u9700\u4f7f\u7528\u52a9\u6218", L"\u968f\u673a\u9009\u62e9\u52a9\u6218" }, 0);
    if (c.get_int("support_unit_usage", 0) > 0) {
        pc_text(c, "support_unit_name", L"\u6307\u5b9a\u52a9\u6218", L"\u5e72\u5458\u540d\uff08\u53ef\u9009\uff09");
    }
    return true;
}

// ---- Custom：自定任务 ----
inline bool panel_custom(PanelCtx& c) {
    pc_group_title(c, L"\u5feb\u901f\u9884\u8bbe");
    c.y += 16;
    {
        struct Preset { const char* id; const wchar_t* lbl; const char* val; };
        const Preset ps[] = {
            { "p1", L"\u6d3b\u52a8\u5546\u5e97", "SS@Store@Begin" },
            { "p2", L"\u6750\u6599\u5408\u6210", "MiniGame@MaterialSynthesis@Begin" },
            { "p3", L"\u81ea\u52a8\u5347\u6f5c", "MiniGame@AutoRaisePotential@Begin" },
            { "p4", L"\u5207\u6362\u4e3b\u9898", "SwitchTheme" },
        };
        int hw = (c.right - c.x - 6) / 2;
        for (int i = 0; i < 4; ++i) {
            int col = i % 2, row = i / 2;
            RECT br{ c.x + col * (hw + 6), c.y + row * 28,
                     c.x + col * (hw + 6) + hw, c.y + row * 28 + 24 };
            if (c.g.button((c.exec_id + ":Custom:" + ps[i].id).c_str(), br, ps[i].lbl, 0)) {
                c.set_str("task_names", ps[i].val);
            }
            c.note_bottom(br.bottom);
        }
        c.y += 60;
    }
    pc_group_title(c, L"\u4efb\u52a1\u540d\u5217\u8868\u4e0e\u53c2\u6570");
    c.y += 16;
    pc_text(c, "task_names", L"\u4efb\u52a1\u540d", L"\u591a\u4e2a\u7528\u9017\u53f7\u6216\u5206\u53f7\u5206\u9694");
    pc_text(c, "event_shop_blacklist", L"\u5546\u5e97\u9ed1\u540d\u5355",
            L"SS@Store \u8df3\u8fc7\u7269\u54c1\uff0c\u5206\u53f7\u5206\u9694");
    pc_check(c, "use_normal_token", L"\u81ea\u52a8\u5347\u6f5c\u5141\u8bb8\u4f7f\u7528\u901a\u7528\u4fe1\u7269");
    return true;
}

// ---- CloseDown：关闭游戏 ----
inline bool panel_closedown(PanelCtx& c) {
    pc_group_title(c, L"\u5ba2\u6237\u7aef\u7c7b\u578b");
    c.y += 16;
    static const std::vector<std::wstring> clients = {
        L"\u5b98\u670d", L"Bilibili", L"txwy", L"YoStarEN", L"YoStarJP", L"YoStarKR"
    };
    int before = lookup_client_idx(c);
    int cur = before;
    pc_combo_idx(c, "client_type", L"", clients, before, cur);
    if (cur != before) c.set_int("client_type", cur);
    return true;
}

// ---- 通用参数编辑器（未定制任务的回退）----
// 按 catalog 声明的类型渲染对应控件，与官方面板视觉一致：
//   bool -> 三态勾选（支持右键仅一次）；number -> 数字步进；
//   array -> 分号分隔文本框；其他 -> 文本框
// 标签用官方 description（MAA catalog / MaaEnd locale 均已中文化）
inline bool panel_generic(PanelCtx& c, const std::vector<mj::Value>* specs) {
    if (!specs || specs->empty()) {
        c.g.tip_line(c.x, c.y, c.right, L"\u8be5\u4efb\u52a1\u65e0\u53ef\u914d\u7f6e\u53c2\u6570");
        c.note_bottom(c.y + 16);
        c.y += 20;
        return true;
    }
    for (auto& p : *specs) {
        std::string key = p.get_str("name", "");
        if (key.empty()) continue;
        std::string type = p.get_str("type", "string");
        std::string desc = p.get_str("description", "");
        std::wstring label = desc.empty() ? gui::widen(key) : gui::widen(desc);
        bool required = p.get_bool("required", false);
        std::wstring tip;
        if (required) tip = L"\u5fc5\u586b\u9879";
        // 勾选框本身就是默认态，再打一行「默认 "Yes"」只是噪音
        // bool 与单选条会把默认态画在控件上，只有文本/数字类才需要额外提示
        bool shown_on_widget = type == "bool"
            || (type == "select" && p.has("cases"));
        if (p.has("default") && !shown_on_widget) {
            std::wstring d = L"\u9ed8\u8ba4 " + gui::widen(mj::Value::dump(p["default"]));
            tip = tip.empty() ? d : (tip + L" \u00b7 " + d);
        }
        if (type == "bool") {
            pc_check(c, key, label, tip);
        } else if (type == "select" && p.has("cases")) {
            // 官方枚举：用单选条呈现（cases 已本地化）
            std::vector<std::wstring> opts;
            for (auto& cs : p["cases"].items()) {
                if (cs.is_string()) opts.push_back(gui::widen(cs.as_string()));
            }
            if (!opts.empty()) {
                // 当前值按 cases 索引匹配（兼容存枚举名或中文名）
                std::string cur = c.get_str(key);
                int sel = 0;
                for (size_t i = 0; i < opts.size(); ++i) {
                    std::string w = util::wide_to_utf8(opts[i]);
                    if (w == cur) { sel = (int)i; break; }
                }
                // 控件本身不带标题，先把参数名画在上方
                c.g.text_clipped({ c.x, c.y, c.right, c.y + 16 }, label,
                                 c.g.theme.dim, c.g.font_small);
                c.note_bottom(c.y + 16);
                c.y += 18;
                sel = pc_select(c, key, opts, sel);
                // 回写为选中项的中文名（与 cases 展示一致）
                c.set_str(key, util::wide_to_utf8(opts[sel]));
                if (!tip.empty()) { c.g.tip_line(c.x + 24, c.y, c.right, tip); c.y += 16; c.note_bottom(c.y); }
            }
        } else if (type == "number") {
            pc_number(c, key, label, (int)p.get_int("default", 0), 1, 0, 999999);
            if (!tip.empty()) { c.g.tip_line(c.x + 24, c.y, c.right, tip); c.y += 16; c.note_bottom(c.y); }
        } else if (type == "array") {
            std::string cur;
            auto it = c.params.find(key);
            if (it != c.params.end() && it->second.is_array()) {
                for (auto& e : it->second.items()) {
                    if (!cur.empty()) cur += ";";
                    cur += e.as_string();
                }
            }
            RECT r{ c.x, c.y, c.x + 460, c.y + 26 };
            c.g.text_input((c.exec_id + ":" + c.task + ":" + key).c_str(), r, cur,
                           L"\u591a\u4e2a\u7528\u5206\u53f7\u5206\u9694");
            mj::Value arr = mj::Value::array();
            std::string part;
            for (char ch : cur + ";") {
                if (ch == ';') {
                    if (!part.empty()) { arr.push(part); part.clear(); }
                } else if (ch != ' ') {
                    part += ch;
                }
            }
            c.params[key] = arr;
            c.note_bottom(c.y + 26);
            c.y += 32;
            if (!tip.empty()) { c.g.tip_line(c.x + 24, c.y, c.right, tip); c.y += 16; c.note_bottom(c.y); }
        } else {
            pc_text(c, key, label, tip);
            if (!tip.empty()) { c.g.tip_line(c.x + 24, c.y, c.right, tip); c.y += 16; c.note_bottom(c.y); }
        }
    }
    return true;
}

// ---- MaaEnd 嵌套 option 树面板（基质刷取 AutoEssence 等，MAA-REQ-009）----
// catalog 的 params 每项带 option_type / root / help / case_meta / default_cases 时启用：
//   switch   → 三态勾选；仅当选中 Yes 时展开该 case 的子项
//   checkbox → 多选勾选组（按可用宽度自动 1/2/3/4 列）；选中项决定展开哪些子项
//   select   → 单选条；只展开当前选中 case 的子项
//   input    → 文本输入
// 写回的仍是扁平参数值（select 写中文 label，checkbox 写官方 case name），
// 与 MaaEndAdapter::apply_option 的读取语义一致；隐藏分支的旧值原样保留。

inline bool pc_opt_match(const std::string& name, const std::string& label, const std::string& want) {
    if (want.empty()) return false;
    const std::string nw = pc_choice_key(name);
    const std::string ww = pc_choice_key(want);
    if (!nw.empty() && nw == ww) return true;
    if (!label.empty() && (label == want || pc_choice_key(label) == ww)) return true;
    static const char* ON[] = { "YES", "TRUE", "ON", "1", "ENABLE", "ENABLED" };
    static const char* OFF[] = { "NO", "FALSE", "OFF", "0", "DISABLE", "DISABLED" };
    auto in = [](const char* const* lst, size_t cnt, const std::string& v) {
        for (size_t i = 0; i < cnt; ++i) if (v == lst[i]) return true;
        return false;
    };
    if (in(ON, 6, ww)) return in(ON, 6, nw);
    if (in(OFF, 6, ww)) return in(OFF, 6, nw);
    return false;
}

struct PcOptCase {
    std::string name;
    std::string label;
    std::string help;
    std::vector<std::string> options;
};

inline std::vector<PcOptCase> pc_opt_cases(const mj::Value& p) {
    std::vector<PcOptCase> out;
    const mj::Value* cm = p.find("case_meta");
    if (!cm || !cm->is_array()) return out;
    for (auto& c : cm->items()) {
        if (!c.is_object()) continue;
        PcOptCase ci;
        ci.name = c.get_str("name", "");
        ci.label = c.get_str("label", ci.name);
        if (ci.label.empty()) ci.label = ci.name;
        ci.help = c.get_str("help", "");
        if (auto* o = c.find("options"); o && o->is_array())
            for (auto& x : o->items()) if (x.is_string()) ci.options.push_back(x.as_string());
        out.push_back(std::move(ci));
    }
    return out;
}

inline std::vector<std::wstring> pc_opt_wrap(gui::Gui& g, const std::wstring& text, int width) {
    std::vector<std::wstring> lines;
    if (width < 12) width = 12;
    HFONT f = g.font_small;
    std::wstring cur;
    int used = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        wchar_t ch = text[i];
        if (ch == L'\r') continue;
        if (ch == L'\n') { lines.push_back(cur); cur.clear(); used = 0; continue; }
        int cw = g.text_size(std::wstring(1, ch), f).cx;
        if (used + cw > width && !cur.empty()) {
            lines.push_back(cur);
            cur.clear();
            used = 0;
        }
        cur += ch;
        used += cw;
    }
    if (!cur.empty() || lines.empty()) lines.push_back(cur);
    return lines;
}

inline void pc_opt_help(PanelCtx& c, const std::wstring& text, int indent = 0, int max_lines = 6) {
    if (text.empty()) return;
    int left = c.x + indent;
    int width = c.right - left;
    if (width < 24) return;
    std::vector<std::wstring> lines = pc_opt_wrap(c.g, text, width);
    int n = (int)lines.size();
    bool cut = n > max_lines;
    if (cut) n = max_lines;
    for (int i = 0; i < n; ++i) {
        std::wstring ln = lines[(size_t)i];
        if (cut && i == n - 1) ln = c.g.ellipsize(ln + L"\u2026", width, c.g.font_small);
        c.g.text_clipped({ left, c.y, c.right, c.y + 16 }, ln, c.g.theme.faint, c.g.font_small);
        c.note_bottom(c.y + 16);
        c.y += 16;
    }
}

inline void pc_opt_checkbox_read(PanelCtx& c, const mj::Value& p, const std::string& key,
                                 const std::vector<PcOptCase>& cases, std::vector<bool>& on) {
    const size_t n = cases.size();
    on.assign(n, false);
    const mj::Value* v = nullptr;
    auto it = c.params.find(key);
    if (it != c.params.end()) v = &it->second;
    if (!v && p.has("default")) v = p.find("default");
    if (!v) return;
    if (v->is_array()) {
        for (auto& e : v->items())
            if (e.is_string())
                for (size_t i = 0; i < n; ++i)
                    if (pc_opt_match(cases[i].name, cases[i].label, e.as_string())) on[i] = true;
    } else if (v->is_string()) {
        for (size_t i = 0; i < n; ++i)
            if (pc_opt_match(cases[i].name, cases[i].label, v->as_string())) on[i] = true;
    } else if (v->is_bool() && v->as_bool()) {
        const mj::Value* defs = p.find("default_cases");
        if (defs && defs->is_array())
            for (auto& d : defs->items())
                if (d.is_string())
                    for (size_t i = 0; i < n; ++i)
                        if (pc_opt_match(cases[i].name, cases[i].label, d.as_string())) on[i] = true;
    }
}

inline void pc_opt_draw_checkbox(PanelCtx& c, const std::string& key, const mj::Value& p,
                                 const std::vector<PcOptCase>& cases, std::vector<int>& active) {
    std::wstring label = gui::widen(p.get_str("description", key));
    c.g.text_clipped({ c.x, c.y, c.right, c.y + 16 }, label, c.g.theme.dim, c.g.font_small);
    c.note_bottom(c.y + 16);
    c.y += 18;
    std::wstring help = gui::widen(p.get_str("help", ""));
    if (!help.empty()) { pc_opt_help(c, help, 0, 12); c.y += 6; }
    const int n = (int)cases.size();
    if (n <= 0) return;
    std::vector<bool> on;
    pc_opt_checkbox_read(c, p, key, cases, on);
    int W = c.right - c.x;
    if (W < 40) W = 40;
    int maxw = 0;
    std::vector<std::wstring> labels;
    labels.reserve((size_t)n);
    for (auto& ci : cases) {
        std::wstring lab = gui::widen(ci.label);
        labels.push_back(lab);
        int w = c.g.text_size(lab, c.g.font).cx + 16 + 8 + 2;
        if (w > maxw) maxw = w;
    }
    auto choose_cols = [&](int mw) {
        int k = 1;
        for (int cand : { 4, 3, 2 }) {
            if (mw <= W / cand) { k = cand; break; }
        }
        return k;
    };
    HFONT grid_font = c.g.font;
    int cols = choose_cols(maxw);
    if (cols < 2 && n >= 4) {
        int maxw_small = 0;
        for (auto& lab : labels) {
            int w = c.g.text_size(lab, c.g.font_small).cx + 16 + 4;
            if (w > maxw_small) maxw_small = w;
        }
        int cols_small = choose_cols(maxw_small);
        if (cols_small >= 2) {
            grid_font = c.g.font_small;
            cols = cols_small;
        } else if (n >= 8 && W >= 180) {
            // 密列表（武器清单等）在窄列里强制双列，个别超长项允许折成两行
            grid_font = c.g.font_small;
            cols = 2;
        }
    }
    if (cols > n) cols = n;
    const int gap = (grid_font == c.g.font_small) ? 20 : 24;   // 16px 方框 + 标签间距
    std::vector<int> col_x((size_t)cols + 1, c.x);
    if (cols == 2) {
        // 双列按奇偶列内容分配列宽，避免某个长武器名只差几像素就折行
        int need[2] = { 0, 0 };
        for (int i = 0; i < n; ++i) {
            int w = c.g.text_size(labels[(size_t)i], grid_font).cx + gap + 1;
            if (w > need[i % 2]) need[i % 2] = w;
        }
        if (need[0] + need[1] <= W) {
            int extra = W - need[0] - need[1];
            col_x[1] = c.x + need[0] + extra / 2;
        } else {
            col_x[1] = c.x + W / 2;
        }
        col_x[2] = c.x + W;
    } else {
        int colw = W / cols;
        for (int k = 1; k < cols; ++k) col_x[(size_t)k] = c.x + k * colw;
        col_x[(size_t)cols] = c.x + W;
    }
    bool changed = false;
    int rows = (n + cols - 1) / cols;
    for (int r = 0; r < rows; ++r) {
        int row_lines = 1;
        for (int col = 0; col < cols; ++col) {
            int idx = r * cols + col;
            if (idx >= n) continue;
            int left = col_x[(size_t)col], right = col_x[(size_t)col + 1];
            int avail = right - (left + gap);
            if (c.g.text_size(labels[(size_t)idx], grid_font).cx > avail) row_lines = 2;
        }
        for (int col = 0; col < cols; ++col) {
            int idx = r * cols + col;
            if (idx >= n) continue;
            RECT rr{ col_x[(size_t)col], c.y, col_x[(size_t)col + 1], c.y + 24 };
            CheckState st = on[(size_t)idx] ? CheckState::On : CheckState::Off;
            int lines = 1;
            std::string id = c.exec_id + ":" + c.task + ":" + key + ":" + cases[(size_t)idx].name;
            bool chg = c.g.checkbox3(id.c_str(), rr, labels[(size_t)idx], st, &lines, true, true, grid_font);
            if (chg) {
                changed = true;
                on[(size_t)idx] = (st != CheckState::Off);
            }
            if (lines > row_lines) row_lines = lines;
        }
        int step = row_lines > 1 ? 42 : 27;
        c.note_bottom(c.y + (row_lines > 1 ? 38 : 24));
        c.y += step;
    }
    if (changed) {
        mj::Value arr = mj::Value::array();
        for (int i = 0; i < n; ++i)
            if (on[(size_t)i]) arr.push(mj::Value(cases[(size_t)i].name));
        c.params[key] = std::move(arr);
    }
    c.y += 4;
    for (int i = 0; i < n; ++i)
        if (on[(size_t)i]) active.push_back(i);
}

inline int pc_opt_switch_case(const mj::Value& p, const std::vector<PcOptCase>& cases, bool on) {
    const std::string want = on ? "true" : "false";
    for (int i = 0; i < (int)cases.size(); ++i)
        if (pc_opt_match(cases[(size_t)i].name, cases[(size_t)i].label, want)) return i;
    if (on) {
        if (auto* defs = p.find("default_cases"); defs && defs->is_array())
            for (auto& d : defs->items())
                if (d.is_string())
                    for (int i = 0; i < (int)cases.size(); ++i)
                        if (pc_opt_match(cases[(size_t)i].name, cases[(size_t)i].label, d.as_string())) return i;
    }
    return -1;
}

inline void pc_opt_draw_switch(PanelCtx& c, const std::string& key, const mj::Value& p,
                               const std::vector<PcOptCase>& cases, std::vector<int>& active) {
    std::wstring label = gui::widen(p.get_str("description", key));
    pc_check(c, key, label);
    bool def = p.has("default") ? p.find("default")->as_bool(false) : false;
    bool on = c.get_bool(key, def) || c.get_once(key);
    int idx = pc_opt_switch_case(p, cases, on);
    std::wstring help = gui::widen(p.get_str("help", ""));
    if (help.empty() && idx >= 0 && idx < (int)cases.size()) help = gui::widen(cases[(size_t)idx].help);
    if (!help.empty()) { pc_opt_help(c, help, 24, 12); c.y += 6; }
    if (idx >= 0) active.push_back(idx);
}

inline void pc_opt_draw_select(PanelCtx& c, const std::string& key, const mj::Value& p,
                               const std::vector<PcOptCase>& cases, std::vector<int>& active) {
    std::wstring label = gui::widen(p.get_str("description", key));
    c.g.text_clipped({ c.x, c.y, c.right, c.y + 16 }, label, c.g.theme.dim, c.g.font_small);
    c.note_bottom(c.y + 16);
    c.y += 18;
    const int n = (int)cases.size();
    if (n <= 0) return;
    std::vector<std::wstring> opts;
    opts.reserve((size_t)n);
    for (auto& ci : cases) opts.push_back(gui::widen(ci.label));
    std::string stored = c.get_str(key);
    int cur = 0;
    bool matched = false;
    for (int i = 0; i < n; ++i)
        if (pc_opt_match(cases[(size_t)i].name, cases[(size_t)i].label, stored)) { cur = i; matched = true; break; }
    if (!matched) {
        std::string def = p.get_str("default", "");
        for (int i = 0; i < n; ++i)
            if (pc_opt_match(cases[(size_t)i].name, cases[(size_t)i].label, def)) { cur = i; break; }
    }
    RECT r{ c.x, c.y, c.right, c.y + 28 };
    std::string id = c.exec_id + ":" + c.task + ":" + key;
    int hit = c.g.combo(id.c_str(), r, opts, cur);
    int sel = (hit >= 0 && hit < n) ? hit : cur;
    if (hit >= 0 || !matched) {
        const std::string canon = cases[(size_t)sel].label;
        if (c.get_str(key) != canon) c.set_str(key, canon);
    }
    c.y += 36;
    c.note_bottom(r.top + 28);
    std::wstring help;
    if (!cases[(size_t)sel].help.empty()) help = gui::widen(cases[(size_t)sel].help);
    else help = gui::widen(p.get_str("help", ""));
    if (!help.empty()) { pc_opt_help(c, help, 0, 12); c.y += 6; }
    active.push_back(sel);
}

inline void pc_opt_draw_input(PanelCtx& c, const std::string& key, const mj::Value& p) {
    std::wstring label = gui::widen(p.get_str("description", key));
    std::string v;
    auto it = c.params.find(key);
    if (it != c.params.end()) {
        const mj::Value& pv = it->second;
        if (pv.is_string()) v = pv.as_string();
        else if (pv.is_number()) v = mj::Value::dump(pv);
        else if (pv.is_bool()) v = pv.as_bool() ? "true" : "false";
    }
    // 标签按文字宽度让位给输入框：循环执行/排轴数据这类短标签不再挤占输入区域
    int LBL = (int)c.g.text_size(label, c.g.font).cx + 10;
    if (LBL < 64) LBL = 64;
    if (LBL > 140) LBL = 140;
    int y0 = c.y;
    pc_label(c, { c.x, c.y, c.x + LBL - 8, c.y + 24 }, label);
    RECT r{ c.x + LBL, c.y, c.right, c.y + 24 };
    std::string before = v;
    c.g.text_input((c.exec_id + ":" + c.task + ":" + key).c_str(), r, v, nullptr);
    c.set_str(key, v, v != before);
    c.y += 36;
    c.note_bottom(y0 + 24);
    std::wstring help = gui::widen(p.get_str("help", ""));
    if (!help.empty()) { pc_opt_help(c, help, 0, 24); c.y += 6; }
}

inline void pc_opt_draw_node(PanelCtx& c, const std::map<std::string, const mj::Value*>& by_name,
                             const mj::Value& p, int depth, int base_x, std::set<std::string>& drawn) {
    const std::string key = p.get_str("name", "");
    if (key.empty() || !drawn.insert(key).second) return;
    const int saved_x = c.x;
    int ind = depth > 3 ? 3 : depth;
    c.x = base_x + ind * 8;   // 8px/级：保留层级感，也给双列武器清单留足宽度
    const std::string type = p.get_str("option_type", p.get_str("type", "string"));
    std::vector<PcOptCase> cases = pc_opt_cases(p);
    std::vector<int> active;
    if (type == "switch" || (type == "bool" && !cases.empty())) {
        pc_opt_draw_switch(c, key, p, cases, active);
    } else if (type == "checkbox") {
        pc_opt_draw_checkbox(c, key, p, cases, active);
    } else if (type == "select" && !cases.empty()) {
        pc_opt_draw_select(c, key, p, cases, active);
    } else {
        pc_opt_draw_input(c, key, p);
    }
    c.x = saved_x;
    for (int idx : active) {
        if (idx < 0 || idx >= (int)cases.size()) continue;
        for (const auto& ck : cases[(size_t)idx].options) {
            auto it = by_name.find(ck);
            if (it != by_name.end() && it->second) {
                pc_opt_draw_node(c, by_name, *it->second, depth + 1, base_x, drawn);
            }
        }
    }
}

inline bool panel_end_essence(PanelCtx& c, const std::vector<mj::Value>* specs) {
    if (!specs || specs->empty()) return panel_generic(c, specs);
    std::map<std::string, const mj::Value*> by_name;
    bool has_tree = false;
    for (auto& p : *specs) {
        const std::string key = p.get_str("name", "");
        if (!key.empty()) by_name[key] = &p;
        if (p.has("case_meta") || p.get_bool("root", false)) has_tree = true;
    }
    if (!has_tree) return panel_generic(c, specs);   // 旧 worker 目录缺树形元数据时回退
    std::set<std::string> drawn;
    const int base_x = c.x;
    bool any_root = false;
    for (auto& p : *specs) {
        if (!p.get_bool("root", false)) continue;
        any_root = true;
        const int before = c.y;
        pc_opt_draw_node(c, by_name, p, 0, base_x, drawn);
        if (c.y > before) c.y += 6;
    }
    if (!any_root) return panel_generic(c, specs);
    return true;
}

inline bool draw_task_panel(PanelCtx& c, const std::vector<mj::Value>* specs = nullptr) {
    // 先用官方 default 预填充，保证面板打开即显示默认值
    c.apply_defaults(specs);
    if (c.kind == "src") return panel_src(c, specs);
    if (c.task == "StartUp") return panel_startup(c);
    if (c.task == "Fight") return panel_fight(c);
    if (c.task == "Infrast") return panel_infrast(c);
    if (c.task == "Recruit") return panel_recruit(c);
    if (c.task == "Mall") return panel_mall(c);
    if (c.task == "Award") return panel_award(c);
    if (c.task == "Roguelike") return panel_roguelike(c);
    if (c.task == "AccountSwitch") return panel_account_switch(c);
    if (c.task == "Depot" || c.task == "DepotMaintain") return panel_depot(c);
    if (c.task == "OperProgress") return panel_oper_progress(c);
    if (c.task == "UserDataUpdate") return panel_user_data_update(c);
    if (c.task == "SwitchTheme") return panel_switch_theme(c);
    if (c.task == "OperBox") return panel_operbox(c);
    if (c.task == "Reclamation") return panel_reclamation(c);
    if (c.task == "Copilot") return panel_copilot(c);
    if (c.task == "Custom") return panel_custom(c);
    if (c.task == "CloseDown") return panel_closedown(c);
    if (c.task == "DailyRewards") return panel_end_daily(c);
    if (c.task == "AutoCollect") return panel_end_collect(c);
    if (c.task == "AutoEssence") return panel_end_essence(c, specs);
    if (c.task == "ProtocolSpace") return panel_end_protocol(c);
    if (c.task == "GiftOperator") return panel_end_gift(c);
    if (c.task == "VisitFriends") return panel_end_friends(c);
    // 未定制任务：按 catalog 类型渲染通用面板（与官方视觉一致）
    return panel_generic(c, specs);
}

} // namespace hub
