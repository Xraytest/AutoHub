// AutoHub 零依赖立即模式 GUI 框架（Win32 + GDI 双缓冲）
// 特性：按钮/复选框/文本输入/选项条/滚动区域/卡片面板、CJK 字体、剪裁栈、
//       热激活焦点跟踪、后台线程数据快照友好（渲染只读快照）
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
// GDI+ 需要完整 windows.h，不能定义 WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <gdiplus.h>
#pragma comment(lib, "gdiplus.lib")
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "util.hpp"

namespace gui {

// ---------------------------------------------------------------- 主题
// 配色与控件尺寸取自 MAA 官方 GUI（HandyControl Light 主题，见
// MaaAssistantArknights/src/MaaWpfGui/Res/Theme.xaml -> HandyControl Light.xaml）
// Primary #326cf3 / Background #eeeeee / Region #ffffff / Border #e0e0e0
// PrimaryText #212121 / SecondaryText #757575 / ThirdlyText #bdbdbd
// Success #2db84d / Warning #e9af20 / Danger #db3340 / Accent #f8491e
// 控件高 28、圆角 4、内边距 (10,5)、左列宽 190、外框 Margin 20
struct Theme {
    // 页面底色用的是 RegionBrush（Light=#FFFFFF / Dark=#1C1C1C），不是 BackgroundColor
    // #eeeeee —— 实测官方浅色截图整页（含标题栏、标签条、列间留白）都是纯白，
    // 卡片只靠 BorderColor #E0E0E0 的 1px 描边区分。#eeeeee 只作为 hover 等叠加层出现。
    COLORREF bg = RGB(0xFF, 0xFF, 0xFF);            // RegionBrush（官方 Light）
    COLORREF panel = RGB(0xFF, 0xFF, 0xFF);         // RegionColor
    COLORREF border = RGB(0xE0, 0xE0, 0xE0);        // BorderColor
    COLORREF text = RGB(0x21, 0x21, 0x21);          // PrimaryTextColor
    COLORREF dim = RGB(0x75, 0x75, 0x75);           // SecondaryTextColor
    COLORREF faint = RGB(0x76, 0x76, 0x76);         // ThirdlyTextColor（原 #BDBDBD 对白底仅 1.88:1，调深保可读）
    COLORREF primary = RGB(0x32, 0x6C, 0xF3);       // PrimaryColor
    COLORREF primary_dark = RGB(0x32, 0x6C, 0xF3);  // DarkPrimaryColor（按钮 hover 底色）
    COLORREF accent_text = RGB(0x32, 0x6C, 0xF3);   // 选中/分组/链接文字（深色模式单独提亮）
    COLORREF primary_light = RGB(0xF3, 0xFB, 0xFF); // LightPrimaryColor
    COLORREF checkbox_border = RGB(0x8A, 0x8F, 0x98); // 未勾选方框描边（border 过淡，白底仅 1.2:1）
    COLORREF ok = RGB(0x2D, 0xB8, 0x4D);            // SuccessColor
    COLORREF warn = RGB(0xE9, 0xAF, 0x20);          // WarningColor
    COLORREF err = RGB(0xDB, 0x33, 0x40);           // DangerColor
    COLORREF hover = RGB(0xF3, 0xF3, 0xF3);         // MouseOverRegionBrush（官方 Light 覆盖值）
    // TaskQueue.TaskItemStatus.*：官方为 #20 前缀（12.5% 黑底叠加），
    // 折算为叠在白色根底（RegionBrush）上的实色
    COLORREF status_running = RGB(0xEC, 0xF3, 0xFD);  // #206C9CF3 InProgress
    COLORREF status_done = RGB(0xEB, 0xF9, 0xEB);     // #2060D060 Completed
    COLORREF status_error = RGB(0xFF, 0xEC, 0xEC);    // #20FF6666 Error
    COLORREF status_skipped = RGB(0xF2, 0xF2, 0xF2);  // Skipped
    COLORREF row_alt = RGB(0xF3, 0xF3, 0xF3);       // SecondaryRegionBrush（Light 覆盖为 #F3F3F3）
    // 官方背景层级：Light 下 RegionBrush=#FFFFFF，RegionBrushOpacity25=#40FFFFFF
    // 叠加在白根底上仍是纯白（Opacity 系列只在设置了背景图时才有可见差异）
    COLORREF card_bg = RGB(0xFF, 0xFF, 0xFF);      // RegionBrushOpacity25 实色
    COLORREF card_bg_soft = RGB(0xFD, 0xFD, 0xFD); // MouseOverRegionBrushOpacity10（日志卡片底）
    // 复选框底色走控件自身 Background（Light 实色白），边框 BorderColor
    COLORREF checkbox_bg = RGB(0xFF, 0xFF, 0xFF);
    // NoSelectedHighlightListBoxItemStyle：默认背景 = 卡片白；
    // IsMouseOver = MouseOverRegionBrushOpacity75(#BFEEEEEE 叠白) = #F2F2F2
    COLORREF item_bg = RGB(0xFF, 0xFF, 0xFF);
    COLORREF item_hover = RGB(0xF2, 0xF2, 0xF2);
    COLORREF trace_text = RGB(0x80, 0x80, 0x80);    // TraceLogBrush（Light=Gray）
    COLORREF danger_bg = RGB(254, 242, 242);
    COLORREF warn_bg = RGB(255, 248, 235);
    COLORREF warn_text = RGB(180, 120, 10);
    COLORREF disabled_bg = RGB(245, 246, 248);
    COLORREF disabled_text = RGB(0x7E, 0x88, 0x94);
    COLORREF disabled_border = RGB(0xC9, 0xCE, 0xD6);
    COLORREF scroll_track = RGB(0xF0, 0xF0, 0xF0);
    COLORREF scroll_thumb = RGB(0x8E, 0x94, 0xA0);
    COLORREF scroll_thumb_hov = RGB(0x6F, 0x77, 0x85);
    COLORREF scroll_thumb_edge = RGB(0x42, 0x42, 0x42);

    // ---- 亮/暗主题（官方 Res/Themes/Dark.xaml）----

    // 官方 Dark.xaml 权威值：
    //   RegionBrush #1C1C1C、PrimaryTextBrush #E6E6E6、PrimaryBrush #326cf3、
    //   MouseOverRegionBrush #2B2B30、RegionBrushOpacity50 #7F1C1C1C
    // 无 alpha 合成能力，Opacity* 折算为等效实色（卡片略亮于背景，靠边框分层）
    static Theme make_dark() {
        Theme t;
        t.bg             = RGB(0x1C, 0x1C, 0x1C);   // RegionBrush（官方）
        t.panel          = RGB(0x23, 0x23, 0x26);
        t.card_bg        = RGB(0x23, 0x23, 0x26);   // RegionBrushOpacity25 等效
        t.card_bg_soft   = RGB(0x1F, 0x1F, 0x22);
        t.checkbox_bg    = RGB(0x2E, 0x2E, 0x33);   // RegionBrushOpacity50 等效
        t.item_bg        = RGB(0x23, 0x23, 0x26);
        t.item_hover     = RGB(0x2B, 0x2B, 0x30);   // MouseOverRegionBrush（官方）
        t.status_running = RGB(0x1F, 0x26, 0x37);   // #20326CF3 叠 #1C1C1C
        t.status_done    = RGB(0x2B, 0x36, 0x2B);   // #2090EE90
        t.status_error   = RGB(0x37, 0x21, 0x21);   // #20FF4444
        t.status_skipped = RGB(0x27, 0x27, 0x2B);
        t.trace_text     = RGB(0xA9, 0xA9, 0xA9);   // TraceLogBrush（Dark=DarkGray）
        t.hover          = RGB(0x2B, 0x2B, 0x30);
        t.row_alt        = RGB(0x1F, 0x1F, 0x22);
        t.border         = RGB(0x3E, 0x3E, 0x42);
        t.text           = RGB(0xE6, 0xE6, 0xE6);   // PrimaryTextBrush（官方）
        t.dim            = RGB(0x9E, 0x9E, 0x9E);   // SecondaryText 等效
        t.faint          = RGB(0x96, 0x96, 0x96);   // ThirdlyText 等效（提亮保暗底可读）
        t.primary        = RGB(0x32, 0x6C, 0xF3);   // PrimaryBrush（官方，亮暗同色）
        t.primary_dark   = RGB(0x2A, 0x5C, 0xD6);
        t.accent_text    = RGB(0x8A, 0xB4, 0xFF);   // 深底上提高选中/链接文字对比
        t.primary_light  = RGB(0x1E, 0x2A, 0x40);
        t.checkbox_border = RGB(0x7A, 0x7A, 0x82);
        t.danger_bg      = RGB(0x3A, 0x20, 0x22);
        t.warn_bg        = RGB(0x38, 0x2F, 0x1A);
        t.warn_text      = RGB(0xF0, 0xC4, 0x52);
        t.disabled_bg    = RGB(0x28, 0x28, 0x2C);
        t.disabled_text  = RGB(0x8A, 0x8A, 0x90);
        t.disabled_border = RGB(0x4A, 0x4A, 0x50);
        t.scroll_track   = RGB(0x28, 0x28, 0x2C);
        t.scroll_thumb   = RGB(0x70, 0x70, 0x7A);
        t.scroll_thumb_hov = RGB(0x92, 0x92, 0x9E);
        t.scroll_thumb_edge = RGB(0xB8, 0xB8, 0xC2);
        return t;
    }

    // 切换主题（dark=false 回到默认亮色）
    void set_dark(bool d) { *this = d ? make_dark() : Theme{}; }
};

inline std::wstring widen(const std::string& s) { return util::utf8_to_wide(s); }

// ---------------------------------------------------------------- 输入
struct Input {
    POINT mouse{ 0, 0 };
    bool down = false;        // 左键按住
    bool pressed = false;     // 本帧刚按下
    bool released = false;    // 本帧刚松开
    bool rdown = false;       // 右键按住
    bool rpressed = false;    // 本帧刚按下右键
    bool rreleased = false;   // 本帧刚松开右键
    int wheel = 0;            // 本帧滚轮增量
    std::wstring char_inputs; // WM_CHAR（每帧可能包含多个 UTF-16 字符，如 IME 上屏）
    int vk = 0;               // WM_KEYDOWN
};

// 复选框三态（对应 MAA：关 / 开 / 仅生效一次）
enum class CheckState { Off = 0, On = 1, Once = 2 };

// ---------------------------------------------------------------- GUI 上下文
class Gui {
public:
    Theme theme;
    HFONT font = nullptr;       // 12px —— 官方 WPF 默认正文
    HFONT font_bold = nullptr;  // 12px 粗体
    HFONT font_small = nullptr; // 11px —— 官方辅助/次级文字
    HFONT font_title = nullptr; // 14px 粗体 —— 官方标题
    HFONT font_lg = nullptr;    // 16px 粗体 —— 引导页分节标题
    HFONT font_hero = nullptr;  // 24px 粗体 —— 欢迎页主标题

    ~Gui() {
        release_scrim();
        for (auto& kv : solid_brushes_) if (kv.second) DeleteObject(kv.second);
        solid_brushes_.clear();
        if (font) { DeleteObject(font); font = nullptr; }
        if (font_bold) { DeleteObject(font_bold); font_bold = nullptr; }
        if (font_small) { DeleteObject(font_small); font_small = nullptr; }
        if (font_title) { DeleteObject(font_title); font_title = nullptr; }
        if (font_lg) { DeleteObject(font_lg); font_lg = nullptr; }
        if (font_hero) { DeleteObject(font_hero); font_hero = nullptr; }
    }

    void init_fonts() {
        if (font) return;
        // WPF 的 FontSize 单位是 DIP（96DPI 下 = px），不是磅：官方默认正文 12、辅助 11，
        // 标题 14、大标题 16。实测官方截图「使用药剂」4 字 47px、「自动战斗」4 字 46px，
        // 均对应 12px —— 早先按 12pt≈16px 换算是把 DIP 当成了磅，整页文字因此大了一圈。
        font = make_font(12, false);
        font_bold = make_font(12, true);
        font_small = make_font(11, false);
        font_title = make_font(14, true);
        font_lg = make_font(16, true);
        font_hero = make_font(24, true);
    }

    // ------------------------------------------------------------ 帧
    void begin(const Input& in) {
        ++combo_pass_;
        in_ = in;
        combo_left_down_ = in.down;
        combo_right_down_ = in.rdown;
        combo_pop_.live = false;
        combo_anchor_press_.clear();
        wheel_used_ = false;
        route_combo_input();
    }

