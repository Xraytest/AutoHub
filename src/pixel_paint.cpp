#include "pixel_paint.hpp"

#include <gdiplus.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

namespace pixel_paint {
namespace {

struct RGBF { float r = 0, g = 0, b = 0; };
struct LabF { float L = 0, a = 0, b = 0; };
struct CellF { float r = 255, g = 255, b = 255; };

// 官方 40 色板（顺序与游戏右侧色板一致）
const uint8_t kPalette[kColorCount][3] = {
    { 34, 34, 34 },   { 180, 180, 180 }, { 234, 231, 223 }, { 255, 255, 255 },
    { 211, 47, 54 },  { 156, 10, 0 },    { 214, 12, 74 },   { 230, 150, 141 },
    { 254, 152, 117 },{ 247, 208, 192 }, { 252, 239, 234 }, { 251, 246, 232 },
    { 220, 210, 200 },{ 226, 206, 171 }, { 213, 99, 34 },   { 212, 140, 66 },
    { 242, 153, 0 },  { 249, 201, 51 },  { 252, 228, 153 }, { 179, 180, 122 },
    { 194, 218, 114 },{ 108, 110, 0 },   { 177, 145, 85 },  { 169, 143, 116 },
    { 170, 146, 40 }, { 63, 43, 18 },    { 116, 73, 31 },   { 83, 70, 88 },
    { 42, 36, 70 },   { 57, 69, 153 },   { 90, 69, 157 },   { 186, 163, 215 },
    { 182, 188, 223 },{ 169, 172, 190 }, { 99, 171, 185 },  { 180, 210, 220 },
    { 145, 216, 230 },{ 71, 174, 160 },  { 182, 211, 200 }, { 39, 56, 100 },
};

inline float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
inline float clamp255(float v) { return v < 0.0f ? 0.0f : (v > 255.0f ? 255.0f : v); }

float srgb_to_linear(float c255) {
    float c = clamp255(c255) / 255.0f;
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}
float linear_to_srgb(float c) {
    c = clamp01(c);
    float v = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
    return clamp255(v * 255.0f);
}

LabF rgb_to_oklab(float r, float g, float b) {
    float l = srgb_to_linear(r), m = srgb_to_linear(g), s = srgb_to_linear(b);
    float l_ = 0.4122214708f * l + 0.5363325363f * m + 0.0514459929f * s;
    float m_ = 0.2119034982f * l + 0.6806995451f * m + 0.1073969566f * s;
    float s_ = 0.0883024619f * l + 0.2817188376f * m + 0.6299787005f * s;
    l_ = std::cbrt(l_); m_ = std::cbrt(m_); s_ = std::cbrt(s_);
    LabF out;
    out.L = 0.2104542553f * l_ + 0.7936177850f * m_ - 0.0040720468f * s_;
    out.a = 1.9779984951f * l_ - 2.4285922050f * m_ + 0.4505937099f * s_;
    out.b = 0.0259040371f * l_ + 0.7827717662f * m_ - 0.8086757660f * s_;
    return out;
}
inline float lab_dist2(const LabF& x, const LabF& y) {
    float dl = x.L - y.L, da = x.a - y.a, db = x.b - y.b;
    return dl * dl + da * da + db * db;
}

const LabF* palette_labs() {
    static LabF labs[kColorCount];
    static bool init = false;
    if (!init) {
        for (int i = 0; i < kColorCount; ++i) {
            labs[i] = rgb_to_oklab(kPalette[i][0], kPalette[i][1], kPalette[i][2]);
        }
        init = true;
    }
    return labs;
}
int nearest_palette(float r, float g, float b) {
    LabF lab = rgb_to_oklab(r, g, b);
    const LabF* pl = palette_labs();
    int best = 0;
    float bestd = 1e30f;
    for (int i = 0; i < kColorCount; ++i) {
        float d = lab_dist2(lab, pl[i]);
        if (d < bestd) { bestd = d; best = i; }
    }
    return best;
}

struct GdiplusGuard {
    ULONG_PTR token = 0;
    bool ok = false;
    GdiplusGuard() {
        Gdiplus::GdiplusStartupInput in;
        ok = Gdiplus::GdiplusStartup(&token, &in, nullptr) == Gdiplus::Ok;
    }
    ~GdiplusGuard() {
        if (ok) Gdiplus::GdiplusShutdown(token);
    }
};

void composite_over_white(uint8_t b, uint8_t g, uint8_t r, uint8_t a, float& or_, float& og, float& ob) {
    float af = a / 255.0f;
    or_ = r * af + 255.0f * (1.0f - af);
    og = g * af + 255.0f * (1.0f - af);
    ob = b * af + 255.0f * (1.0f - af);
}

// 取像素并合成到白底
RGBF get_rgb_over_white(const Image& img, int x, int y) {
    RGBF out{ 255, 255, 255 };
    if (x < 0 || y < 0 || x >= img.w || y >= img.h) return out;
    const uint8_t* p = &img.bgra[((size_t)y * (size_t)img.w + (size_t)x) * 4];
    composite_over_white(p[0], p[1], p[2], p[3], out.r, out.g, out.b);
    return out;
}

// 双线性采样：坐标以源像素左上为原点（连续坐标），越界返回白。
RGBF sample_bilinear(const Image& img, float x, float y) {
    if (x < 0.0f || y < 0.0f || x > (float)img.w || y > (float)img.h) return RGBF{ 255, 255, 255 };
    float px = x - 0.5f, py = y - 0.5f;
    int x0 = (int)std::floor(px), y0 = (int)std::floor(py);
    float fx = px - (float)x0, fy = py - (float)y0;
    auto at = [&](int ix, int iy) {
        if (ix < 0) ix = 0;
        if (iy < 0) iy = 0;
        if (ix >= img.w) ix = img.w - 1;
        if (iy >= img.h) iy = img.h - 1;
        return get_rgb_over_white(img, ix, iy);
    };
    RGBF a = at(x0, y0), b = at(x0 + 1, y0), c = at(x0, y0 + 1), d = at(x0 + 1, y0 + 1);
    RGBF out;
    out.r = (a.r + (b.r - a.r) * fx) + ((c.r + (d.r - c.r) * fx) - (a.r + (b.r - a.r) * fx)) * fy;
    out.g = (a.g + (b.g - a.g) * fx) + ((c.g + (d.g - c.g) * fx) - (a.g + (b.g - a.g) * fx)) * fy;
    out.b = (a.b + (b.b - a.b) * fx) + ((c.b + (d.b - c.b) * fx) - (a.b + (b.b - a.b) * fx)) * fy;
    return out;
}

Image trim_border(const Image& src) {
    int minx = src.w, miny = src.h, maxx = -1, maxy = -1;
    for (int y = 0; y < src.h; ++y) {
        for (int x = 0; x < src.w; ++x) {
            const uint8_t* p = &src.bgra[((size_t)y * (size_t)src.w + (size_t)x) * 4];
            bool content = p[3] >= 16 && (p[2] < 250 || p[1] < 250 || p[0] < 250);
            if (!content) continue;
            if (x < minx) minx = x;
            if (x > maxx) maxx = x;
            if (y < miny) miny = y;
            if (y > maxy) maxy = y;
        }
    }
    if (maxx < minx || maxy < miny) return src;
    if (minx == 0 && miny == 0 && maxx == src.w - 1 && maxy == src.h - 1) return src;
    Image out;
    out.w = maxx - minx + 1;
    out.h = maxy - miny + 1;
    out.bgra.resize((size_t)out.w * (size_t)out.h * 4);
    for (int y = 0; y < out.h; ++y) {
        std::memcpy(&out.bgra[(size_t)y * (size_t)out.w * 4],
                    &src.bgra[((size_t)(y + miny) * (size_t)src.w + (size_t)minx) * 4],
                    (size_t)out.w * 4);
    }
    return out;
}

struct GridData {
    CellF mean[kGrid][kGrid];
    std::vector<RGBF> subs[kGrid][kGrid];
};

void sample_to_grid(const Image& src, const Options& opts, GridData& g) {
    if (src.w == kGrid && src.h == kGrid) {
        for (int y = 0; y < kGrid; ++y) {
            for (int x = 0; x < kGrid; ++x) {
                RGBF c = get_rgb_over_white(src, x, y);
                g.mean[y][x] = CellF{ c.r, c.g, c.b };
                g.subs[y][x].push_back(c);
            }
        }
        return;
    }
    float W = (float)src.w, H = (float)src.h;
    float vx = opts.view_x, vy = opts.view_y, vw = opts.view_w, vh = opts.view_h;
    vx = std::clamp(vx, 0.0f, 1.0f);
    vy = std::clamp(vy, 0.0f, 1.0f);
    vw = std::clamp(vw, 1e-4f, (std::max)(1e-4f, 1.0f - vx));
    vh = std::clamp(vh, 1e-4f, (std::max)(1e-4f, 1.0f - vy));
    float srcX0 = vx * W, srcY0 = vy * H;
    float srcW = (std::max)(1e-6f, vw * W), srcH = (std::max)(1e-6f, vh * H);
    float mapW, mapH;
    if (opts.fit == "Stretch") {
        mapW = srcW; mapH = srcH;
    } else if (opts.fit == "Contain") {
        float scale = (std::max)(srcW / kGrid, srcH / kGrid);
        mapW = mapH = kGrid * scale;
    } else {   // Crop
        float scale = (std::min)(srcW / kGrid, srcH / kGrid);
        mapW = mapH = kGrid * scale;
    }
    float mapX0 = srcX0 + (srcW - mapW) * 0.5f;
    float mapY0 = srcY0 + (srcH - mapH) * 0.5f;
    float gw = mapW / kGrid, gh = mapH / kGrid;
    int sxN = (int)std::clamp((int)std::ceil(gw), 1, 4);
    int syN = (int)std::clamp((int)std::ceil(gh), 1, 4);
    for (int gy = 0; gy < kGrid; ++gy) {
        for (int gx = 0; gx < kGrid; ++gx) {
            float gx0 = mapX0 + gx * gw, gy0 = mapY0 + gy * gh;
            auto& subs = g.subs[gy][gx];
            double linR = 0, linG = 0, linB = 0;
            for (int iy = 0; iy < syN; ++iy) {
                for (int ix = 0; ix < sxN; ++ix) {
                    float sx = gx0 + ((ix + 0.5f) / sxN) * gw;
                    float sy = gy0 + ((iy + 0.5f) / syN) * gh;
                    RGBF c = sample_bilinear(src, sx, sy);
                    subs.push_back(c);
                    linR += srgb_to_linear(c.r);
                    linG += srgb_to_linear(c.g);
                    linB += srgb_to_linear(c.b);
                }
            }
            int n = (int)subs.size();
            if (n > 0) {
                g.mean[gy][gx] = CellF{ linear_to_srgb((float)(linR / n)),
                                        linear_to_srgb((float)(linG / n)),
                                        linear_to_srgb((float)(linB / n)) };
            } else {
                g.mean[gy][gx] = CellF{ 255, 255, 255 };
            }
        }
    }
}

void apply_filters(GridData& g, const Options& opts) {
    float bri = opts.brightness / 100.0f;
    float con = opts.contrast / 100.0f;
    float sat = opts.saturation / 100.0f;
    if (std::fabs(bri - 1.0f) < 1e-6f && std::fabs(con - 1.0f) < 1e-6f && std::fabs(sat - 1.0f) < 1e-6f)
        return;
    auto apply = [&](float& r, float& gg, float& b) {
        r *= bri; gg *= bri; b *= bri;
        r = ((r / 255.0f - 0.5f) * con + 0.5f) * 255.0f;
        gg = ((gg / 255.0f - 0.5f) * con + 0.5f) * 255.0f;
        b = ((b / 255.0f - 0.5f) * con + 0.5f) * 255.0f;
        float luma = 0.2126f * r + 0.7152f * gg + 0.0722f * b;
        r = luma + (r - luma) * sat;
        gg = luma + (gg - luma) * sat;
        b = luma + (b - luma) * sat;
        r = clamp255(r); gg = clamp255(gg); b = clamp255(b);
    };
    for (int y = 0; y < kGrid; ++y) {
        for (int x = 0; x < kGrid; ++x) {
            apply(g.mean[y][x].r, g.mean[y][x].g, g.mean[y][x].b);
            for (auto& s : g.subs[y][x]) apply(s.r, s.g, s.b);
        }
    }
}

}   // namespace

Prepared prepare(const Image& src, bool trim_empty_border) {
    Prepared out;
    if (!src.valid()) return out;
    Image img = src;
    if (trim_empty_border && !(img.w == kGrid && img.h == kGrid)) {
        img = trim_border(img);
    }
    out.image = std::move(img);
    out.valid = out.image.valid();
    return out;
}

ConvertResult convert(const Prepared& prep, const Options& opts) {
    ConvertResult res;
    if (!prep.valid) return res;
    GridData g;
    sample_to_grid(prep.image, opts, g);
    apply_filters(g, opts);

    const LabF* pl = palette_labs();
    if (opts.dither == "None") {
        for (int y = 0; y < kGrid; ++y) {
            for (int x = 0; x < kGrid; ++x) {
                res.matrix[y][x] = nearest_palette(std::round(g.mean[y][x].r),
                                                   std::round(g.mean[y][x].g),
                                                   std::round(g.mean[y][x].b));
            }
        }
    } else if (opts.dither == "FloydSteinberg" || opts.dither == "Atkinson") {
        float buf[kGrid][kGrid][3];
        for (int y = 0; y < kGrid; ++y)
            for (int x = 0; x < kGrid; ++x) {
                buf[y][x][0] = g.mean[y][x].r;
                buf[y][x][1] = g.mean[y][x].g;
                buf[y][x][2] = g.mean[y][x].b;
            }
        auto add_err = [&](int x, int y, float er, float eg, float eb) {
            if (x < 0 || y < 0 || x >= kGrid || y >= kGrid) return;
            buf[y][x][0] = clamp255(buf[y][x][0] + er);
            buf[y][x][1] = clamp255(buf[y][x][1] + eg);
            buf[y][x][2] = clamp255(buf[y][x][2] + eb);
        };
        if (opts.dither == "FloydSteinberg") {
            const float strength = 0.6f;
            for (int y = 0; y < kGrid; ++y) {
                bool rev = (y & 1) != 0;
                int fwd = rev ? -1 : 1;
                for (int k = 0; k < kGrid; ++k) {
                    int x = rev ? kGrid - 1 - k : k;
                    float r = buf[y][x][0], gg = buf[y][x][1], b = buf[y][x][2];
                    int idx = nearest_palette(std::round(r), std::round(gg), std::round(b));
                    res.matrix[y][x] = idx;
                    float er = (r - kPalette[idx][0]) * strength;
                    float eg = (gg - kPalette[idx][1]) * strength;
                    float eb = (b - kPalette[idx][2]) * strength;
                    add_err(x + fwd, y, er * 7 / 16, eg * 7 / 16, eb * 7 / 16);
                    add_err(x - fwd, y + 1, er * 3 / 16, eg * 3 / 16, eb * 3 / 16);
                    add_err(x, y + 1, er * 5 / 16, eg * 5 / 16, eb * 5 / 16);
                    add_err(x + fwd, y + 1, er * 1 / 16, eg * 1 / 16, eb * 1 / 16);
                }
            }
        } else {
            for (int y = 0; y < kGrid; ++y) {
                for (int x = 0; x < kGrid; ++x) {
                    float r = buf[y][x][0], gg = buf[y][x][1], b = buf[y][x][2];
                    int idx = nearest_palette(std::round(r), std::round(gg), std::round(b));
                    res.matrix[y][x] = idx;
                    float er = (r - kPalette[idx][0]) / 8.0f;
                    float eg = (gg - kPalette[idx][1]) / 8.0f;
                    float eb = (b - kPalette[idx][2]) / 8.0f;
                    add_err(x + 1, y, er, eg, eb);
                    add_err(x + 2, y, er, eg, eb);
                    add_err(x - 1, y + 1, er, eg, eb);
                    add_err(x, y + 1, er, eg, eb);
                    add_err(x + 1, y + 1, er, eg, eb);
                    add_err(x, y + 2, er, eg, eb);
                }
            }
        }
    } else {   // Illustration（默认）：medoid 数据项 + 3 轮 ICM
        LabF repr[kGrid][kGrid];
        float cost[kGrid][kGrid][kColorCount];
        for (int y = 0; y < kGrid; ++y) {
            for (int x = 0; x < kGrid; ++x) {
                const auto& subs = g.subs[y][x];
                LabF med{};
                if (subs.empty()) {
                    med = pl[kWhiteIndex];
                } else {
                    double L = 0, a = 0, b = 0;
                    std::vector<LabF> labs;
                    labs.reserve(subs.size());
                    for (const auto& s : subs) {
                        LabF l = rgb_to_oklab(s.r, s.g, s.b);
                        labs.push_back(l);
                        L += l.L; a += l.a; b += l.b;
                    }
                    LabF mean{ (float)(L / subs.size()), (float)(a / subs.size()), (float)(b / subs.size()) };
                    float best = 1e30f;
                    for (const auto& l : labs) {
                        float d = lab_dist2(l, mean);
                        if (d < best) { best = d; med = l; }
                    }
                }
                repr[y][x] = med;
                for (int c = 0; c < kColorCount; ++c) cost[y][x][c] = lab_dist2(med, pl[c]);
                int arg = 0;
                float best = 1e30f;
                for (int c = 0; c < kColorCount; ++c) {
                    if (cost[y][x][c] < best) { best = cost[y][x][c]; arg = c; }
                }
                res.matrix[y][x] = arg;
            }
        }
        const int dx[4] = { 1, -1, 0, 0 };
        const int dy[4] = { 0, 0, 1, -1 };
        for (int iter = 0; iter < 3; ++iter) {
            bool changed = false;
            // 预计算邻居权重（只依赖 medoid 距离）
            float wcache[kGrid][kGrid][4];
            for (int y = 0; y < kGrid; ++y) {
                for (int x = 0; x < kGrid; ++x) {
                    for (int k = 0; k < 4; ++k) {
                        int nx = x + dx[k], ny = y + dy[k];
                        if (nx < 0 || ny < 0 || nx >= kGrid || ny >= kGrid) { wcache[y][x][k] = 0; continue; }
                        float d = lab_dist2(repr[y][x], repr[ny][nx]);
                        wcache[y][x][k] = 0.0012f * std::exp(-d / 0.0025f);
                    }
                }
            }
            for (int y = 0; y < kGrid; ++y) {
                for (int x = 0; x < kGrid; ++x) {
                    float bestE = 1e30f;
                    int bestC = res.matrix[y][x];
                    for (int c = 0; c < kColorCount; ++c) {
                        float e = cost[y][x][c];
                        for (int k = 0; k < 4; ++k) {
                            int nx = x + dx[k], ny = y + dy[k];
                            if (nx < 0 || ny < 0 || nx >= kGrid || ny >= kGrid) continue;
                            if (res.matrix[ny][nx] != c) e += wcache[y][x][k];
                        }
                        if (e < bestE) { bestE = e; bestC = c; }
                    }
                    if (bestC != res.matrix[y][x]) { res.matrix[y][x] = bestC; changed = true; }
                }
            }
            if (!changed) break;
        }
    }

    // BuildGroups
    std::vector<std::pair<int, int>> buckets[kColorCount];
    for (int y = 0; y < kGrid; ++y) {
        for (int x = 0; x < kGrid; ++x) {
            int idx = res.matrix[y][x];
            if (idx < 0 || idx >= kColorCount) continue;
            if (!opts.paint_white && idx == kWhiteIndex) continue;
            buckets[idx].push_back({ x, y });
        }
    }
    for (int c = 0; c < kColorCount; ++c) {
        if (buckets[c].empty()) continue;
        ColorGroup grp;
        grp.color = c;
        grp.points = buckets[c];
        res.painted_cells += (int)grp.points.size();
        res.groups.push_back(std::move(grp));
    }
    res.ok = true;
    return res;
}

std::vector<uint8_t> render_preview(const ConvertResult& r) {
    std::vector<uint8_t> out((size_t)kPreviewPx * (size_t)kPreviewPx * 4, 255);
    for (int y = 0; y < kGrid; ++y) {
        for (int x = 0; x < kGrid; ++x) {
            int idx = r.matrix[y][x];
            if (idx < 0 || idx >= kColorCount) idx = kWhiteIndex;
            uint8_t R = kPalette[idx][0], G = kPalette[idx][1], B = kPalette[idx][2];
            for (int py = 0; py < kPreviewCell; ++py) {
                size_t row = (size_t)(y * kPreviewCell + py) * (size_t)kPreviewPx;
                for (int px = 0; px < kPreviewCell; ++px) {
                    size_t off = (row + (size_t)(x * kPreviewCell + px)) * 4;
                    out[off + 0] = B;
                    out[off + 1] = G;
                    out[off + 2] = R;
                    out[off + 3] = 255;
                }
            }
        }
    }
    return out;
}

std::string palette_hex(int color) {
    if (color < 0 || color >= kColorCount) return "";
    char buf[16];
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X",
                  (int)kPalette[color][0], (int)kPalette[color][1], (int)kPalette[color][2]);
    return buf;
}

