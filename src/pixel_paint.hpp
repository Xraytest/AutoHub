// 像素画（MAA GUI「牛杂」→ PixelPaint）核心转换与图像辅助。
// 算法对齐 MaaWpfGui/Helper/PixelPaintHelper.cs（v6.23.4）：
// 40 色官方色板、OKLab 最近色、Illustration(ICM) / FloydSteinberg / Atkinson / None 抖动、
// 24×24 网格采样、亮度/对比度/饱和度与白格跳过、取景（裁切铺满 / 完整装入 / 拉伸）。
#pragma once

#include <windows.h>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace pixel_paint {

constexpr int kGrid = 24;
constexpr int kColorCount = 40;
constexpr int kWhiteIndex = 3;
constexpr int kPreviewPx = 216;
constexpr int kPreviewCell = kPreviewPx / kGrid;   // 9

struct Image {
    int w = 0;
    int h = 0;
    std::vector<uint8_t> bgra;   // 顶向下，4 字节/像素（B,G,R,A），直通 alpha
    bool valid() const { return w > 0 && h > 0 && bgra.size() >= (size_t)w * (size_t)h * 4; }
};

struct Options {
    std::string fit = "Crop";                // Crop | Contain | Stretch
    std::string dither = "Illustration";     // Illustration | None | FloydSteinberg | Atkinson
    int contrast = 100;                      // 50..200
    int brightness = 100;                    // 50..200
    int saturation = 100;                    // 0..200
    bool paint_white = false;                // 也画白色（默认跳过白色）
    float view_x = 0.0f, view_y = 0.0f;      // 取景（归一化）
    float view_w = 1.0f, view_h = 1.0f;
};

struct ColorGroup {
    int color = 0;
    std::vector<std::pair<int, int>> points;   // [x, y]，0..23，行优先
};

struct ConvertResult {
    int matrix[kGrid][kGrid] = {};
    std::vector<ColorGroup> groups;
    int painted_cells = 0;
    bool ok = false;
};

struct Prepared {
    Image image;
    bool valid = false;
};

// 预处理：按官方 Prepare，裁掉纯白/透明外边框（24×24 不裁）。
Prepared prepare(const Image& src, bool trim_empty_border = true);

// 按选项生成 24×24 调色板索引矩阵与分组。
ConvertResult convert(const Prepared& prep, const Options& opts);

// 216×216 BGRA 预览（每格 9×9）。
std::vector<uint8_t> render_preview(const ConvertResult& r);

// 色板颜色 "#RRGGBB"；越界返回空串。
std::string palette_hex(int color);

// 生成发给 MaaCore Custom 任务的任务参数 JSON（含 params.pixel_paint）。
std::string build_task_payload_json(const ConvertResult& r, bool swipe, int grid_delay);

// GDI+ 图像解码 / 剪贴板 DIB 包装 / 文本渲染 / HBITMAP 创建。
bool load_image_file(const std::string& path, Image& out);
bool decode_image_bytes(const uint8_t* data, size_t size, Image& out);
bool decode_dib_as_bmp(const uint8_t* dib, size_t size, Image& out);
Image render_text_to_image(const std::wstring& text);
HBITMAP create_hbitmap(const std::vector<uint8_t>& bgra, int w, int h);

}   // namespace pixel_paint