    void end() {
        // 一个绘制帧可能 begin() 两次（底层、模态层），但只提交一次几何。
        if (combo_drawn_.pop.key.empty() || combo_drawn_.pop.key != combo_open_
            || combo_drawn_.pop.pass != combo_pass_) {
            close_combo();
            combo_drawn_ = {};
        }
        combo_shown_ = std::move(combo_drawn_);
        combo_drawn_ = {};
        // 只有本帧仍在同一绘制 pass 且可见的 owner 能在下一帧收到选择。
        combo_pick_ = combo_next_pick_.owner_seen && combo_next_pick_.pass == combo_pass_
                    ? std::move(combo_next_pick_) : ComboPick{};
        combo_next_pick_ = {};
        combo_pass_ = 0;

        if (in_.released || !in_.down) {
            active_.clear();
            scroll_drag_ = nullptr;
        }
        if (in_.rreleased || !in_.rdown) r_active_.clear();
        if (!combo_left_down_) {
            combo_left_owned_ = false;
            combo_anchor_held_ = false;
            combo_scroll_drag_ = false;
        }
        if (!combo_right_down_) combo_right_owned_ = false;
    }

    void cancel_active() {
        active_.clear();
        r_active_.clear();
        scroll_drag_ = nullptr;
        combo_anchor_held_ = false;
        combo_scroll_drag_ = false;
    }

    // ------------------------------------------------------------ 图元
    void fill(RECT r, COLORREF c) {
        HBRUSH b = nullptr;
        auto it = solid_brushes_.find(c);
        if (it == solid_brushes_.end()) {
            b = CreateSolidBrush(c);
            if (!b) return;
            solid_brushes_.emplace(c, b);
        } else {
            b = it->second;
        }
        FillRect(dc_, &r, b);
    }

    // 模态遮罩：把已经画好的内容整体压暗，而不是盖一块实心纯黑。
    // alpha 0..255；150 ≈ 59% 黑，底层卡片/文字仍可辨认轮廓。
    // 立即模式没有真 Alpha，这里用 AlphaBlend + 常亮 alpha 做逐像素混合；
    // 源是缓存的黑底 DIB，按物理像素 1:1 贴，避免 MM_ANISOTROPIC 下拉伸发虚。
    void scrim(RECT r, int alpha = 150) {
        RECT rr{};
        IntersectRect(&rr, &r, &clip_);
        if (IsRectEmpty(&rr)) return;
        const int x0 = MulDiv(rr.left, dpi_, 96), y0 = MulDiv(rr.top, dpi_, 96);
        const int x1 = MulDiv(rr.right, dpi_, 96), y1 = MulDiv(rr.bottom, dpi_, 96);
        const int w = x1 - x0, h = y1 - y0;
        if (w <= 0 || h <= 0) return;
        ensure_scrim(w, h);
        if (!scrim_dc_ || scrim_w_ < w || scrim_h_ < h) {
            // 兜底：混合不可用时退回原来的暗色实底，绝不把遮罩画丢
            fill(rr, RGB(0x10, 0x10, 0x10));
            return;
        }
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = (BYTE)(alpha < 0 ? 0 : (alpha > 255 ? 255 : alpha));
        bf.AlphaFormat = 0;
        int save = SaveDC(dc_);
        SetMapMode(dc_, MM_TEXT);
        BOOL ok = AlphaBlend(dc_, x0, y0, w, h, scrim_dc_, 0, 0, w, h, bf);
        if (save) RestoreDC(dc_, save);
        // 目标 DC 不支持混合（例如 PrintWindow 的兼容位图）时退回暗色实底
        if (!ok) fill(rr, RGB(0x10, 0x10, 0x10));
    }

    // 位图绘制：把 HBITMAP 按 src 尺寸拉伸到 dst（沿用当前裁剪区，滚动区里也能用）
    void image(RECT dst, HBITMAP bmp, int src_w, int src_h) {
        if (!bmp || src_w <= 0 || src_h <= 0 || dst.right <= dst.left || dst.bottom <= dst.top) return;
        HDC mem = CreateCompatibleDC(dc_);
        if (!mem) return;
        HGDIOBJ old = SelectObject(mem, bmp);
        int save = SaveDC(dc_);
        if (save) IntersectClipRect(dc_, clip_.left, clip_.top, clip_.right, clip_.bottom);
        SetStretchBltMode(dc_, HALFTONE);
        SetBrushOrgEx(dc_, 0, 0, nullptr);
        StretchBlt(dc_, dst.left, dst.top, dst.right - dst.left, dst.bottom - dst.top,
                   mem, 0, 0, src_w, src_h, SRCCOPY);
        if (save) RestoreDC(dc_, save);
        SelectObject(mem, old);
        DeleteDC(mem);
    }

    void round_rect(RECT r, COLORREF fill, COLORREF line, int radius) {
        // GDI+ 抗锯齿圆角矩形（GDI RoundRect 边缘锯齿明显，与 WPF 观感差距大）
        if (r.right <= r.left || r.bottom <= r.top) return;
        int x = r.left, y = r.top;
        int w = r.right - r.left, h = r.bottom - r.top;
        if (radius < 0) radius = 0;
        if (radius * 2 > w) radius = w / 2;
        if (radius * 2 > h) radius = h / 2;
        using namespace Gdiplus;
        Graphics g(dc_);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
        GraphicsPath path;
        if (radius <= 0) {
            path.AddRectangle(Rect(x, y, w, h));
        } else {
            int d = radius * 2;
            path.AddArc(x, y, d, d, 180, 90);
            path.AddArc(x + w - d - 1, y, d, d, 270, 90);
            path.AddArc(x + w - d - 1, y + h - d - 1, d, d, 0, 90);
            path.AddArc(x, y + h - d - 1, d, d, 90, 90);
            path.CloseFigure();
        }
        if (fill != CLR_INVALID) {
            SolidBrush br(Color(255, GetRValue(fill), GetGValue(fill), GetBValue(fill)));
            g.FillPath(&br, &path);
        }
        if (line != CLR_INVALID) {
            Pen pen(Color(255, GetRValue(line), GetGValue(line), GetBValue(line)), 1.0f);
            g.DrawPath(&pen, &path);
        }
    }
    SIZE text_size(const std::wstring& s, HFONT f) {
        SIZE sz{ 0, 0 };
        HGDIOBJ old = SelectObject(dc_, f);
        GetTextExtentPoint32W(dc_, s.c_str(), (int)s.size(), &sz);
        SelectObject(dc_, old);
        return sz;
    }
    // 一次 GDI 调用取出能放进 avail 像素的最长前缀字符数（UTF-16 单元），
    // 供长日志折行替代逐行二分 text_size；不拆代理对。
    int text_fit_chars(const wchar_t* p, int len, int avail, HFONT f) {
        if (!p || len <= 0 || avail <= 0) return 0;
        HGDIOBJ old = SelectObject(dc_, f);
        int fit = 0;
        SIZE sz{ 0, 0 };
        BOOL ok = GetTextExtentExPointW(dc_, p, len, avail, &fit, nullptr, &sz);
        SelectObject(dc_, old);
        if (!ok || fit < 0) return 0;
        if (fit > len) fit = len;
        if (fit > 0 && fit < len && (p[fit - 1] & 0xFC00) == 0xD800 && (p[fit] & 0xFC00) == 0xDC00)
            --fit;
        return fit;
    }
    // 一次 GetTextExtentExPointW 取出整行每个 UTF-16 单元的前缀宽度，
    // 再在内存里按 avail 切行：长日志历史按新宽度重新折行只需每行一次 GDI 调用。
    std::vector<std::wstring> wrap_text(const std::wstring& s, int avail, HFONT f) {
        std::vector<std::wstring> rows;
        if (s.empty() || avail <= 0) return rows;
        const int n = (int)s.size();
        HGDIOBJ old = SelectObject(dc_, f);
        std::vector<int> dx((size_t)n, 0);
        int fit = 0;
        SIZE total{ 0, 0 };
        BOOL ok = GetTextExtentExPointW(dc_, s.c_str(), n, 0x10000000, &fit, dx.data(), &total);
        SelectObject(dc_, old);
        if (!ok || fit < n) {
            // 极端情况退回逐行量宽
            size_t pos = 0;
            while (pos < s.size()) {
                int rem = (int)(s.size() - pos);
                int k = text_fit_chars(s.c_str() + pos, rem, avail, f);
                if (k <= 0) {
                    k = 1;
                    if (pos + 1 < s.size() && (s[pos] & 0xFC00) == 0xD800 &&
                        (s[pos + 1] & 0xFC00) == 0xDC00) k = 2;
                }
                rows.push_back(s.substr(pos, (size_t)k));
                pos += (size_t)k;
            }
            return rows;
        }
        if (total.cx <= avail) {
            rows.push_back(s);
            return rows;
        }
        int line_start = 0;
        while (line_start < n) {
            int base = line_start > 0 ? dx[(size_t)line_start - 1] : 0;
            int lo = line_start, hi = n - 1, best = line_start - 1;
            while (lo <= hi) {
                int mid = lo + (hi - lo) / 2;
                if (dx[(size_t)mid] - base <= avail) { best = mid; lo = mid + 1; }
                else hi = mid - 1;
            }
            int end = best + 1;
            if (end <= line_start) {
                end = line_start + 1;
                if (end < n && (s[line_start] & 0xFC00) == 0xD800 && (s[end] & 0xFC00) == 0xDC00)
                    ++end;
            } else if (end < n && (s[end - 1] & 0xFC00) == 0xD800 && (s[end] & 0xFC00) == 0xDC00) {
                --end;
                if (end <= line_start) {
                    end = line_start + 1;
                    if (end < n && (s[line_start] & 0xFC00) == 0xD800 && (s[end] & 0xFC00) == 0xDC00)
                        ++end;
                }
            }
            rows.push_back(s.substr((size_t)line_start, (size_t)(end - line_start)));
            line_start = end;
        }
        return rows;
    }
    void text(int x, int y, const std::wstring& s, COLORREF c, HFONT f) {
        RECT rc = clip_;
        SetTextColor(dc_, c);
        SetBkMode(dc_, TRANSPARENT);
        HGDIOBJ old = SelectObject(dc_, f);
        // 手动逐行（支持 \n）
        size_t start = 0;
        int ly = y;
        while (start <= s.size()) {
            size_t nl = s.find(L'\n', start);
            std::wstring line = s.substr(start, nl == std::wstring::npos ? std::wstring::npos : nl - start);
            ExtTextOutW(dc_, x, ly, ETO_CLIPPED, &rc, line.c_str(), (UINT)line.size(), nullptr);
            if (nl == std::wstring::npos) break;
            start = nl + 1;
            SIZE sz = text_size(L"A", f);
            ly += sz.cy + 2;
        }
        SelectObject(dc_, old);
    }
    void text_clipped(RECT r, const std::wstring& s, COLORREF c, HFONT f, bool ellipsis = true) {
        int avail = r.right - r.left;
        std::wstring t = ellipsis ? this->ellipsize(s, avail, f) : s;
        SIZE sz = text_size(t, f);
        text(r.left, r.top + (r.bottom - r.top - sz.cy) / 2, t, c, f);
    }
    // 同 text_clipped，但在给定矩形内水平居中（标题/说明等需要对齐同一条中轴时用）
    void text_centered_clipped(RECT r, const std::wstring& s, COLORREF c, HFONT f,
                               bool ellipsis = true) {
        int avail = r.right - r.left;
        std::wstring t = ellipsis ? this->ellipsize(s, avail, f) : s;
        SIZE sz = text_size(t, f);
        int tx = r.left + (avail - sz.cx) / 2;
        if (tx < r.left) tx = r.left;
        text(tx, r.top + (r.bottom - r.top - sz.cy) / 2, t, c, f);
    }

    // ------------------------------------------------------------ 文本自适应
    // 按像素宽度截断并补省略号。UTF-16 代理对安全：不会把 emoji 劈成半个。
    // 二分最长可容纳前缀（每次只量前缀+省略号），避免从尾部逐字符删除导致的 O(n²)
    // 量宽：大段 JSON raw 进入日志/事件页时，逐字回退曾在单行上耗时数秒到数十秒。
    std::wstring ellipsize(const std::wstring& s, int avail, HFONT f) {
        if (avail <= 0) return L"";
        if (text_size(s, f).cx <= avail) return s;
        const std::wstring mark = L"\u2026";
        size_t lo = 0, hi = s.size();
        while (lo < hi) {
            size_t mid = lo + (hi - lo + 1) / 2;
            if (text_size(s.substr(0, mid) + mark, f).cx <= avail) lo = mid;
            else hi = mid - 1;
        }
        // 不把代理对劈成半个：若切点落在高/低代理之间，回退一个 UTF-16 单元。
        if (lo > 0 && lo < s.size() && (s[lo - 1] & 0xFC00) == 0xD800 &&
            (s[lo] & 0xFC00) == 0xDC00) {
            --lo;
        }
        return lo > 0 ? s.substr(0, lo) + mark : mark;
    }

    // 把标签塞进 avail 像素：先试 14px，再退 12px，最后 12px + 省略号。
    // 保证返回的 (字体, 文本) 组合一定放得下，调用方无需再判断。
    void fit_label(const std::wstring& s, int avail, HFONT& out_font, std::wstring& out_text) {
        out_font = font;
        out_text = s;
        if (avail <= 0) { out_text = L""; return; }
        if (text_size(s, font).cx <= avail) return;
        out_font = font_small;
        if (text_size(s, font_small).cx <= avail) return;
        out_text = ellipsize(s, avail, font_small);
    }