std::string build_task_payload_json(const ConvertResult& r, bool swipe, int grid_delay) {
    std::ostringstream os;
    os << "{\"task_names\":[\"MiniGame@PixelPaint@Begin\"],\"params\":{\"pixel_paint\":{\"swipe\":"
       << (swipe ? "true" : "false") << ",\"grid_delay\":" << (grid_delay < 0 ? 0 : grid_delay)
       << ",\"groups\":[";
    bool first_g = true;
    for (const auto& g : r.groups) {
        if (!first_g) os << ",";
        first_g = false;
        os << "{\"color\":" << g.color << ",\"points\":[";
        for (size_t i = 0; i < g.points.size(); ++i) {
            if (i) os << ",";
            os << "[" << g.points[i].first << "," << g.points[i].second << "]";
        }
        os << "]}";
    }
    os << "]}}}";
    return os.str();
}

bool decode_image_bytes(const uint8_t* data, size_t size, Image& out) {
    out = Image{};
    if (!data || size < 8) return false;
    GdiplusGuard gd;
    if (!gd.ok) return false;
    // 用 GDI+ 解码内存字节：写入临时文件再 FromFile（避免依赖 OLE 流）。
    wchar_t tmpdir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmpdir);
    wchar_t tmppath[MAX_PATH] = {};
    swprintf(tmppath, MAX_PATH, L"%ls\\autohub_pp_%lu_%llu.img", tmpdir,
             (unsigned long)GetCurrentProcessId(), (unsigned long long)GetTickCount64());
    {
        std::ofstream f(std::wstring(tmppath), std::ios::binary);
        if (!f) return false;
        f.write((const char*)data, (std::streamsize)size);
        if (!f) { f.close(); DeleteFileW(tmppath); return false; }
    }
    std::string path;
    {
        int wn = WideCharToMultiByte(CP_UTF8, 0, tmppath, -1, nullptr, 0, nullptr, nullptr);
        path.resize((size_t)wn);
        WideCharToMultiByte(CP_UTF8, 0, tmppath, -1, &path[0], wn, nullptr, nullptr);
        if (!path.empty() && path.back() == '\0') path.pop_back();
    }
    bool ok = load_image_file(path, out);
    DeleteFileW(tmppath);
    return ok;
}