    // ------------------------------------------------------------ 命中测试
    bool hovered(RECT r) const {
        return PtInRect(&r, in_.mouse) && PtInRect(&clip_, in_.mouse);
    }
    // 面板里自绘的小控件（列表行删除键等）用它判定「本帧在该格按下」
    bool click_in(RECT r) const { return hovered(r) && in_.pressed; }

    // ------------------------------------------------------------ 滚动区域
    // 注意：滚动通过调用方在绘制时手动减去 scroll 值实现，
    // 不使用 SetViewportOrigin，保证鼠标命中测试与视觉位置一致。
    void begin_scroll(RECT r, int content_h, float& scroll_y) {
        scroll_rect_ = r;
        scroll_content_h_ = content_h;
        scroll_y_ = &scroll_y;
        if (hovered(r) && in_.wheel && !wheel_used_) {
            *scroll_y_ -= in_.wheel * 40.0f;
            wheel_used_ = true;
        }
        int max_scroll = content_h - (r.bottom - r.top);
        if (max_scroll < 0) max_scroll = 0;
        if (*scroll_y_ < 0) *scroll_y_ = 0;
        if (*scroll_y_ > max_scroll) *scroll_y_ = (float)max_scroll;
        push_clip(r);
    }
    void end_scroll() {
        draw_scrollbar();   // 先画滚动条（仍在裁剪区内，位置正确）
        pop_clip();
    }

    // 官方图标集（几何取自 MaaWpfGui/Res/Styles/Basic/Geometries.xaml）
    // TaskQueueAddTaskIcon：细描边圆圈 + 加号
    void icon_add_task(RECT r, COLORREF c) {
        using namespace Gdiplus;
        Graphics g(dc_);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        int w = r.right - r.left, h = r.bottom - r.top;
        int d = w < h ? w : h;
        Pen pen(Color(255, GetRValue(c), GetGValue(c), GetBValue(c)), 1.4f);
        g.DrawEllipse(&pen, (REAL)(r.left + (w - d) / 2), (REAL)(r.top + (h - d) / 2),
                      (REAL)(d - 2), (REAL)(d - 2));
        int cx = r.left + w / 2, cy = r.top + h / 2, arm = d / 4;
        g.DrawLine(&pen, cx - arm, cy, cx + arm, cy);
        g.DrawLine(&pen, cx, cy - arm, cx, cy + arm);
    }
    // 任务操作图标（22x22 按钮内 14x14，官方 TaskActionButtonStyle）
    void icon_copy_task(RECT r, COLORREF c) {
        using namespace Gdiplus;
        Graphics g(dc_);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        int w = r.right - r.left, h = r.bottom - r.top;
        int bw = w * 6 / 10, bh = h * 6 / 10;
        Pen pen(Color(255, GetRValue(c), GetGValue(c), GetBValue(c)), 1.6f);
        SolidBrush br(Color(255, GetRValue(theme.card_bg), GetGValue(theme.card_bg),
                            GetBValue(theme.card_bg)));
        g.FillRectangle(&br, r.left, r.top + h - bh - 1, bw, bh);
        g.DrawRectangle(&pen, r.left, r.top + h - bh - 1, bw, bh);
        g.DrawRectangle(&pen, r.left + w - bw - 1, r.top, bw, bh);
    }
    void icon_rename_task(RECT r, COLORREF c) {
        using namespace Gdiplus;
        Graphics g(dc_);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        int w = r.right - r.left, h = r.bottom - r.top;
        SolidBrush br(Color(255, GetRValue(c), GetGValue(c), GetBValue(c)));
        Point pts[4] = { Point(r.left + 1, r.top + h - 3), Point(r.left + w - 4, r.top + 2),
                         Point(r.left + w - 1, r.top + 5), Point(r.left + 4, r.top + h - 1) };
        g.FillPolygon(&br, pts, 4);
    }
    void icon_delete_task(RECT r, COLORREF c) {
        using namespace Gdiplus;
        Graphics g(dc_);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        int w = r.right - r.left, h = r.bottom - r.top;
        Pen pen(Color(255, GetRValue(c), GetGValue(c), GetBValue(c)), 1.6f);
        g.DrawLine(&pen, r.left + 1, r.top + 3, r.left + w - 1, r.top + 3);
        g.DrawRectangle(&pen, r.left + 2, r.top + 5, w - 4, h - 7);
        g.DrawLine(&pen, r.left + w / 2, r.top + 7, r.left + w / 2, r.top + h - 4);
    }

    // 齿轮（官方 ConfigGeometry 是描边齿轮：外齿圈 + 内孔，这里等效为线框）
    void icon_gear(RECT r, COLORREF c) {
        using namespace Gdiplus;
        Graphics g(dc_);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
        int rad = (r.right - r.left) / 2 - 1;
        Pen pen(Color(255, GetRValue(c), GetGValue(c), GetBValue(c)), 1.5f);
        for (int k = 0; k < 8; ++k) {
            double a = k * 3.14159265 / 4.0;
            double c1 = cos(a), s1 = sin(a);
            g.DrawLine(&pen, (REAL)(cx + c1 * (rad - 2)), (REAL)(cy + s1 * (rad - 2)),
                       (REAL)(cx + c1 * (rad + 1)), (REAL)(cy + s1 * (rad + 1)));
        }
        g.DrawEllipse(&pen, (REAL)(cx - rad + 2), (REAL)(cy - rad + 2),
                      (REAL)((rad - 2) * 2), (REAL)((rad - 2) * 2));
        g.DrawEllipse(&pen, (REAL)(cx - rad / 3), (REAL)(cy - rad / 3),
                      (REAL)(rad * 2 / 3), (REAL)(rad * 2 / 3));
    }

    // hc:SplitButton / ComboBox 右端的下拉箭头
    void icon_chevron(RECT r, COLORREF c, bool up) {
        HPEN p = CreatePen(PS_SOLID, 1, c);
        HGDIOBJ old = SelectObject(dc_, p);
        int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
        int dy = up ? -2 : 2;
        MoveToEx(dc_, cx - 3, cy - dy, nullptr);
        LineTo(dc_, cx, cy + dy);
        LineTo(dc_, cx + 3, cy - dy);
        SelectObject(dc_, old);
        DeleteObject(p);
    }
    void icon_chevron_down(RECT r, COLORREF c) { icon_chevron(r, c, false); }

    // 官方 hc:NumericUpDown 右端的菱形（上下箭头共用一条轮廓）
    void icon_diamond(RECT r, COLORREF c) {
        HPEN p = CreatePen(PS_SOLID, 1, c);
        HGDIOBJ old = SelectObject(dc_, p);
        int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
        POINT pts[5] = { { cx, cy - 5 }, { cx + 4, cy }, { cx, cy + 5 }, { cx - 4, cy },
                         { cx, cy - 5 } };
        Polyline(dc_, pts, 5);
        SelectObject(dc_, old);
        DeleteObject(p);
    }

    // 官方 controls:TooltipBlock：贴在所在格右端的「?」圆圈（NormalOpacity=0.25）
    void circle_outline(RECT r, COLORREF c) {
        HPEN p = CreatePen(PS_SOLID, 1, c);
        HGDIOBJ oldp = SelectObject(dc_, p);
        HGDIOBJ oldb = SelectObject(dc_, GetStockObject(NULL_BRUSH));
        Ellipse(dc_, r.left, r.top, r.right, r.bottom);
        SelectObject(dc_, oldb);
        SelectObject(dc_, oldp);
        DeleteObject(p);
    }

    void icon_tip(RECT r, COLORREF c) {
        circle_outline({ (r.left + r.right) / 2 - 5, (r.top + r.bottom) / 2 - 5,
                         (r.left + r.right) / 2 + 6, (r.top + r.bottom) / 2 + 6 }, c);
        text((r.left + r.right) / 2 - 3, (r.top + r.bottom) / 2 - 7, L"?", c, font_small);
    }

    // 官方 ComboBox：Height=30、CornerRadius=4、文本左对齐、右侧灰色下拉箭头。
    // combo() 登记弹出层、交付上帧选择；flush_combo_popup() 只绘制并保存命中几何。
    // keys 与 items 一一对应，使用非空、唯一且稳定的业务键；返回当前 items 的索引。
    // 不传 keys 时须固定选项映射；若标签序列变动，丢弃旧选择而不猜测索引。
    int combo(const char* id, RECT r, const std::vector<std::wstring>& items, int cur,
              const std::wstring& placeholder = L"", bool item_icon = false,
              bool searchable = false, const std::vector<std::string>* keys = nullptr) {
        std::string key = id;
        RECT visible_box{};
        IntersectRect(&visible_box, &r, &clip_);
        int picked = -1;
        if (combo_pick_.owner == key && combo_pick_.pass == combo_pass_ && !IsRectEmpty(&visible_box)) {
            picked = resolve_combo_pick(combo_pick_, items, keys);
            combo_pick_ = {};
        }
        if (combo_next_pick_.owner == key && combo_next_pick_.pass == combo_pass_
            && !IsRectEmpty(&visible_box))
            combo_next_pick_.owner_seen = true;

        int display_cur = picked >= 0 ? picked : cur;
        std::wstring selected_txt = (display_cur >= 0 && display_cur < (int)items.size())
                                  ? items[(size_t)display_cur] : placeholder;
        bool hov = hovered(r);
        bool anchor_press = combo_anchor_press_ == key && !IsRectEmpty(&visible_box);
        bool press = anchor_press || (hov && in_.pressed);
        if (searchable && focus_ != key) combo_edit_[key] = util::wide_to_utf8(selected_txt);
        if (press) {
            if (combo_open_ != key) close_combo();
            if (!anchor_press) active_ = key;
            if (searchable) focus_ = key;
            else focus_.clear();
        }
        if (hov && active_ == key && in_.released) {
            if (combo_open_ == key) {
                close_combo();
                if (searchable) combo_edit_[key] = util::wide_to_utf8(selected_txt);
            } else {
                combo_open_ = key;
                combo_active_ = (display_cur >= 0 && display_cur < (int)items.size())
                              ? display_cur : (items.empty() ? -1 : 0);
                combo_follow_active_ = true;
            }
        }
        bool open = combo_open_ == key;

        round_rect(r, theme.card_bg, open ? theme.primary : theme.border, 4);
        if (searchable) {
            // 开着的锚框走专用路由。只给当前编辑框恢复按键，不暴露给其他控件。
            bool saved_pressed = in_.pressed, saved_down = in_.down;
            if (open && combo_anchor_held_) {
                in_.pressed = anchor_press && hov;
                in_.down = combo_left_down_;
            }
            text_input(key.c_str(), r, combo_edit_[key], nullptr, 0, false, false, 24);
            in_.pressed = saved_pressed;
            in_.down = saved_down;
            if (press && hov && !text_edit_[key].value.empty()) {
                text_edit_[key].anchor = 0;
                text_edit_[key].caret = text_edit_[key].value.size();
            }
        } else {
            int tx0 = r.left + (item_icon ? 28 : 8);
            if (item_icon)
                circle_outline({ r.left + 12, (r.top + r.bottom) / 2 - 8,
                                 r.left + 28, (r.top + r.bottom) / 2 + 8 }, theme.border);
            RECT tr{ tx0, r.top, r.right - 22, r.bottom };
            push_clip(tr);
            text_clipped(tr, selected_txt, selected_txt.empty() ? theme.trace_text : theme.text, font);
            pop_clip();
        }
        icon_chevron_down({ r.right - 18, r.top, r.right - 4, r.bottom }, theme.dim);

        if (open && !IsRectEmpty(&visible_box)) {
            std::wstring filter;
            if (searchable) {
                std::wstring typed = widen(combo_edit_[key]);
                if (typed != selected_txt) filter = typed;
            }
            if (filter != combo_filter_) {
                combo_filter_ = filter;
                combo_scroll_ = 0;
                combo_active_ = items.empty() ? -1 : 0;
                combo_follow_active_ = true;
            }
            std::vector<int> visible;
            visible.reserve(items.size());
            for (int i = 0; i < (int)items.size(); ++i) {
                if (filter.empty()) {
                    visible.push_back(i);
                    continue;
                }
                std::wstring haystack = items[(size_t)i];
                std::wstring needle = filter;
                auto lower = [](wchar_t ch) {
                    return ch >= L'A' && ch <= L'Z' ? (wchar_t)(ch - L'A' + L'a') : ch;
                };
                for (auto& ch : haystack) ch = lower(ch);
                for (auto& ch : needle) ch = lower(ch);
                if (haystack.find(needle) != std::wstring::npos) visible.push_back(i);
            }
            int count = (int)visible.size();
            if (count > 0) {
                if (combo_active_ < 0 || combo_active_ >= count) {
                    combo_active_ = 0;
                    combo_follow_active_ = true;
                }
                if (!searchable) {
                    if (!combo_search_.empty() && GetTickCount() - combo_search_ms_ > 1000)
                        combo_search_.clear();
                    bool searched = false;
                    for (wchar_t ch : in_.char_inputs) {
                        if (ch < 32) continue;
                        combo_search_.push_back(ch);
                        searched = true;
                    }
                    if (searched) {
                        combo_follow_active_ = true;
                        combo_search_ms_ = GetTickCount();
                        std::wstring prefix = combo_search_;
                        auto lower = [](wchar_t ch) {
                            return ch >= L'A' && ch <= L'Z' ? (wchar_t)(ch - L'A' + L'a') : ch;
                        };
                        for (auto& ch : prefix) ch = lower(ch);
                        for (int step = 1; step <= count; ++step) {
                            int pos = (combo_active_ + step) % count;
                            std::wstring label = items[(size_t)visible[(size_t)pos]];
                            for (auto& ch : label) ch = lower(ch);
                            if (label.rfind(prefix, 0) == 0) {
                                combo_active_ = pos;
                                break;
                            }
                        }
                    }
                }
                if (!searchable && in_.vk == VK_UP) combo_active_ = (combo_active_ + count - 1) % count;
                if (!searchable && in_.vk == VK_DOWN) combo_active_ = (combo_active_ + 1) % count;
                if (!searchable && in_.vk == VK_HOME) combo_active_ = 0;
                if (!searchable && in_.vk == VK_END) combo_active_ = count - 1;
                if (in_.vk == VK_PRIOR) combo_active_ = (std::max)(0, combo_active_ - 8);
                if (in_.vk == VK_NEXT) combo_active_ = (std::min)(count - 1, combo_active_ + 8);
                if (in_.vk == VK_UP || in_.vk == VK_DOWN || in_.vk == VK_HOME
                    || in_.vk == VK_END || in_.vk == VK_PRIOR || in_.vk == VK_NEXT)
                    combo_follow_active_ = true;
                if (in_.vk == VK_RETURN || in_.vk == VK_TAB) {
                    queue_combo_pick(key, items, keys, visible[(size_t)combo_active_], combo_pass_, true);
                    close_combo();
                    open = false;
                }
            }
            if (in_.vk == VK_ESCAPE) {
                close_combo();
                if (searchable) combo_edit_[key] = util::wide_to_utf8(selected_txt);
                open = false;
            }
            if (open) {
                combo_pop_.key = key;
                combo_pop_.box = r;
                combo_pop_.box_hit = visible_box;
                combo_pop_.items = items;
                combo_pop_.keyed = keys != nullptr;
                combo_pop_.keys = keys ? *keys : std::vector<std::string>{};
                combo_pop_.visible = std::move(visible);
                combo_pop_.cur = display_cur;
                combo_pop_.pass = combo_pass_;
                combo_pop_.live = true;
            }
        }
        return picked;
    }