bool load_image_file(const std::string& path, Image& out) {
    out = Image{};
    if (path.empty()) return false;
    GdiplusGuard gd;
    if (!gd.ok) return false;
    std::wstring wp;
    int n = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    if (n <= 0) return false;
    wp.resize((size_t)n);
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &wp[0], n);
    if (!wp.empty() && wp.back() == L'\0') wp.pop_back();
    Gdiplus::Bitmap bmp(wp.c_str());
    if (bmp.GetLastStatus() != Gdiplus::Ok) return false;
    int w = (int)bmp.GetWidth(), h = (int)bmp.GetHeight();
    if (w <= 0 || h <= 0) return false;
    Gdiplus::Rect rect(0, 0, w, h);
    Gdiplus::BitmapData bd{};
    if (bmp.LockBits(&rect, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) != Gdiplus::Ok) {
        return false;
    }
    out.w = w; out.h = h;
    out.bgra.resize((size_t)w * (size_t)h * 4);
    for (int y = 0; y < h; ++y) {
        std::memcpy(&out.bgra[(size_t)y * (size_t)w * 4],
                    (const uint8_t*)bd.Scan0 + (size_t)y * (size_t)bd.Stride,
                    (size_t)w * 4);
    }
    bmp.UnlockBits(&bd);
    return true;
}

bool decode_dib_as_bmp(const uint8_t* dib, size_t size, Image& out) {
    out = Image{};
    if (!dib || size < 40) return false;
    auto rd16 = [&](size_t off) -> uint16_t {
        uint16_t v; std::memcpy(&v, dib + off, 2); return v;
    };
    auto rd32 = [&](size_t off) -> uint32_t {
        uint32_t v; std::memcpy(&v, dib + off, 4); return v;
    };
    uint32_t biSize = rd32(0);
    uint16_t bitCount = rd16(14);
    uint32_t compression = rd32(16);
    uint32_t clrUsed = rd32(32);
    if (biSize < 40) return false;
    size_t paletteSize = bitCount <= 8 ? (size_t)(clrUsed > 0 ? clrUsed : (1u << bitCount)) * 4 : 0;
    if (biSize == 40 && (compression == BI_BITFIELDS)) paletteSize += 12;
    size_t offset = 14 + (size_t)biSize + paletteSize;
    if (offset > size + 14) return false;
    std::vector<uint8_t> buf(size + 14);
    buf[0] = 'B'; buf[1] = 'M';
    uint32_t total = (uint32_t)(size + 14);
    std::memcpy(&buf[2], &total, 4);
    uint32_t off32 = (uint32_t)offset;
    std::memcpy(&buf[10], &off32, 4);
    std::memcpy(&buf[14], dib, size);
    GdiplusGuard gd;
    if (!gd.ok) return false;
    wchar_t tmpdir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmpdir);
    wchar_t tmppath[MAX_PATH] = {};
    swprintf(tmppath, MAX_PATH, L"%ls\\autohub_ppdib_%lu_%llu.bmp", tmpdir,
             (unsigned long)GetCurrentProcessId(), (unsigned long long)GetTickCount64());
    {
        std::ofstream f(std::wstring(tmppath), std::ios::binary);
        if (!f) return false;
        f.write((const char*)buf.data(), (std::streamsize)buf.size());
        if (!f) { f.close(); DeleteFileW(tmppath); return false; }
    }
    std::string path;
    {
        int wn = WideCharToMultiByte(CP_UTF8, 0, tmppath, -1, nullptr, 0, nullptr, nullptr);
        path.resize((size_t)wn);
        WideCharToMultiByte(CP_UTF8, 0, tmppath, -1, &path[0], wn, nullptr, nullptr);
        if (!path.empty() && path.back() == '\0') path.pop_back();
    }
    bool ok = load_image_file(path, out);
    DeleteFileW(tmppath);
    return ok;
}