    // 只绘制，输入已在 begin() 用上一帧真正绘出的几何处理。
    void flush_combo_popup() {
        if (!combo_pop_.live || combo_pop_.key != combo_open_) return;
        combo_pop_.live = false;
        ComboPopup shown;
        shown.pop = std::move(combo_pop_);
        const ComboPop& pop = shown.pop;
        const RECT& b = pop.box;
        int n = (int)pop.visible.size();
        int shown_rows = (std::max)(1, n);
        int avail_below = clip_.bottom - (b.bottom + 2) - 4;
        int avail_above = (b.top - 2) - clip_.top - 4;
        bool flip_up = avail_below < (std::min)(shown_rows, 4) * combo_row_h_ && avail_above > avail_below;
        int avail_h = flip_up ? avail_above : avail_below;
        int max_vis = n == 0 ? 1 : (std::min)(n, (std::max)(1, (std::min)(avail_h / combo_row_h_, 9)));
        int pop_h = max_vis * combo_row_h_;
        shown.max_scroll = (std::max)(0, n - max_vis);
        // 长中文选项（SRC 副本/队伍等）超出锚点时，弹出列表向左或向右扩展，
        // 让选项文字完整可读；锚点本身宽度保持不变。
        int base_w = (int)(b.right - b.left);
        int cap_w = (std::max)(base_w, (std::min)(560, (int)(clip_.right - clip_.left) - 8));
        int need_w = base_w;
        for (int i = 0; i < n; ++i) {
            int tw = text_size(pop.items[(size_t)pop.visible[(size_t)i]], font).cx
                   + 20 + (shown.max_scroll > 0 ? 8 : 0);
            if (tw > need_w) need_w = tw;
        }
        int list_w = (std::min)(cap_w, need_w);
        int list_left = b.left;
        if (list_left + list_w > clip_.right - 4) list_left = clip_.right - 4 - list_w;
        if (list_left < clip_.left + 4) list_left = clip_.left + 4;
        int list_right = list_left + list_w;
        RECT list = flip_up
            ? RECT{ list_left, b.top - 2 - pop_h, list_right, b.top - 2 }
            : RECT{ list_left, b.bottom + 2, list_right, b.bottom + 2 + pop_h };
        IntersectRect(&shown.list_hit, &list, &clip_);
        if (IsRectEmpty(&shown.list_hit)) return;

        shown.list_top = list.top;
        if (combo_follow_active_ && combo_active_ >= 0) {
            if (combo_active_ < combo_scroll_) combo_scroll_ = combo_active_;
            if (combo_active_ >= combo_scroll_ + max_vis)
                combo_scroll_ = combo_active_ - max_vis + 1;
        }
        combo_follow_active_ = false;
        combo_scroll_ = std::clamp(combo_scroll_, 0, shown.max_scroll);
        shown.scroll = combo_scroll_;
        if (shown.max_scroll > 0) {
            shown.thumb_h = (std::max)(16, pop_h * max_vis / n);
            shown.track_h = pop_h - shown.thumb_h;
            shown.thumb_top = list.top + shown.track_h * shown.scroll / shown.max_scroll;
            RECT scroll{ list.right - 8, list.top, list.right, list.bottom };
            RECT thumb{ list.right - 5, shown.thumb_top + 2, list.right - 2, shown.thumb_top + shown.thumb_h - 2 };
            IntersectRect(&shown.scroll_hit, &scroll, &shown.list_hit);
            IntersectRect(&shown.thumb_hit, &thumb, &shown.list_hit);
        }

        fill(list, theme.card_bg);
        round_rect(list, CLR_INVALID, theme.border, 4);
        if (n == 0) {
            RECT tr{ list.left + 8, list.top, list.right - 8, list.bottom };
            text_clipped(tr, L"\u65e0\u5339\u914d\u9879", theme.faint, font);
        }
        for (int k = 0; k < max_vis && n > 0; ++k) {
            int pos = shown.scroll + k;
            int i = pop.visible[(size_t)pos];
            RECT ir{ list.left + 1, list.top + k * combo_row_h_,
                     list.right - 1, list.top + (k + 1) * combo_row_h_ };
            RECT hit{};
            RECT row_hit = ir;
            if (shown.max_scroll > 0) row_hit.right = list.right - 8;
            IntersectRect(&hit, &row_hit, &shown.list_hit);
            shown.rows.push_back({ hit, i });
            if (PtInRect(&hit, in_.mouse)) {
                push_clip(ir);
                fill(ir, theme.item_hover);
                pop_clip();
            }
            RECT tr{ ir.left + 8, ir.top, ir.right - 8, ir.bottom };
            push_clip(tr);
            text_clipped(tr, pop.items[(size_t)i], i == pop.cur || pos == combo_active_ ? theme.accent_text : theme.text, font);
            pop_clip();
        }
        if (shown.max_scroll > 0) {
            int ty = shown.thumb_top;
            round_rect({ list.right - 5, ty + 2, list.right - 2, ty + shown.thumb_h - 2 },
                       RGB(0xA0, 0xA4, 0xAE), CLR_INVALID, 1);
        }
        combo_drawn_ = std::move(shown);
    }

    // 官方样式滚动条（HandyControl ScrollBarBaseStyle）：
    //   溢出时常驻浅色细滑块提示可滚动，鼠标进入滚动区或右缘时加深并显示轨道。
    void draw_scrollbar() {
        if (!scroll_y_) return;
        if (scroll_rect_.right <= scroll_rect_.left) return;
        int content_h = scroll_content_h_;
        int view_h = scroll_rect_.bottom - scroll_rect_.top;
        int max_scroll = content_h - view_h;
        if (max_scroll <= 0) return;
        int thumb_h = view_h * view_h / content_h;
        if (thumb_h < 24) thumb_h = 24;
        if (thumb_h > view_h) thumb_h = view_h;
        int track_h = view_h - thumb_h;
        float frac = *scroll_y_ / (float)max_scroll;
        int ty = scroll_rect_.top + (int)(track_h * frac);
        const int thumb_w = 5;
        int tx = scroll_rect_.right - (thumb_w + 2);   // 右缘留 2px，条宽 5px，更好辨认

        // 拖拽热区只覆盖滚动条槽本身，避免盖住左侧控件/行选择
        RECT thumb_hit{ tx - 1, ty, scroll_rect_.right, ty + thumb_h };
        if (in_.pressed && hovered(thumb_hit)) {
            scroll_drag_ = scroll_y_;
            scroll_drag_off_ = in_.mouse.y - ty;
        }
        if (scroll_drag_ == scroll_y_ && in_.down && track_h > 0) {
            float pos = (float)(in_.mouse.y - scroll_drag_off_ - scroll_rect_.top);
            float ns = pos / (float)track_h * (float)max_scroll;
            if (ns < 0.0f) ns = 0.0f;
            if (ns > (float)max_scroll) ns = (float)max_scroll;
            *scroll_y_ = ns;
            frac = *scroll_y_ / (float)max_scroll;
            ty = scroll_rect_.top + (int)(track_h * frac);
        }

        bool edge_hov = (scroll_drag_ == scroll_y_)
                     || (in_.mouse.x >= scroll_rect_.right - 14
                         && in_.mouse.x <= scroll_rect_.right
                         && in_.mouse.y >= scroll_rect_.top
                         && in_.mouse.y <= scroll_rect_.bottom);
        bool area_hov = PtInRect(&scroll_rect_, in_.mouse);
        if (edge_hov) {
            fill({ tx, scroll_rect_.top, tx + thumb_w, scroll_rect_.bottom }, theme.scroll_track);
        }
        COLORREF thumb_c = edge_hov ? theme.scroll_thumb_edge
                         : (area_hov ? theme.scroll_thumb_hov : theme.scroll_thumb);
        round_rect({ tx, ty, tx + thumb_w, ty + thumb_h }, thumb_c, CLR_INVALID, 2);
    }


    // 行是否完整落在当前滚动裁剪区内。
    // 列表页原来用「面板底」做 break 阈值，而裁剪区底比面板底高 10px，
    // 导致最后一个可见行（含按钮与文字）被裁掉一半。这里统一按裁剪区判断。
    bool row_fully_visible(int y, int row_h) const {
        if (clip_.bottom <= clip_.top) return false;
        return y >= clip_.top && (y + row_h) <= clip_.bottom;
    }

    // ------------------------------------------------------------ 控件
    // 分组标题（对应 MAA 设置区的 GroupBox / 分隔小标题）
    void group_title(int x, int y, const std::wstring& label) {
        text(x, y, label, theme.dim, font_small);
    }
    void divider(RECT r) {
        fill({ r.left, r.top, r.right, r.top + 1 }, theme.border);
    }

    // style: 0 normal, 1 primary, 2 danger, 3 warn
    bool button(const char* id, RECT r, const std::wstring& label_text, int style = 0,
                bool enabled = true) {
        bool hov = hovered(r) && enabled;
        bool click = false;
        if (hov && in_.pressed) {
            active_ = id;
            focus_.clear();
        }
        if (hov && active_ == id && in_.released) click = true;

        // 官方 MaaButtonDefaultStyle：Background=RegionBrushOpacity25(约#FBFBFB)、
        // Foreground=PrimaryTextBrush、基于 ButtonBaseStyle(高28/圆角4/内边距(10,5))
        COLORREF fill = theme.card_bg, border = theme.border, txt = theme.text;
        if (style == 1) { fill = theme.primary; border = theme.primary; txt = RGB(255, 255, 255); }
        else if (style == 2) { fill = theme.danger_bg; border = theme.err; txt = theme.err; }
        else if (style == 3) { fill = theme.warn_bg; border = theme.warn; txt = theme.warn_text; }
        if (!enabled) { fill = theme.disabled_bg; border = theme.disabled_border; txt = theme.disabled_text; }
        else if (hov) { fill = (style == 1) ? theme.primary_dark : theme.hover; }

        round_rect(r, fill, active_ == id && hov ? theme.primary : border, 4);
        // 标签自适应 + 裁进按钮自身矩形：
        // 原来直接按按钮宽度居中绘制，标签比按钮宽时既会溢出到相邻控件上，
        // 又会被外层裁剪区（滚动区/面板）拦腰截断 —— 即"按钮文本被剪裁"。
        int bw = r.right - r.left;
        int bh = r.bottom - r.top;
        int pad = bw >= 48 ? 6 : (bw >= 24 ? 3 : 1);
        int avail = bw - pad * 2;
        HFONT f;               // fit_label 无条件写满两个出参，故无需初值
        std::wstring lbl;
        fit_label(label_text, avail, f, lbl);
        SIZE sz = text_size(lbl, f);
        int tx = r.left + (bw - sz.cx) / 2;
        int ty = r.top + (bh - sz.cy) / 2;
        push_clip(r);                      // 标签绝不允许画出按钮边界
        text(tx, ty, lbl, txt, f);
        pop_clip();
        return click;
    }

    // 横向选项条（单选，返回点击索引，未点击 -1）已在下方 option_strip

    // 官方 hc:ButtonGroup：整组只有一条外框（CornerRadius=4，仅首尾两端圆角），
    // 相邻按钮之间是 1px 分隔线，而不是各自一个圆角矩形。
    // widths[i] <= 0 表示均分剩余宽度；cells 非空时回填每格矩形。
    // 返回被点击的格下标，未点击返回 -1。
    int button_group(const char* id, RECT r, const std::vector<std::wstring>& labels,
                     const std::vector<int>& widths, int style = 0,
                     std::vector<RECT>* cells = nullptr, bool enabled = true) {
        int n = (int)labels.size();
        if (n <= 0) return -1;
        std::vector<RECT> cs(n);
        int fixed = 0, flex = 0;
        for (int i = 0; i < n; ++i) {
            int w = i < (int)widths.size() ? widths[i] : 0;
            if (w > 0) { fixed += w; } else { ++flex; }
        }
        int total = r.right - r.left;
        int each = flex > 0 ? (std::max)(1, (total - fixed) / flex) : 0;
        int x = r.left;
        for (int i = 0; i < n; ++i) {
            int w = (i < (int)widths.size() && widths[i] > 0) ? widths[i] : each;
            cs[i] = { x, r.top, x + w, r.bottom };
            x += w;
        }
        if (cells) *cells = cs;

        COLORREF base_fill = style == 1 ? theme.primary : theme.card_bg;
        COLORREF hov_fill = style == 1 ? theme.primary_dark : theme.hover;
        COLORREF txt_c = style == 1 ? RGB(255, 255, 255) : theme.text;
        COLORREF border_c = theme.border;
        if (!enabled) {
            base_fill = theme.disabled_bg;
            hov_fill = theme.disabled_bg;
            txt_c = theme.disabled_text;
            border_c = theme.disabled_border;
        }

        // 外框先画（含底色），再叠 hover 底色，最后分隔线与文字
        round_rect(r, base_fill, border_c, 4);

        int clicked = -1;
        for (int i = 0; i < n; ++i) {
            bool hov = enabled && hovered(cs[i]);
            std::string iid = std::string(id) + "#" + std::to_string(i);
            if (hov && in_.pressed) active_ = iid;
            if (hov && active_ == iid && in_.released) clicked = i;
            if (!hov) continue;
            push_clip(r);                       // hover 底色绝不越出整组外框
            fill(cs[i], hov_fill);
            pop_clip();
        }
        for (int i = 1; i < n; ++i)
            fill({ cs[i].left, r.top + 1, cs[i].left + 1, r.bottom - 1 }, border_c);
        for (int i = 0; i < n; ++i) {
            push_clip(cs[i]);
            // 与 option_strip 一致：文字在格内居中，贴左会和 1px 分隔线粘在一起
            int avail = (cs[i].right - cs[i].left) - 4;
            std::wstring lbl = ellipsize(labels[i], avail, font);
            SIZE sz = text_size(lbl, font);
            text(cs[i].left + ((cs[i].right - cs[i].left) - sz.cx) / 2,
                 cs[i].top + ((cs[i].bottom - cs[i].top) - sz.cy) / 2,
                 lbl, txt_c, font);
            pop_clip();
        }
        return clicked;
    }

    // 官方 hc:NumericUpDown：一个圆角框，右端上下箭头在框内（不是 -/+ 两个按钮）。
    // 标签为空时文本顶满左边界，窄格（面板右列 ~110px）也能正常显示。
    void number_input(const char* id, RECT r, const std::wstring& label,
                      int& value, int step = 1, int min_v = 0, int max_v = 9999,
                      bool enabled = true) {
        enabled = enabled && !control_disabled(id);
        int lw = 0;
        if (!label.empty()) {
            lw = text_size(label, font).cx + 8;
            if (lw > 150) lw = 150;
            text(r.left, r.top + (r.bottom - r.top - 17) / 2, label,
                 enabled ? theme.text : theme.disabled_text, font);
        }
        const int spin = 16;
        bool narrow = (r.right - r.left) < 60;
        RECT box{ r.left + lw, r.top, r.right, r.bottom };
        // r32：数字框保留「用户正在编辑的原始文本」。原来每帧都从 value 重新生成
        // 字符串，于是 "999" 想改成 "1" 只能往后追加（9991→夹到上限）；退格删空时
        // stoi 抛异常又把旧 value 保留回去——数值输入框实际上改不动。
        std::string& edit = num_edit_[id];
        if (!enabled || focus_ != id) edit = std::to_string(value);   // 未聚焦 = 始终以真实值为准
        text_input(id, box, edit, nullptr, lw == 0 ? 1 : 0, false, true, 4, enabled);
        if (enabled) {
            int raw = value;
            bool parsed = false;
            if (!edit.empty()) {
                try { raw = std::stoi(edit); parsed = true; } catch (...) {}
            }
            int nv = raw;
            if (nv < min_v) nv = min_v;
            if (nv > max_v) nv = max_v;
            // 超范围夹取后立刻回填显示，避免"显示的数和生效的数"脱节
            if (parsed && nv != raw) edit = std::to_string(nv);
            value = nv;
        }
        if (narrow) return;
        int mid = (r.top + r.bottom) / 2;
        RECT up{ r.right - spin, r.top + 1, r.right - 1, mid };
        RECT dn{ r.right - spin, mid, r.right - 1, r.bottom - 1 };
        bool hup = enabled && hovered(up), hdn = enabled && hovered(dn);
        // 官方样式：右端只有一个菱形（上下箭头共用轮廓），无分隔线、无 hover 底色
        icon_diamond({ r.right - spin, r.top, r.right - 2, r.bottom },
                     !enabled ? theme.disabled_text : ((hup || hdn) ? theme.primary : theme.dim));
        if (hup && in_.pressed) {
            value = (value + step > max_v) ? max_v : value + step;
            edit = std::to_string(value);   // 箭头改的是真实值，编辑缓冲同步刷新
        }
        if (hdn && in_.pressed) {
            value = (value - step < min_v) ? min_v : value - step;
            edit = std::to_string(value);
        }
    }

    // 提示行（对应 MAA 的 Tip 文本，三级文字色）
    void tip_line(int x, int y, int right, const std::wstring& text) {
        text_clipped({ x, y, right, y + 16 }, text, theme.faint, font_small);
    }

    // 三态复选框（对应 MAA 官方语义）：
    //   左键 = 开/关切换；右键 = 切换「仅生效一次」（该次运行有效，不写入配置）
    // wrap：窄矩形下是否折行。任务列表行 hover 时右侧要让出工具按钮，
    //       此时传 false 走「单行 + 省略号」，避免折行溢出到下一行。
    bool checkbox3(const char* id, RECT r, const std::wstring& label, CheckState& st,
                   int* label_lines = nullptr, bool wrap = true, bool enabled = true,
                   HFONT use_font = nullptr) {
        HFONT f = use_font ? use_font : font;
        const int gap = use_font ? 4 : 8;
        enabled = enabled && !control_disabled(id);
        bool hov = enabled && hovered(r);
        if (hov && in_.pressed) {
            active_ = id;
            focus_.clear();
        }
        bool changed = false;
        if (hov && active_ == id && in_.released) {
            st = (st == CheckState::On) ? CheckState::Off : CheckState::On;
            changed = true;
        }
        if (hov && in_.rpressed) r_active_ = id;
        if (hov && r_active_ == id && in_.rreleased) {
            st = (st == CheckState::Once) ? CheckState::Off : CheckState::Once;
            changed = true;
        }
        // 方框与文字在传入矩形内垂直居中（官方 VerticalContentAlignment=Center）
        int box = 16;
        int vpad = ((r.bottom - r.top) - box) / 2;
        if (vpad < 0) vpad = 0;
        RECT br{ r.left, r.top + vpad, r.left + box, r.top + vpad + box };
        // HandyControl CheckBoxBaseStyle：
        //   未选中 = 浅底 + 方框描边；选中 = DarkPrimaryBrush 实底 + 白勾；
        //   IsChecked=null（右键「仅一次」）= 框内主色圆角方块（Margin 2、Radius 2），
        //   文字保持正常颜色（只有中间态标记不同）。
        COLORREF fill_c = theme.checkbox_bg, line_c = theme.checkbox_border;
        COLORREF label_c = theme.text;
        COLORREF check_c = RGB(255, 255, 255);
        COLORREF mark_c = theme.primary;
        if (!enabled) {
            // 先定禁用配色再画：原顺序把 fill/line 的覆盖写在 round_rect 之后，禁用了也显示成可用态
            fill_c = theme.disabled_bg;
            line_c = theme.disabled_border;
            label_c = theme.disabled_text;
            check_c = theme.disabled_text;
            mark_c = RGB((GetRValue(theme.primary) * 2 + GetRValue(fill_c) * 3) / 5,
                         (GetGValue(theme.primary) * 2 + GetGValue(fill_c) * 3) / 5,
                         (GetBValue(theme.primary) * 2 + GetBValue(fill_c) * 3) / 5);
        } else if (st == CheckState::On) {
            fill_c = theme.primary;
            line_c = theme.primary;
        }
        round_rect(br, fill_c, line_c, 3);
        if (st == CheckState::On) {
            HPEN p = CreatePen(PS_SOLID, 2, check_c);
            HGDIOBJ old = SelectObject(dc_, p);
            MoveToEx(dc_, br.left + 3, br.top + 8, nullptr);
            LineTo(dc_, br.left + 6, br.top + 12);
            LineTo(dc_, br.left + 13, br.top + 4);
            SelectObject(dc_, old);
            DeleteObject(p);
        } else if (st == CheckState::Once) {
            RECT mark{ br.left + 2, br.top + 2, br.right - 2, br.bottom - 2 };
            round_rect(mark, mark_c, CLR_INVALID, 2);
        }
        // 官方 CheckBox 文字 TextWrapping=Wrap：窄列下长标签换行显示，不被裁切
        int tx = r.left + box + gap;
        int avail = r.right - tx;
        SIZE full = text_size(label, f);
        int tpad = ((r.bottom - r.top) - text_size(L"Ag", f).cy) / 2;
        if (tpad < 0) tpad = 0;
        int lines = 1;
        if (full.cx <= avail) {
            text(tx, r.top + tpad, label, label_c, f);
        } else if (!wrap) {
            // 单行 + 省略号（任务列表 hover 出工具按钮时用，绝不折行）
            text(tx, r.top + tpad, ellipsize(label, avail, f), label_c, f);
        } else {
            // 按可用宽度逐字换行（最多两行）
            std::wstring line1, line2;
            int used = 0;
            for (wchar_t ch : label) {
                int cw = text_size(std::wstring(1, ch), f).cx;
                if (used + cw > avail) { line2 += ch; }
                else { line1 += ch; used += cw; }
                if (line2.size() > 26) { line2.resize(26); line2 += L"…"; break; }
            }
            text(tx, r.top + tpad - 2, line1, label_c, f);
            if (!line2.empty()) {
                text(tx, r.top + tpad + 16, line2, label_c, f);
                lines = 2;
            }
        }
        if (label_lines) *label_lines = lines;
        return changed;
    }