namespace {

Image bitmap_to_image(Gdiplus::Bitmap& bmp) {
    Image out;
    int w = (int)bmp.GetWidth(), h = (int)bmp.GetHeight();
    if (w <= 0 || h <= 0) return out;
    Gdiplus::Rect rect(0, 0, w, h);
    Gdiplus::BitmapData bd{};
    if (bmp.LockBits(&rect, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) != Gdiplus::Ok) return out;
    out.w = w; out.h = h;
    out.bgra.resize((size_t)w * (size_t)h * 4);
    for (int y = 0; y < h; ++y) {
        std::memcpy(&out.bgra[(size_t)y * (size_t)w * 4],
                    (const uint8_t*)bd.Scan0 + (size_t)y * (size_t)bd.Stride, (size_t)w * 4);
    }
    bmp.UnlockBits(&bd);
    return out;
}

// 测量单行文字在透明位图上的墨迹范围（alpha > 16）。
bool render_ink(const std::wstring& text, float em, std::vector<uint8_t>& bgra, int& iw, int& ih) {
    const int S = 320;
    Gdiplus::Bitmap bmp(S, S, PixelFormat32bppARGB);
    Gdiplus::Graphics g(&bmp);
    g.Clear(Gdiplus::Color(0, 0, 0, 0));
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintSingleBitPerPixelGridFit);
    Gdiplus::FontFamily fam(L"SimSun");
    Gdiplus::Font font(&fam, em, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::SolidBrush brush(Gdiplus::Color(255, 0, 0, 0));
    g.DrawString(text.c_str(), (INT)text.size(), &font, Gdiplus::PointF(10, 10), &brush);
    g.Flush();
    Image img = bitmap_to_image(bmp);
    int minx = S, miny = S, maxx = -1, maxy = -1;
    for (int y = 0; y < S; ++y) {
        for (int x = 0; x < S; ++x) {
            uint8_t a = img.bgra[((size_t)y * S + (size_t)x) * 4 + 3];
            if (a > 16) {
                if (x < minx) minx = x;
                if (x > maxx) maxx = x;
                if (y < miny) miny = y;
                if (y > maxy) maxy = y;
            }
        }
    }
    if (maxx < minx || maxy < miny) return false;
    iw = maxx - minx + 1;
    ih = maxy - miny + 1;
    bgra.resize((size_t)iw * (size_t)ih * 4);
    for (int y = 0; y < ih; ++y) {
        std::memcpy(&bgra[(size_t)y * (size_t)iw * 4],
                    &img.bgra[((size_t)(y + miny) * S + (size_t)minx) * 4], (size_t)iw * 4);
    }
    return true;
}
}   // namespace