    void text_input(const char* id, RECT r, std::string& value, const wchar_t* hint = nullptr,
                    int align = 0, bool password = false, bool border = true, int right_pad = 4,
                    bool enabled = true) {
        enabled = enabled && !control_disabled(id);
        auto prev_utf8 = [](const std::string& s, size_t pos) {
            if (pos == 0) return size_t(0);
            --pos;
            while (pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80) --pos;
            return pos;
        };
        auto next_utf8 = [](const std::string& s, size_t pos) {
            if (pos >= s.size()) return s.size();
            ++pos;
            while (pos < s.size() && ((unsigned char)s[pos] & 0xC0) == 0x80) ++pos;
            return pos;
        };
        auto clamp_pos = [](const std::string& s, size_t pos) {
            if (pos >= s.size()) return s.size();
            while (pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80) --pos;
            return pos;
        };
        TextEdit& edit = text_edit_[id];
        if (edit.value != value) {
            edit.value = value;
            edit.anchor = edit.caret = value.size();
            edit.scroll = 0;
        }

        bool hov = enabled && hovered(r);
        if (hov && in_.pressed) {
            active_ = id;
            focus_ = id;
            std::wstring w = widen(edit.value);
            int used = 0;
            size_t pos = 0;
            while (pos < edit.value.size()) {
                size_t next = next_utf8(edit.value, pos);
                int width = text_size(widen(edit.value.substr(pos, next - pos)), font).cx;
                if (in_.mouse.x < r.left + 7 + used + width / 2) break;
                used += width;
                pos = next;
            }
            edit.caret = pos;
            edit.anchor = pos;
            edit.scroll = 0;
            edit.dragging = true;
            (void)w;
        }
        bool focused = enabled && focus_ == id;
        if (!enabled && focus_ == id) focus_.clear();
        if (focused && in_.pressed && !hov) {
            focus_.clear();
            focused = false;
        }
        if (focused && edit.dragging && in_.down) {
            std::wstring w = widen(edit.value);
            int used = 0;
            size_t pos = 0;
            while (pos < edit.value.size()) {
                size_t next = next_utf8(edit.value, pos);
                int width = text_size(widen(edit.value.substr(pos, next - pos)), font).cx;
                if (in_.mouse.x < r.left + 7 + used + width / 2) break;
                used += width;
                pos = next;
            }
            edit.caret = pos;
            (void)w;
        }
        if (!in_.down) edit.dragging = false;

        if (focused) {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            size_t sel_a = (std::min)(edit.anchor, edit.caret);
            size_t sel_b = (std::max)(edit.anchor, edit.caret);
            bool has_selection = sel_a != sel_b;
            auto replace_selection = [&](const std::string& inserted) {
                edit.value.replace(sel_a, sel_b - sel_a, inserted);
                edit.caret = sel_a + inserted.size();
                edit.anchor = edit.caret;
            };
            auto copy_text = [&](const std::string& text) {
                if (OpenClipboard(hwnd_)) {
                    EmptyClipboard();
                    std::wstring w = util::utf8_to_wide(text);
                    size_t bytes = (w.size() + 1) * sizeof(wchar_t);
                    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes);
                    if (hg) {
                        void* dst = GlobalLock(hg);
                        if (dst) {
                            memcpy(dst, w.c_str(), bytes);
                            GlobalUnlock(hg);
                        }
                        if (!SetClipboardData(CF_UNICODETEXT, hg)) GlobalFree(hg);
                    }
                    CloseClipboard();
                }
            };
            auto move_caret = [&](size_t pos) {
                pos = clamp_pos(edit.value, pos);
                edit.caret = pos;
                if (!shift) edit.anchor = pos;
            };

            if (ctrl && in_.vk == 'A') {
                edit.anchor = 0;
                edit.caret = edit.value.size();
            } else if (ctrl && in_.vk == 'C' && !password) {
                copy_text(has_selection ? edit.value.substr(sel_a, sel_b - sel_a) : edit.value);
            } else if (ctrl && in_.vk == 'X' && !password && has_selection) {
                copy_text(edit.value.substr(sel_a, sel_b - sel_a));
                replace_selection("");
            } else if (ctrl && in_.vk == 'V') {
                if (OpenClipboard(hwnd_)) {
                    HANDLE h = GetClipboardData(CF_UNICODETEXT);
                    if (h) {
                        const wchar_t* p = (const wchar_t*)GlobalLock(h);
                        if (p) {
                            std::wstring clip(p);
                            GlobalUnlock(h);
                            std::string clean;
                            clean.reserve(clip.size());
                            for (wchar_t ch : clip) {
                                if (ch != L'\r' && ch != L'\n') clean += util::wide_to_utf8(std::wstring(1, ch));
                            }
                            replace_selection(clean);
                        }
                    }
                    CloseClipboard();
                }
            } else if (in_.vk == VK_LEFT) {
                move_caret(prev_utf8(edit.value, edit.caret));
            } else if (in_.vk == VK_RIGHT) {
                move_caret(next_utf8(edit.value, edit.caret));
            } else if (in_.vk == VK_HOME) {
                move_caret(0);
            } else if (in_.vk == VK_END) {
                move_caret(edit.value.size());
            } else if (in_.vk == VK_DELETE) {
                if (has_selection) replace_selection("");
                else if (edit.caret < edit.value.size()) {
                    size_t next = next_utf8(edit.value, edit.caret);
                    edit.value.erase(edit.caret, next - edit.caret);
                }
            } else if (in_.vk == VK_BACK) {
                if (has_selection) replace_selection("");
                else if (edit.caret > 0) {
                    size_t prev = prev_utf8(edit.value, edit.caret);
                    edit.value.erase(prev, edit.caret - prev);
                    edit.caret = prev;
                    edit.anchor = prev;
                }
            }
            for (size_t i = 0; i < in_.char_inputs.size(); ++i) {
                wchar_t ch = in_.char_inputs[i];
                if (ch == L'\b') {
                    if (in_.vk != VK_BACK) {
                        if (has_selection) replace_selection("");
                        else if (edit.caret > 0) {
                            size_t prev = prev_utf8(edit.value, edit.caret);
                            edit.value.erase(prev, edit.caret - prev);
                            edit.caret = prev;
                            edit.anchor = prev;
                        }
                    }
                    has_selection = false;
                    sel_a = sel_b = edit.caret;
                } else if (ch >= 32 || ch == L'\t') {
                    std::wstring unit(1, ch);
                    if (ch >= 0xD800 && ch <= 0xDBFF && i + 1 < in_.char_inputs.size()) {
                        wchar_t lo = in_.char_inputs[i + 1];
                        if (lo >= 0xDC00 && lo <= 0xDFFF) {
                            unit.push_back(lo);
                            ++i;
                        }
                    }
                    replace_selection(util::wide_to_utf8(unit));
                    has_selection = false;
                    sel_a = sel_b = edit.caret;
                }
            }
            if (in_.vk == VK_RETURN || in_.vk == VK_ESCAPE) {
                focus_.clear();
                edit.anchor = edit.caret;
            }
            value = edit.value;
        }

        if (border) {
            round_rect(r, enabled ? theme.card_bg : theme.disabled_bg,
                       !enabled ? theme.disabled_border : (focused ? theme.primary : theme.border), 4);
        }
        std::wstring w = widen(edit.value);
        std::wstring disp = password ? std::wstring(w.size(), L'\u2022') : w;
        int ty = r.top + ((r.bottom - r.top) - text_size(L"Ag", font).cy) / 2;
        RECT tr{ r.left + 4, r.top + 1, r.right - right_pad, r.bottom - 1 };
        int maxw = r.right - r.left - 10 - right_pad;
        auto width_to = [&](size_t pos) {
            pos = clamp_pos(edit.value, pos);
            return text_size(widen(edit.value.substr(0, pos)), font).cx;
        };
        int caret_w = width_to(edit.caret);
        if (focused && align == 0) {
            if (caret_w - edit.scroll > maxw) edit.scroll = caret_w - maxw + 8;
            if (caret_w - edit.scroll < 0) edit.scroll = (std::max)(0, caret_w - 8);
        }
        SIZE sz = text_size(disp, font);
        int x = align == 1 ? (r.left + r.right - sz.cx) / 2 : r.left + 7 - edit.scroll;
        push_clip(tr);
        if (disp.empty() && hint) {
            if (align == 1) {
                SIZE hs = text_size(hint, font);
                text((r.left + r.right - hs.cx) / 2, ty, hint, theme.faint, font);
            } else {
                text(r.left + 8, ty, hint, theme.faint, font);
            }
        } else {
            if (focused && edit.anchor != edit.caret && !password) {
                size_t sel_a = (std::min)(edit.anchor, edit.caret);
                size_t sel_b = (std::max)(edit.anchor, edit.caret);
                int x1 = x + width_to(sel_a);
                int x2 = x + width_to(sel_b);
                fill({ x1, r.top + 4, x2, r.bottom - 4 }, theme.primary_light);
            }
            text(x, ty, disp, enabled ? theme.text : theme.disabled_text, font);
            if (focused && (GetTickCount() / 530) % 2 == 0) {
                int cx = (std::min)(x + caret_w + 1, (int)r.right - right_pad - 3);
                HPEN p = CreatePen(PS_SOLID, 1, theme.text);
                HGDIOBJ old = SelectObject(dc_, p);
                MoveToEx(dc_, cx, r.top + 6, nullptr);
                LineTo(dc_, cx, r.bottom - 6);
                SelectObject(dc_, old);
                DeleteObject(p);
            }
        }
        pop_clip();
    }

    std::vector<std::pair<size_t, size_t>> ta_wrap(const std::string& val, int maxw) {
        std::vector<std::pair<size_t, size_t>> lines;
        size_t start = 0, pos = 0;
        int used = 0;
        while (pos < val.size()) {
            if (val[pos] == '\n') {
                lines.push_back({ start, pos });
                ++pos;
                start = pos;
                used = 0;
                continue;
            }
            if (val[pos] == '\r') { ++pos; continue; }
            size_t next = pos + 1;
            while (next < val.size() && ((unsigned char)val[next] & 0xC0) == 0x80) ++next;
            int cw = text_size(widen(val.substr(pos, next - pos)), font).cx;
            if (used + cw > maxw && pos > start) {
                lines.push_back({ start, pos });
                used = 0;
                if (val[pos] == '\n') {
                    ++pos;
                    start = pos;
                    continue;
                }
                if (val[pos] == '\r') {
                    ++pos;
                    if (pos < val.size() && val[pos] == '\n') ++pos;
                    start = pos;
                    continue;
                }
                start = pos;
            }
            used += cw;
            pos = next;
        }
        lines.push_back({ start, val.size() });
        return lines;
    }

    int textarea_height(const std::string& value, int width, int min_h = 56, int max_h = 116) {
        auto lines = ta_wrap(value, (std::max)(20, width - 12));
        int line_h = text_size(L"Ag", font).cy + 4;
        int h = (int)lines.size() * line_h + 12;
        if (h < min_h) h = min_h;
        if (h > max_h) h = max_h;
        return h;
    }

    int ta_line_of(const std::vector<std::pair<size_t, size_t>>& lines, size_t pos) {
        for (size_t i = 0; i < lines.size(); ++i) {
            if (pos >= lines[i].first && pos <= lines[i].second) return (int)i;
        }
        return (int)lines.size() - 1;
    }

    int ta_width_to(const std::string& val, size_t a, size_t b) {
        int w = 0;
        size_t pos = a;
        while (pos < b && pos < val.size()) {
            if (val[pos] == '\r') { ++pos; continue; }
            size_t next = pos + 1;
            while (next < val.size() && ((unsigned char)val[next] & 0xC0) == 0x80) ++next;
            if (next > b) break;
            w += text_size(widen(val.substr(pos, next - pos)), font).cx;
            pos = next;
        }
        return w;
    }

    size_t ta_pos_at(const std::pair<size_t, size_t>& ln, const std::string& val, int xrel) {
        int x = 0;
        size_t pos = ln.first;
        while (pos < ln.second) {
            if (val[pos] == '\r') { ++pos; continue; }
            size_t next = pos + 1;
            while (next < val.size() && ((unsigned char)val[next] & 0xC0) == 0x80) ++next;
            int cw = text_size(widen(val.substr(pos, next - pos)), font).cx;
            if (xrel < x + cw / 2) break;
            x += cw;
            pos = next;
        }
        return pos;
    }

    void textarea(const char* id, RECT r, std::string& value, const wchar_t* hint = nullptr) {
        const int pad_x = 6, pad_y = 5, line_gap = 4;
        const int maxw = (std::max)(20, (int)(r.right - r.left) - pad_x * 2);
        const int line_h = text_size(L"Ag", font).cy + line_gap;
        const int vis_lines = (std::max)(1, (int)(r.bottom - r.top - pad_y * 2) / line_h);
        auto prev_utf8 = [](const std::string& s, size_t pos) {
            if (pos == 0) return size_t(0);
            --pos;
            while (pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80) --pos;
            return pos;
        };
        auto next_utf8 = [](const std::string& s, size_t pos) {
            if (pos >= s.size()) return s.size();
            ++pos;
            while (pos < s.size() && ((unsigned char)s[pos] & 0xC0) == 0x80) ++pos;
            return pos;
        };
        TextEdit& edit = text_edit_[id];
        if (edit.value != value) {
            edit.value = value;
            edit.anchor = edit.caret = value.size();
            edit.scroll = 0;
            edit.line_hint = -1;
        }
        auto lines = ta_wrap(edit.value, maxw);
        auto hit_pos = [&](int mx, int my) {
            int li = (int)((my - (r.top + pad_y)) / line_h);
            if (li < 0) li = 0;
            if (li >= (int)lines.size()) li = (int)lines.size() - 1;
            return std::pair<int, size_t>{ li, ta_pos_at(lines[(size_t)li], edit.value, mx - (r.left + pad_x)) };
        };
        auto resolve_line = [&]() {
            int li = edit.line_hint;
            if (li < 0 || li >= (int)lines.size() ||
                edit.caret < lines[(size_t)li].first || edit.caret > lines[(size_t)li].second) {
                li = ta_line_of(lines, edit.caret);
            }
            return li;
        };

        bool hov = hovered(r);
        if (hov && in_.pressed) {
            active_ = id;
            focus_ = id;
            auto hp = hit_pos(in_.mouse.x, in_.mouse.y);
            edit.caret = hp.second;
            edit.line_hint = hp.first;
            edit.anchor = edit.caret;
            edit.dragging = true;
        }
        bool focused = focus_ == id;
        if (focused && in_.pressed && !hov) {
            focus_.clear();
            focused = false;
        }
        if (focused && edit.dragging && in_.down) {
            auto hp = hit_pos(in_.mouse.x, in_.mouse.y);
            edit.caret = hp.second;
            edit.line_hint = hp.first;
        }
        if (!in_.down) edit.dragging = false;

        if (focused) {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            size_t sel_a = (std::min)(edit.anchor, edit.caret);
            size_t sel_b = (std::max)(edit.anchor, edit.caret);
            bool has_selection = sel_a != sel_b;
            auto replace_selection = [&](const std::string& inserted) {
                edit.value.replace(sel_a, sel_b - sel_a, inserted);
                edit.caret = sel_a + inserted.size();
                edit.anchor = edit.caret;
            };
            auto copy_text = [&](const std::string& text) {
                if (OpenClipboard(hwnd_)) {
                    EmptyClipboard();
                    std::wstring w = util::utf8_to_wide(text);
                    size_t bytes = (w.size() + 1) * sizeof(wchar_t);
                    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes);
                    if (hg) {
                        void* dst = GlobalLock(hg);
                        if (dst) {
                            memcpy(dst, w.c_str(), bytes);
                            GlobalUnlock(hg);
                        }
                        if (!SetClipboardData(CF_UNICODETEXT, hg)) GlobalFree(hg);
                    }
                    CloseClipboard();
                }
            };
            auto move_caret = [&](size_t pos) {
                if (pos > edit.value.size()) pos = edit.value.size();
                while (pos > 0 && pos < edit.value.size() && ((unsigned char)edit.value[pos] & 0xC0) == 0x80) --pos;
                edit.caret = pos;
                if (!shift) edit.anchor = pos;
            };
            if (ctrl && in_.vk == 'A') {
                edit.anchor = 0;
                edit.caret = edit.value.size();
            } else if (ctrl && in_.vk == 'C') {
                copy_text(has_selection ? edit.value.substr(sel_a, sel_b - sel_a) : edit.value);
            } else if (ctrl && in_.vk == 'X' && has_selection) {
                copy_text(edit.value.substr(sel_a, sel_b - sel_a));
                replace_selection("");
            } else if (ctrl && in_.vk == 'V') {
                if (OpenClipboard(hwnd_)) {
                    HANDLE h = GetClipboardData(CF_UNICODETEXT);
                    if (h) {
                        const wchar_t* p = (const wchar_t*)GlobalLock(h);
                        if (p) {
                            std::wstring clip(p);
                            GlobalUnlock(h);
                            std::string clean;
                            for (wchar_t ch : clip) {
                                if (ch == L'\r') continue;
                                if (ch == L'\n') clean += '\n';
                                else if (ch >= 32 || ch == L'\t') clean += util::wide_to_utf8(std::wstring(1, ch));
                            }
                            replace_selection(clean);
                        }
                    }
                    CloseClipboard();
                }
            } else if (in_.vk == VK_LEFT) {
                move_caret(prev_utf8(edit.value, edit.caret));
            } else if (in_.vk == VK_RIGHT) {
                move_caret(next_utf8(edit.value, edit.caret));
            } else if (in_.vk == VK_UP || in_.vk == VK_DOWN) {
                lines = ta_wrap(edit.value, maxw);
                int li = resolve_line();
                int tl = li + (in_.vk == VK_UP ? -1 : 1);
                if (tl >= 0 && tl < (int)lines.size()) {
                    int xrel = ta_width_to(edit.value, lines[(size_t)li].first, edit.caret);
                    move_caret(ta_pos_at(lines[(size_t)tl], edit.value, xrel));
                    edit.line_hint = tl;
                }
            } else if (in_.vk == VK_HOME) {
                if (ctrl) move_caret(0);
                else {
                    lines = ta_wrap(edit.value, maxw);
                    int li = resolve_line();
                    move_caret(lines[(size_t)li].first);
                    edit.line_hint = li;
                }
            } else if (in_.vk == VK_END) {
                if (ctrl) move_caret(edit.value.size());
                else {
                    lines = ta_wrap(edit.value, maxw);
                    int li = resolve_line();
                    move_caret(lines[(size_t)li].second);
                    edit.line_hint = li;
                }
            } else if (in_.vk == VK_DELETE) {
                if (has_selection) replace_selection("");
                else if (edit.caret < edit.value.size()) {
                    size_t next = next_utf8(edit.value, edit.caret);
                    edit.value.erase(edit.caret, next - edit.caret);
                }
            } else if (in_.vk == VK_BACK) {
                if (has_selection) replace_selection("");
                else if (edit.caret > 0) {
                    size_t prev = prev_utf8(edit.value, edit.caret);
                    edit.value.erase(prev, edit.caret - prev);
                    edit.caret = prev;
                    edit.anchor = prev;
                }
            } else if (in_.vk == VK_RETURN) {
                replace_selection("\n");
                edit.line_hint = -1;
            }
            for (size_t i = 0; i < in_.char_inputs.size(); ++i) {
                wchar_t ch = in_.char_inputs[i];
                if (ch == L'\b') {
                    if (in_.vk != VK_BACK) {
                        if (has_selection) replace_selection("");
                        else if (edit.caret > 0) {
                            size_t prev = prev_utf8(edit.value, edit.caret);
                            edit.value.erase(prev, edit.caret - prev);
                            edit.caret = prev;
                            edit.anchor = prev;
                        }
                    }
                    has_selection = false;
                    sel_a = sel_b = edit.caret;
                } else if (ch == L'\n' || ch == L'\r') {
                    // Enter 由 VK_RETURN 统一插入换行，避免重复
                } else if (ch >= 32 || ch == L'\t') {
                    std::wstring unit(1, ch);
                    if (ch >= 0xD800 && ch <= 0xDBFF && i + 1 < in_.char_inputs.size()) {
                        wchar_t lo = in_.char_inputs[i + 1];
                        if (lo >= 0xDC00 && lo <= 0xDFFF) {
                            unit.push_back(lo);
                            ++i;
                        }
                    }
                    replace_selection(util::wide_to_utf8(unit));
                    edit.line_hint = -1;
                    has_selection = false;
                    sel_a = sel_b = edit.caret;
                }
            }
            if (in_.vk == VK_ESCAPE) {
                focus_.clear();
                edit.anchor = edit.caret;
            }
            value = edit.value;
        }

        if (focus_ == id) focused = true;
        round_rect(r, theme.card_bg, focused ? theme.primary : theme.border, 4);
        lines = ta_wrap(edit.value, maxw);
        int caret_line = resolve_line();
        int first_line = 0;
        if (focused && caret_line >= vis_lines) first_line = caret_line - vis_lines + 1;
        if (first_line > (int)lines.size() - vis_lines) first_line = (std::max)(0, (int)lines.size() - vis_lines);
        RECT inner{ r.left + 2, r.top + 2, r.right - 2, r.bottom - 2 };
        push_clip(inner);
        int ty = r.top + pad_y;
        if (edit.value.empty() && hint) {
            text(r.left + pad_x, ty, hint, theme.faint, font);
        }
        size_t sa = (std::min)(edit.anchor, edit.caret);
        size_t sb = (std::max)(edit.anchor, edit.caret);
        for (int i = first_line; i < (int)lines.size() && i < first_line + vis_lines; ++i) {
            const auto& ln = lines[(size_t)i];
            int ly = ty + (i - first_line) * line_h;
            if (focused && sb > sa && sa <= ln.second && sb >= ln.first && (ln.second > ln.first || sb > sa)) {
                size_t p1 = (std::max)(sa, ln.first);
                size_t p2 = (std::min)(sb, ln.second);
                int x1 = r.left + pad_x + ta_width_to(edit.value, ln.first, p1);
                int x2 = r.left + pad_x + ta_width_to(edit.value, ln.first, p2);
                if (sb > ln.second) x2 += 4;
                if (x2 > x1) fill({ x1, ly - 1, x2, ly + line_h - 3 }, theme.primary_light);
            }
            if (ln.second > ln.first) {
                std::wstring w = widen(edit.value.substr(ln.first, ln.second - ln.first));
                text(r.left + pad_x, ly, w, theme.text, font);
            }
            if (focused && i == caret_line && (GetTickCount() / 530) % 2 == 0) {
                int cx = r.left + pad_x + ta_width_to(edit.value, ln.first, edit.caret);
                HPEN p = CreatePen(PS_SOLID, 1, theme.text);
                HGDIOBJ old = SelectObject(dc_, p);
                MoveToEx(dc_, cx, ly, nullptr);
                LineTo(dc_, cx, ly + line_h - 4);
                SelectObject(dc_, old);
                DeleteObject(p);
            }
        }
        pop_clip();
    }

    // 横向选项条：返回点击的索引，未点击返回 -1
    // 官方 hc:ButtonGroup（RadioButton 组）：整组一条外框、相邻格共用 1px 分隔线，
    // 选中格 = 白底 + PrimaryBrush 描边 + 蓝字（不是蓝底白字）。
    // vertical=true 对应官方 Orientation="Vertical"（如「刷取数量/目标库存」）；
    // big=true 用正文字号，对应直接放 RadioButton 文本的场合。
    int option_strip(const char* id, RECT r, const std::vector<std::wstring>& opts, int cur,
                     bool vertical = false, bool big = false,
                     const std::vector<int>* disabled = nullptr) {
        int n = (int)opts.size();
        if (n <= 0) return -1;
        auto is_disabled = [&](int i) {
            return disabled && std::find(disabled->begin(), disabled->end(), i) != disabled->end();
        };
        int span = vertical ? (r.bottom - r.top) : (r.right - r.left);
        int w = span / n;
        std::vector<RECT> cs(n);
        for (int i = 0; i < n; ++i) {
            int a = r.left + i * w, b = (i == n - 1) ? r.right : r.left + (i + 1) * w;
            int c1 = r.top + i * w, c2 = (i == n - 1) ? r.bottom : r.top + (i + 1) * w;
            cs[i] = vertical ? RECT{ r.left, c1, r.right, c2 } : RECT{ a, r.top, b, r.bottom };
        }

        round_rect(r, theme.card_bg, theme.border, 4);
        int clicked = -1;
        for (int i = 0; i < n; ++i) {
            if (is_disabled(i)) {
                push_clip(r);
                fill(cs[i], theme.disabled_bg);
                pop_clip();
                continue;
            }
            bool hov = hovered(cs[i]);
            if (hov && in_.pressed) active_ = id + std::to_string(i);
            if (hov && active_ == id + std::to_string(i) && in_.released) clicked = i;
            if (!hov || i == cur) continue;
            push_clip(r);
            fill(cs[i], theme.hover);
            pop_clip();
        }
        for (int i = 1; i < n; ++i) {
            COLORREF sep = is_disabled(i) || is_disabled(i - 1) ? theme.disabled_border : theme.border;
            if (vertical)
                fill({ r.left + 1, cs[i].top, r.right - 1, cs[i].top + 1 }, sep);
            else
                fill({ cs[i].left, r.top + 1, cs[i].left + 1, r.bottom - 1 }, sep);
        }
        if (cur >= 0 && cur < n && !is_disabled(cur)) {
            RECT sr = cs[cur];
            sr.left = (cur == 0) ? r.left + 1 : sr.left + 1;
            sr.right = (cur == n - 1) ? r.right - 1 : sr.right - 1;
            sr.top = (cur == 0) ? r.top + 1 : sr.top + 1;
            sr.bottom = (cur == n - 1) ? r.bottom - 1 : sr.bottom - 1;
            round_rect(sr, theme.card_bg, theme.primary, 3);
        }
        for (int i = 0; i < n; ++i) {
            bool dis = is_disabled(i);
            COLORREF txt = dis ? theme.disabled_text : ((i == cur) ? theme.accent_text : theme.text);
            HFONT f = big ? font : font_small;
            // 一格放不下的长选项（MaaEnd 的 case 名常常是英文全名）截成省略号，
            // 否则居中的文字会左右溢出、压到邻格文字上
            int avail = (cs[i].right - cs[i].left) - 8;
            std::wstring label = opts[i];
            SIZE sz = text_size(label, f);
            if (sz.cx > avail) {
                label = ellipsize(label, avail, f);
                sz = text_size(label, f);
            }
            // 官方 hc:ButtonGroup 每格内容居中；左对齐会让首字压住 1px 选中边框
            push_clip(cs[i]);
            text(cs[i].left + ((cs[i].right - cs[i].left) - sz.cx) / 2,
                 cs[i].top + ((cs[i].bottom - cs[i].top) - sz.cy) / 2, label, txt, f);
            pop_clip();
        }
        return clicked;
    }

    // ------------------------------------------------------------ 卡片
    void panel(RECT r, const std::wstring& title = L"") {
        // 官方 RegionBrushOpacity25（约 #FBFBFB）+ CornerRadius=4
        // （原为纯白 #FFFFFF + 圆角 10，形成"大白板"观感）
        round_rect(r, theme.card_bg, theme.border, 4);
        if (!title.empty()) {
            text(r.left + 18, r.top + 14, title, theme.text, font_bold);
        }
    }

    // ------------------------------------------------------------ 剪裁栈
    // clip_ 只管文字（ExtTextOut 的 ETO_CLIPPED）；GDI+ 的 FillPath/DrawPath
    // 走的是 HDC 自身的裁剪区域，所以必须同步 SelectClipRgn，否则滚动区/面板
    // 里的控件底色会画到裁剪区之外（例如压住列底的「常规/高级设置」条）。
    void push_clip(RECT r) {
        RECT inter;
        IntersectRect(&inter, &clip_, &r);
        clip_stack_.push_back(clip_);
        int save = SaveDC(dc_);
        if (save) IntersectClipRect(dc_, inter.left, inter.top, inter.right, inter.bottom);
        dc_save_.push_back(save);
        clip_ = inter;
    }
    void pop_clip() {
        if (!clip_stack_.empty()) {
            clip_ = clip_stack_.back();
            clip_stack_.pop_back();
            if (!dc_save_.empty()) {
                int save = dc_save_.back();
                dc_save_.pop_back();
                if (save) RestoreDC(dc_, save);
            }
        }
    }

    // ------------------------------------------------------------ 渲染目标
    // 切换亮/暗主题（官方界面主题设置；影响所有控件配色）
    void set_theme_mode(bool dark) { theme.set_dark(dark); }
    void set_hwnd(HWND h) { hwnd_ = h; }
    void set_dpi(int dpi) { dpi_ = (dpi > 0) ? dpi : 96; }
    int dpi() const { return dpi_; }

    void set_dc(HDC dc, RECT client) {
        dc_ = dc;
        clip_ = client;
        clip_stack_.clear();
        dc_save_.clear();
        if (dpi_ != 96) {
            SetMapMode(dc_, MM_ANISOTROPIC);
            SetWindowExtEx(dc_, 96, 96, nullptr);
            SetViewportExtEx(dc_, dpi_, dpi_, nullptr);
        } else {
            SetMapMode(dc_, MM_TEXT);
        }
        // Gdiplus::Graphics(dc_) 自动继承 HDC 的 MM_ANISOTROPIC 映射，不可再叠加 ScaleTransform(dpi/96)
        // 文字背景透明 + 高质量拉伸（缩放/位图时不出现块状）
        SetBkMode(dc_, TRANSPARENT);
        SetStretchBltMode(dc_, HALFTONE);
        SetBrushOrgEx(dc_, 0, 0, nullptr);
    }

    Input input() const { return in_; }
    bool focused_with_prefix(const std::string& prefix) const {
        return !focus_.empty() && focus_.rfind(prefix, 0) == 0;
    }
    void clear_focus() { focus_.clear(); }
    // 页面可明确禁用尚未接入核心的控件；布局与普通禁用态样式保持不变。
    void set_control_disabled(const char* id, bool disabled = true) {
        std::string key = id ? id : "";
        if (disabled) disabled_controls_.insert(std::move(key));
        else disabled_controls_.erase(key);
    }
    bool control_disabled(const char* id) const {
        return disabled_controls_.count(id ? id : "") != 0;
    }