Image render_text_to_image(const std::wstring& text_in) {
    Image out;
    GdiplusGuard gd;
    if (!gd.ok) return out;
    // 取前 4 个文本元素（代理对视为一个）
    std::vector<std::wstring> elems;
    for (size_t i = 0; i < text_in.size() && elems.size() < 4;) {
        wchar_t c = text_in[i];
        size_t len = 1;
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < text_in.size()) len = 2;
        elems.push_back(text_in.substr(i, len));
        i += len;
    }
    if (elems.empty()) return out;
    bool wide = false;
    for (const auto& e : elems) {
        for (wchar_t c : e) if ((unsigned)c >= 128) wide = true;
    }
    out.w = kGrid; out.h = kGrid;
    out.bgra.assign((size_t)kGrid * (size_t)kGrid * 4, 255);
    for (size_t i = 0; i < (size_t)kGrid * kGrid; ++i) {
        out.bgra[i * 4 + 0] = 255;
        out.bgra[i * 4 + 1] = 255;
        out.bgra[i * 4 + 2] = 255;
        out.bgra[i * 4 + 3] = 255;
    }
    auto put_black = [&](int x, int y, bool set) {
        if (x < 0 || y < 0 || x >= kGrid || y >= kGrid) return;
        uint8_t* p = &out.bgra[((size_t)y * kGrid + (size_t)x) * 4];
        uint8_t v = set ? 0 : 255;
        p[0] = v; p[1] = v; p[2] = v; p[3] = 255;
    };
    if (wide) {
        int n = (int)elems.size();
        int cols = n > 1 ? 2 : 1;
        int rows = (n + cols - 1) / cols;
        int cellW = kGrid / cols, cellH = kGrid / rows;
        float em = (float)(std::min)(cellW, cellH);
        for (int i = 0; i < n; ++i) {
            int cx = (i % cols) * cellW, cy = (i / cols) * cellH;
            Gdiplus::Bitmap bmp(cellW, cellH, PixelFormat32bppARGB);
            Gdiplus::Graphics g(&bmp);
            g.Clear(Gdiplus::Color(255, 255, 255, 255));
            g.SetTextRenderingHint(Gdiplus::TextRenderingHintSingleBitPerPixelGridFit);
            Gdiplus::FontFamily fam(L"SimSun");
            Gdiplus::Font font(&fam, em, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
            Gdiplus::StringFormat fmt;
            fmt.SetAlignment(Gdiplus::StringAlignmentCenter);
            fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            Gdiplus::SolidBrush brush(Gdiplus::Color(255, 0, 0, 0));
            g.DrawString(elems[i].c_str(), (INT)elems[i].size(), &font,
                         Gdiplus::RectF(0, 0, (float)cellW, (float)cellH), &fmt, &brush);
            g.Flush();
            Image ci = bitmap_to_image(bmp);
            for (int y = 0; y < cellH && y < ci.h; ++y) {
                for (int x = 0; x < cellW && x < ci.w; ++x) {
                    const uint8_t* p = &ci.bgra[((size_t)y * ci.w + (size_t)x) * 4];
                    int lum = (p[0] + p[1] + p[2]) / 3;
                    put_black(cx + x, cy + y, lum < 128);
                }
            }
        }
    } else {
        std::wstring text;
        for (const auto& e : elems) text += e;
        int lo = 8, hi = 128;
        std::vector<uint8_t> best;
        int bw = 0, bh = 0;
        for (int it = 0; it < 12; ++it) {
            int mid = (lo + hi) / 2;
            std::vector<uint8_t> ink;
            int iw = 0, ih = 0;
            bool got = render_ink(text, (float)mid, ink, iw, ih);
            if (got && iw <= kGrid && ih <= kGrid) {
                best = std::move(ink); bw = iw; bh = ih;
                lo = mid + 1;
            } else {
                hi = mid - 1;
            }
            if (lo > hi) break;
        }
        if (!best.empty()) {
            int ox = (kGrid - bw) / 2, oy = (kGrid - bh) / 2;
            for (int y = 0; y < bh; ++y) {
                for (int x = 0; x < bw; ++x) {
                    if (best[((size_t)y * bw + (size_t)x) * 4 + 3] > 16)
                        put_black(ox + x, oy + y, true);
                }
            }
        }
    }
    return out;
}

HBITMAP create_hbitmap(const std::vector<uint8_t>& bgra, int w, int h) {
    if (w <= 0 || h <= 0 || bgra.size() < (size_t)w * (size_t)h * 4) return nullptr;
    HDC hdc = GetDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(hdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (bmp && bits) std::memcpy(bits, bgra.data(), (size_t)w * (size_t)h * 4);
    return bmp;
}

}   // namespace pixel_paint