private:
    static HFONT make_font(int px, bool bold) {
        // CLEARTYPE_QUALITY：系统「字体平滑」开着时按子像素渲染，与 WPF 一致。
        // 之前用 ANTIALIASED_QUALITY 强制灰度抗锯齿，小字号下发虚，是「看不清」的主因。
        // OUT_DEFAULT_PRECIS：OUT_DEVICE_PRECIS 在内存 DC 上可能挑到点阵字体。
        return CreateFontW(-px, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL,
                           FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS,
                           L"Microsoft YaHei");
    }

    // 模态遮罩的源位图（黑底，按物理像素缓存，尺寸只增不减）
    HDC scrim_dc_ = nullptr;
    HBITMAP scrim_bmp_ = nullptr;
    HBITMAP scrim_old_bmp_ = nullptr;
    int scrim_w_ = 0;
    int scrim_h_ = 0;

    void release_scrim() {
        if (scrim_dc_) {
            if (scrim_old_bmp_) { SelectObject(scrim_dc_, scrim_old_bmp_); scrim_old_bmp_ = nullptr; }
            DeleteDC(scrim_dc_);
            scrim_dc_ = nullptr;
        }
        if (scrim_bmp_) { DeleteObject(scrim_bmp_); scrim_bmp_ = nullptr; }
        scrim_w_ = scrim_h_ = 0;
    }

    void ensure_scrim(int w, int h) {
        if (scrim_dc_ && scrim_bmp_ && scrim_w_ >= w && scrim_h_ >= h) return;
        release_scrim();
        const int cw = (std::max)(w, 64), ch = (std::max)(h, 64);
        HDC screen = GetDC(nullptr);
        scrim_dc_ = CreateCompatibleDC(screen);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = cw;
        bi.bmiHeader.biHeight = -ch;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        scrim_bmp_ = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        ReleaseDC(nullptr, screen);
        if (!scrim_dc_ || !scrim_bmp_) { release_scrim(); return; }
        scrim_old_bmp_ = (HBITMAP)SelectObject(scrim_dc_, scrim_bmp_);
        if (bits) ZeroMemory(bits, (size_t)cw * ch * 4);
        scrim_w_ = cw;
        scrim_h_ = ch;
    }

    HDC dc_ = nullptr;
    HWND hwnd_ = nullptr;
    int dpi_ = 96;
    RECT clip_{ 0, 0, 0, 0 };
    std::vector<RECT> clip_stack_;
    std::vector<int> dc_save_;
    Input in_;
    std::string r_active_;   // 右键活动控件
    std::string active_;
    std::string focus_;
    // r32：数字输入框（number_input）的编辑缓冲，按控件 id 键控。
    // 聚焦期间以缓冲为权威（可清空/可插改），未聚焦时由真实值回填。
    std::map<COLORREF, HBRUSH> solid_brushes_;
    std::map<std::string, std::string> num_edit_;
    struct TextEdit {
        std::string value;
        size_t anchor = 0;
        size_t caret = 0;
        int scroll = 0;
        int line_hint = -1;
        bool dragging = false;
    };
    std::map<std::string, TextEdit> text_edit_;
    std::set<std::string> disabled_controls_;
    // 下一帧路由只读上一次已绘制的弹出层，不读取本帧重新布局的数据。
    static constexpr int combo_row_h_ = 26;
    struct ComboPop {
        std::string key;
        RECT box{};
        RECT box_hit{};
        std::vector<std::wstring> items;
        std::vector<std::string> keys;
        std::vector<int> visible;
        int cur = -1;
        int pass = 0;
        bool keyed = false;
        bool live = false;
    };
    struct ComboPopup {
        ComboPop pop;
        struct Row { RECT hit; int index; };
        std::vector<Row> rows;
        RECT list_hit{}, scroll_hit{}, thumb_hit{};
        int list_top = 0, scroll = 0, max_scroll = 0;
        int thumb_top = 0, thumb_h = 0, track_h = 0;
    };
    struct ComboPick {
        std::string owner;
        std::string item_key;
        std::vector<std::wstring> items;
        int index = -1;
        int pass = 0;
        bool keyed = false;
        bool owner_seen = false;
    };

    static int unique_combo_index(const std::vector<std::string>& keys, const std::string& key) {
        if (key.empty()) return -1;
        int match = -1;
        for (int i = 0; i < (int)keys.size(); ++i) {
            if (keys[(size_t)i] != key) continue;
            if (match != -1) return -1;
            match = i;
        }
        return match;
    }

    void queue_combo_pick(const std::string& owner, const std::vector<std::wstring>& items,
                          const std::vector<std::string>* keys, int index, int pass, bool owner_seen) {
        ComboPick pick;
        if (keys) {
            if (keys->size() != items.size()) return;
            pick.item_key = (*keys)[(size_t)index];
            if (unique_combo_index(*keys, pick.item_key) != index) return;
            pick.keyed = true;
        } else {
            pick.items = items;
        }
        pick.owner = owner;
        pick.index = index;
        pick.pass = pass;
        pick.owner_seen = owner_seen;
        combo_next_pick_ = std::move(pick);
    }

    static int resolve_combo_pick(const ComboPick& pick, const std::vector<std::wstring>& items,
                                  const std::vector<std::string>* keys) {
        if (pick.keyed)
            return keys && keys->size() == items.size() ? unique_combo_index(*keys, pick.item_key) : -1;
        return !keys && pick.items == items ? pick.index : -1;
    }

    void close_combo() {
        if (focus_ == combo_open_) focus_.clear();
        combo_open_.clear();
        combo_scroll_ = 0;
        combo_active_ = -1;
        combo_search_.clear();
        combo_filter_.clear();
        combo_follow_active_ = false;
        combo_scroll_drag_ = false;
        combo_anchor_held_ = false;
        // 手势所有权留到 release；即使 popup 已关或 owner 消失也不能穿透。
    }

    static int combo_scroll_at(const ComboPopup& shown, long long thumb_top) {
        if (shown.track_h <= 0) return shown.scroll;
        auto position = (thumb_top - shown.list_top) * shown.max_scroll / shown.track_h;
        return (int)std::clamp(position, 0LL, (long long)shown.max_scroll);
    }

    void route_combo_input() {
        const ComboPopup& shown = combo_shown_;
        bool live = !combo_open_.empty() && shown.pop.key == combo_open_ && shown.pop.pass == combo_pass_;
        bool on_list = live && PtInRect(&shown.list_hit, in_.mouse);
        bool on_box = live && PtInRect(&shown.pop.box_hit, in_.mouse);
        if (live && in_.pressed) {
            combo_left_owned_ = true;
            active_.clear();
            scroll_drag_ = nullptr;
            combo_scroll_drag_ = false;
            combo_anchor_held_ = false;
            if (on_list) {
                if (PtInRect(&shown.scroll_hit, in_.mouse)) {
                    combo_follow_active_ = false;
                    if (PtInRect(&shown.thumb_hit, in_.mouse)) {
                        combo_scroll_drag_ = true;
                        combo_scroll_drag_off_ = in_.mouse.y - shown.thumb_top;
                        combo_scroll_drag_y_ = in_.mouse.y;
                    } else {
                        combo_scroll_ = combo_scroll_at(shown, (long long)in_.mouse.y - shown.thumb_h / 2);
                    }
                } else {
                    for (const auto& row : shown.rows) {
                        if (!PtInRect(&row.hit, in_.mouse)) continue;
                        queue_combo_pick(shown.pop.key, shown.pop.items,
                                         shown.pop.keyed ? &shown.pop.keys : nullptr,
                                         row.index, combo_pass_, false);
                        close_combo();
                        break;
                    }
                }
            } else if (on_box) {
                combo_anchor_held_ = true;
                combo_anchor_press_ = combo_open_;
            } else {
                close_combo();
            }
        }
        if (live && combo_scroll_drag_ && (in_.down || in_.released)
            && in_.mouse.y != combo_scroll_drag_y_) {
            combo_scroll_drag_y_ = in_.mouse.y;
            combo_scroll_ = combo_scroll_at(shown, (long long)in_.mouse.y - combo_scroll_drag_off_);
        }
        if (live && combo_anchor_held_ && in_.released) {
            combo_anchor_held_ = false;
            if (on_box) {
                close_combo();
                combo_anchor_press_.clear();  // 同帧按抬起不会重新打开或重新聚焦
            }
        }
        if (in_.wheel && (on_list || on_box || combo_left_owned_)) {
            // 点击已命中上一帧看到的选项；滚轮只改变下一次绘制。
            if ((on_list || on_box) && !combo_open_.empty() && !combo_scroll_drag_ && shown.max_scroll > 0) {
                auto offset = (long long)combo_scroll_ - (long long)in_.wheel * 2;
                combo_scroll_ = (int)std::clamp(offset, 0LL, (long long)shown.max_scroll);
                combo_follow_active_ = false;
            }
            in_.wheel = 0;
            wheel_used_ = true;
        }
        if (live && (on_list || on_box) && in_.rpressed) {
            combo_right_owned_ = true;
            r_active_.clear();
        }
        if (combo_left_owned_ || on_list || on_box) {
            in_.pressed = in_.released = in_.down = false;
        }
        if (combo_right_owned_ || on_list || on_box) {
            in_.rpressed = in_.rreleased = in_.rdown = false;
        }
    }

    std::string combo_open_;
    std::map<std::string, std::string> combo_edit_;
    ComboPop combo_pop_;
    ComboPopup combo_drawn_, combo_shown_;
    ComboPick combo_pick_, combo_next_pick_;
    std::wstring combo_filter_;
    std::wstring combo_search_;
    std::string combo_anchor_press_;
    ULONGLONG combo_search_ms_ = 0;
    int combo_pass_ = 0;
    int combo_active_ = -1;
    int combo_scroll_ = 0;
    bool combo_follow_active_ = false;
    bool combo_left_owned_ = false, combo_right_owned_ = false;
    bool combo_left_down_ = false, combo_right_down_ = false;
    bool combo_anchor_held_ = false;
    bool combo_scroll_drag_ = false;
    int combo_scroll_drag_off_ = 0;
    LONG combo_scroll_drag_y_ = 0;

    bool wheel_used_ = false;
    // 滚动
    RECT scroll_rect_{};
    int scroll_content_h_ = 0;
    float* scroll_y_ = nullptr;
    float* scroll_drag_ = nullptr;
    int scroll_drag_off_ = 0;
};

} // namespace gui
