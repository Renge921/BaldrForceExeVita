#include "renderer.h"
#include "display_transform.h"
#include "overlay_ui.h"
#include "gotf_font.h"
#include "force_crash_list.h"
#include "weapon_chart.h"
#include "png_writer.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bfe {

namespace {

struct SwTexture {
    int width = 0;
    int height = 0;
    std::vector<uint32_t> pixels;
};

class SoftwareRenderer final : public IRenderer {
public:
    const char* backend_name() const override { return "Software (CPU RGBA8)"; }

    bool init(int width, int height, bool /*headless*/) override {
        width_ = width;
        height_ = height;
        color_.assign(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 0);
        depth_.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 0.0f);
        sc_x0_ = 0; sc_y0_ = 0; sc_x1_ = width - 1; sc_y1_ = height - 1;
        clear(0, 0, 0, 255);
        return true;
    }

    void shutdown() override {
        textures_.clear();
        color_.clear();
        depth_.clear();
    }

    void set_display_config(const DisplayConfig& disp, const AppConfig& cfg) override {
        disp_cfg_ = disp;
        app_cfg_ = cfg;
        if (!frame_has_draws_) {
            frame_disp_cfg_ = disp;
        }
    }

    void set_wallpaper(int width, int height, const uint32_t* rgba8) override {
        if (!rgba8 || width <= 0 || height <= 0) return;
        SwTexture tex;
        tex.width = width;
        tex.height = height;
        tex.pixels.assign(rgba8, rgba8 + static_cast<size_t>(width) * static_cast<size_t>(height));
        textures_[kWallpaperTexKey_] = std::move(tex);
        has_wallpaper_ = true;
    }

    void begin_frame() override {
        adv_ui_started_ = false;
        frame_has_draws_ = false;
        frame_disp_cfg_ = disp_cfg_;
    }

    void end_frame() override {
        // Preserve previous displayed frame when VSync is called with zero game draws
        // (e.g., 1-2 frame ALLPAC loads during character stand expression/pose changes).
        if (!frame_has_draws_ && !presented_color_.empty()) {
            return;
        }
        if (width_ != 640 || height_ != 448) {
            if (has_wallpaper_ && should_draw_wallpaper(width_, height_, frame_disp_cfg_)) {
                const float content_w = std::min(static_cast<float>(width_), static_cast<float>(height_) * (4.0f / 3.0f));
                const float ox = (static_cast<float>(width_) - content_w) * 0.5f;
                const float u_l = ox / static_cast<float>(width_);
                const float u_r = (static_cast<float>(width_) - ox) / static_cast<float>(width_);
                draw_native_quad(0.0f, 0.0f, ox, static_cast<float>(height_),
                                 0.0f, 0.0f, u_l, 1.0f, kWallpaperTexKey_, false);
                draw_native_quad(static_cast<float>(width_) - ox, 0.0f, static_cast<float>(width_), static_cast<float>(height_),
                                 u_r, 0.0f, 1.0f, 1.0f, kWallpaperTexKey_, false);
            }
            if (disp_cfg_.overlay.chart_open) {
                OverlayUiCanvas::render_weapon_chart(disp_cfg_.overlay, global_weapon_chart_data(),
                                                     global_gotf_font(), chart_rgba_);
                upload_texture(kOverlayChartKey_, OverlayUiCanvas::kChartW, OverlayUiCanvas::kChartH, chart_rgba_.data());
                float cx = (static_cast<float>(width_) - OverlayUiCanvas::kChartW) * 0.5f;
                float cy = (static_cast<float>(height_) - OverlayUiCanvas::kChartH) * 0.5f;
                draw_native_quad(cx, cy, cx + OverlayUiCanvas::kChartW, cy + OverlayUiCanvas::kChartH,
                                 0.0f, 0.0f, 1.0f, 1.0f, kOverlayChartKey_, true);
            } else if (disp_cfg_.overlay.fc_list_open) {
                OverlayUiCanvas::render_force_crash_list(disp_cfg_.overlay, global_force_crash_list_data(),
                                                         global_gotf_font(), chart_rgba_);
                upload_texture(kOverlayChartKey_, OverlayUiCanvas::kChartW, OverlayUiCanvas::kChartH, chart_rgba_.data());
                float cx = (static_cast<float>(width_) - OverlayUiCanvas::kChartW) * 0.5f;
                float cy = (static_cast<float>(height_) - OverlayUiCanvas::kChartH) * 0.5f;
                draw_native_quad(cx, cy, cx + OverlayUiCanvas::kChartW, cy + OverlayUiCanvas::kChartH,
                                 0.0f, 0.0f, 1.0f, 1.0f, kOverlayChartKey_, true);
            } else if (disp_cfg_.overlay.open) {
                OverlayUiCanvas::render_menu(disp_cfg_, app_cfg_, menu_rgba_);
                upload_texture(kOverlayMenuKey_, OverlayUiCanvas::kMenuW, OverlayUiCanvas::kMenuH, menu_rgba_.data());
                float mx = (static_cast<float>(width_) - OverlayUiCanvas::kMenuW) * 0.5f;
                float my = (static_cast<float>(height_) - OverlayUiCanvas::kMenuH) * 0.5f;
                draw_native_quad(mx, my, mx + OverlayUiCanvas::kMenuW, my + OverlayUiCanvas::kMenuH,
                                 0.0f, 0.0f, 1.0f, 1.0f, kOverlayMenuKey_, true);
            }
            if (disp_cfg_.overlay.confirm_open) {
                OverlayUiCanvas::render_confirm(disp_cfg_.overlay, confirm_rgba_);
                upload_texture(kOverlayConfirmKey_, OverlayUiCanvas::kConfirmW, OverlayUiCanvas::kConfirmH, confirm_rgba_.data());
                float cx = (static_cast<float>(width_) - OverlayUiCanvas::kConfirmW) * 0.5f;
                float cy = (static_cast<float>(height_) - OverlayUiCanvas::kConfirmH) * 0.5f;
                draw_native_quad(cx, cy, cx + OverlayUiCanvas::kConfirmW, cy + OverlayUiCanvas::kConfirmH,
                                 0.0f, 0.0f, 1.0f, 1.0f, kOverlayConfirmKey_, true);
            }
            if (disp_cfg_.overlay.toast_frames > 0 && !disp_cfg_.overlay.toast_text.empty()) {
                OverlayUiCanvas::render_toast(disp_cfg_.overlay.toast_text, toast_rgba_);
                upload_texture(kOverlayToastKey_, OverlayUiCanvas::kToastW, OverlayUiCanvas::kToastH, toast_rgba_.data());
                float tx = (static_cast<float>(width_) - OverlayUiCanvas::kToastW) * 0.5f;
                float ty = 14.0f;
                draw_native_quad(tx, ty, tx + OverlayUiCanvas::kToastW, ty + OverlayUiCanvas::kToastH,
                                 0.0f, 0.0f, 1.0f, 1.0f, kOverlayToastKey_, true);
            }
        }
        presented_color_ = color_;
    }

    void clear(uint8_t r, uint8_t g, uint8_t b, uint8_t a) override {
        for (size_t i = 0; i < color_.size(); i += 4) {
            color_[i + 0] = r;
            color_[i + 1] = g;
            color_[i + 2] = b;
            color_[i + 3] = a;
        }
        std::fill(depth_.begin(), depth_.end(), 0.0f);
    }

    void set_scissor(int x0, int y0, int x1, int y1) override {
        raw_sc_x0_ = x0; raw_sc_y0_ = y0; raw_sc_x1_ = x1; raw_sc_y1_ = y1;
        sc_x0_ = std::clamp(x0, 0, width_ - 1);
        sc_y0_ = std::clamp(y0, 0, height_ - 1);
        sc_x1_ = std::clamp(x1, 0, width_ - 1);
        sc_y1_ = std::clamp(y1, 0, height_ - 1);
    }

    void set_blend(const GsBlendState& blend) override { blend_ = blend; }
    void set_alpha_test(const GsAlphaTestState& atest) override { atest_ = atest; }
    void set_depth_test(const GsDepthTestState& dtest) override { dtest_ = dtest; }

    void upload_texture(uint64_t key, int width, int height, const uint32_t* rgba8) override {
        SwTexture tex;
        tex.width = width;
        tex.height = height;
        tex.pixels.assign(rgba8, rgba8 + static_cast<size_t>(width) * static_cast<size_t>(height));
        textures_[key] = std::move(tex);
    }

    bool has_texture(uint64_t key) const override {
        return textures_.find(key) != textures_.end();
    }

    void draw_triangles(const GsVertex* verts, size_t count,
                        uint64_t tex_key, bool textured, bool modulate) override {
        const SwTexture* tex = nullptr;
        if (textured) {
            auto it = textures_.find(tex_key);
            if (it != textures_.end()) tex = &it->second;
        }
        if (!frame_has_draws_) {
            frame_has_draws_ = true;
            if (width_ != 640 || height_ != 448) {
                clear(0, 0, 0, 255);
                if (has_wallpaper_ && should_draw_wallpaper(width_, height_, frame_disp_cfg_)) {
                    draw_native_quad(0.0f, 0.0f, static_cast<float>(width_), static_cast<float>(height_),
                                     0.0f, 0.0f, 1.0f, 1.0f, kWallpaperTexKey_, false);
                }
            }
        }
        bool is_bg = is_adv_wide_bg_layer(verts, count, textured, frame_disp_cfg_, adv_ui_started_);
        ScreenTransform2D tr = compute_screen_transform(width_, height_, frame_disp_cfg_, is_bg);
        int saved_x0 = sc_x0_, saved_y0 = sc_y0_, saved_x1 = sc_x1_, saved_y1 = sc_y1_;
        if (width_ != 640 || height_ != 448) {
            if (is_bg) {
                sc_x0_ = 0; sc_y0_ = 0; sc_x1_ = width_ - 1; sc_y1_ = height_ - 1;
            } else {
                sc_x0_ = std::clamp(static_cast<int>(raw_sc_x0_ * tr.sx + tr.ox), 0, width_ - 1);
                sc_y0_ = std::clamp(static_cast<int>(raw_sc_y0_ * tr.sy + tr.oy), 0, height_ - 1);
                sc_x1_ = std::clamp(static_cast<int>(raw_sc_x1_ * tr.sx + tr.ox), sc_x0_, width_ - 1);
                sc_y1_ = std::clamp(static_cast<int>(raw_sc_y1_ * tr.sy + tr.oy), sc_y0_, height_ - 1);
            }
        }
        for (size_t i = 0; i + 2 < count; i += 3) {
            GsVertex a = verts[i], b = verts[i + 1], c = verts[i + 2];
            a.x = a.x * tr.sx + tr.ox; a.y = a.y * tr.sy + tr.oy; if (a.z < 0.0f) a.z = 0.0f;
            b.x = b.x * tr.sx + tr.ox; b.y = b.y * tr.sy + tr.oy; if (b.z < 0.0f) b.z = 0.0f;
            c.x = c.x * tr.sx + tr.ox; c.y = c.y * tr.sy + tr.oy; if (c.z < 0.0f) c.z = 0.0f;
            raster_triangle(a, b, c, tex, modulate);
        }
        sc_x0_ = saved_x0; sc_y0_ = saved_y0; sc_x1_ = saved_x1; sc_y1_ = saved_y1;
    }

    bool save_png(const std::string& path) override {
        // Force output alpha to 255 for clean viewing in standard PNG viewers
        std::vector<uint8_t> out = presented_color_.empty() ? color_ : presented_color_;
        for (size_t i = 3; i < out.size(); i += 4) out[i] = 255;
        return write_rgba8_png(path, width_, height_, out.data());
    }

    bool pump_events() override { return true; }

private:
    static constexpr uint64_t kWallpaperTexKey_   = 0xBEEF000000000010ull;
    static constexpr uint64_t kOverlayMenuKey_    = 0xBEEF000000000011ull;
    static constexpr uint64_t kOverlayToastKey_   = 0xBEEF000000000012ull;
    static constexpr uint64_t kOverlayConfirmKey_ = 0xBEEF000000000013ull;
    static constexpr uint64_t kOverlayChartKey_   = 0xBEEF000000000014ull;

    int width_ = 640;
    int height_ = 448;
    int raw_sc_x0_ = 0, raw_sc_y0_ = 0, raw_sc_x1_ = 639, raw_sc_y1_ = 447;
    bool adv_ui_started_ = false;
    int sc_x0_ = 0, sc_y0_ = 0, sc_x1_ = 639, sc_y1_ = 447;
    GsBlendState blend_{};
    GsAlphaTestState atest_{};
    GsDepthTestState dtest_{};
    DisplayConfig disp_cfg_{};
    DisplayConfig frame_disp_cfg_{};
    bool frame_has_draws_ = false;
    AppConfig app_cfg_{};
    bool has_wallpaper_ = false;
    std::vector<uint32_t> menu_rgba_;
    std::vector<uint32_t> confirm_rgba_;
    std::vector<uint32_t> chart_rgba_;
    std::vector<uint32_t> toast_rgba_;
    std::vector<uint8_t> color_;
    std::vector<uint8_t> presented_color_;
    std::vector<float> depth_;
    std::unordered_map<uint64_t, SwTexture> textures_;

    void draw_native_quad(float x0, float y0, float x1, float y1,
                          float u0, float v0, float u1, float v1,
                          uint64_t tex_key, bool alpha_blend) {
        auto it = textures_.find(tex_key);
        if (it == textures_.end()) return;
        auto saved_blend = blend_;
        auto saved_at = atest_;
        auto saved_dt = dtest_;
        int sx0 = sc_x0_, sy0 = sc_y0_, sx1 = sc_x1_, sy1 = sc_y1_;
        sc_x0_ = 0; sc_y0_ = 0; sc_x1_ = width_ - 1; sc_y1_ = height_ - 1;
        blend_ = GsBlendState{};
        blend_.enabled = alpha_blend;
        blend_.a = 0; blend_.b = 1; blend_.c = 0; blend_.d = 1;
        atest_ = GsAlphaTestState{};
        dtest_ = GsDepthTestState{};
        dtest_.enabled = false;
        dtest_.zwrite = false;
        GsVertex tl{ x0, y0, 0.0f, u0, v0, 1.0f, 128, 128, 128, 128 };
        GsVertex tr{ x1, y0, 0.0f, u1, v0, 1.0f, 128, 128, 128, 128 };
        GsVertex bl{ x0, y1, 0.0f, u0, v1, 1.0f, 128, 128, 128, 128 };
        GsVertex br{ x1, y1, 0.0f, u1, v1, 1.0f, 128, 128, 128, 128 };
        raster_triangle(tl, tr, br, &it->second, false);
        raster_triangle(tl, br, bl, &it->second, false);
        blend_ = saved_blend;
        atest_ = saved_at;
        dtest_ = saved_dt;
        sc_x0_ = sx0; sc_y0_ = sy0; sc_x1_ = sx1; sc_y1_ = sy1;
    }

    static inline float edge(float ax, float ay, float bx, float by, float cx, float cy) {
        return (cx - ax) * (by - ay) - (cy - ay) * (bx - ax);
    }

    inline bool pass_alpha_test(uint8_t a_ps2) const {
        if (!atest_.enabled) return true;
        switch (atest_.atst) {
            case 0: return false;
            case 1: return true;
            case 2: return a_ps2 <  atest_.aref;
            case 3: return a_ps2 <= atest_.aref;
            case 4: return a_ps2 == atest_.aref;
            case 5: return a_ps2 >= atest_.aref;
            case 6: return a_ps2 >  atest_.aref;
            case 7: return a_ps2 != atest_.aref;
            default: return true;
        }
    }

    inline bool pass_depth_test(float z, float zb) const {
        if (!dtest_.enabled) return true;
        switch (dtest_.ztst) {
            case 0: return false;
            case 1: return true;
            case 2: return z >= zb;
            case 3: return z >  zb;
            default: return true;
        }
    }

    void raster_triangle(const GsVertex& v0, const GsVertex& v1, const GsVertex& v2,
                         const SwTexture* tex, bool modulate) {
        float area = edge(v0.x, v0.y, v1.x, v1.y, v2.x, v2.y);
        if (std::fabs(area) < 1e-4f) return;

        // Ensure positive winding
        const GsVertex *a = &v0, *b = &v1, *c = &v2;
        if (area < 0.0f) {
            std::swap(b, c);
            area = -area;
        }
        float inv_area = 1.0f / area;

        int min_x = std::max(sc_x0_, static_cast<int>(std::floor(std::min({ a->x, b->x, c->x }))));
        int max_x = std::min(sc_x1_, static_cast<int>(std::ceil(std::max({ a->x, b->x, c->x }))));
        int min_y = std::max(sc_y0_, static_cast<int>(std::floor(std::min({ a->y, b->y, c->y }))));
        int max_y = std::min(sc_y1_, static_cast<int>(std::ceil(std::max({ a->y, b->y, c->y }))));
        if (min_x > max_x || min_y > max_y) return;

        for (int y = min_y; y <= max_y; ++y) {
            float py = static_cast<float>(y) + 0.5f;
            for (int x = min_x; x <= max_x; ++x) {
                float px = static_cast<float>(x) + 0.5f;
                float w0 = edge(b->x, b->y, c->x, c->y, px, py);
                float w1 = edge(c->x, c->y, a->x, a->y, px, py);
                float w2 = edge(a->x, a->y, b->x, b->y, px, py);
                if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;

                w0 *= inv_area;
                w1 *= inv_area;
                w2 *= inv_area;

                float z = w0 * a->z + w1 * b->z + w2 * c->z;
                size_t pidx = static_cast<size_t>(y) * static_cast<size_t>(width_) + static_cast<size_t>(x);
                if (!pass_depth_test(z, depth_[pidx])) continue;

                int vr = static_cast<int>(w0 * a->r + w1 * b->r + w2 * c->r);
                int vg = static_cast<int>(w0 * a->g + w1 * b->g + w2 * c->g);
                int vb = static_cast<int>(w0 * a->b + w1 * b->b + w2 * c->b);
                int va = static_cast<int>(w0 * a->a + w1 * b->a + w2 * c->a);

                int sr = vr, sg = vg, sb = vb, sa_ps2 = va;
                if (tex && tex->width > 0 && tex->height > 0) {
                    float u = w0 * a->u + w1 * b->u + w2 * c->u;
                    float v = w0 * a->v + w1 * b->v + w2 * c->v;
                    int tx = std::clamp(static_cast<int>(u * static_cast<float>(tex->width)), 0, tex->width - 1);
                    int ty = std::clamp(static_cast<int>(v * static_cast<float>(tex->height)), 0, tex->height - 1);
                    uint32_t tc = tex->pixels[static_cast<size_t>(ty) * static_cast<size_t>(tex->width) + static_cast<size_t>(tx)];
                    int tr = static_cast<int>(tc & 0xFFu);
                    int tg = static_cast<int>((tc >> 8) & 0xFFu);
                    int tb = static_cast<int>((tc >> 16) & 0xFFu);
                    int ta = static_cast<int>((tc >> 24) & 0xFFu); // 0..255
                    int ta_ps2 = (ta + 1) >> 1; // 0..128
                    if (modulate) {
                        sr = std::min(255, (tr * vr) >> 7);
                        sg = std::min(255, (tg * vg) >> 7);
                        sb = std::min(255, (tb * vb) >> 7);
                        sa_ps2 = std::min(128, (ta_ps2 * va) >> 7);
                    } else {
                        sr = tr; sg = tg; sb = tb; sa_ps2 = ta_ps2;
                    }
                }

                if (!pass_alpha_test(static_cast<uint8_t>(std::clamp(sa_ps2, 0, 255)))) {
                    continue;
                }

                size_t cidx = pidx * 4u;
                int dr = color_[cidx + 0];
                int dg = color_[cidx + 1];
                int db = color_[cidx + 2];
                int da_ps2 = (color_[cidx + 3] + 1) >> 1;

                int out_r = sr, out_g = sg, out_b = sb;
                if (blend_.enabled) {
                    auto pick_c = [&](uint8_t sel, int sc, int dc) {
                        return (sel == 0) ? sc : (sel == 1) ? dc : 0;
                    };
                    int cf = (blend_.c == 0) ? sa_ps2 : (blend_.c == 1) ? da_ps2 : static_cast<int>(blend_.fix);
                    out_r = ((pick_c(blend_.a, sr, dr) - pick_c(blend_.b, sr, dr)) * cf) / 128 + pick_c(blend_.d, sr, dr);
                    out_g = ((pick_c(blend_.a, sg, dg) - pick_c(blend_.b, sg, dg)) * cf) / 128 + pick_c(blend_.d, sg, dg);
                    out_b = ((pick_c(blend_.a, sb, db) - pick_c(blend_.b, sb, db)) * cf) / 128 + pick_c(blend_.d, sb, db);
                }

                color_[cidx + 0] = static_cast<uint8_t>(std::clamp(out_r, 0, 255));
                color_[cidx + 1] = static_cast<uint8_t>(std::clamp(out_g, 0, 255));
                color_[cidx + 2] = static_cast<uint8_t>(std::clamp(out_b, 0, 255));
                color_[cidx + 3] = static_cast<uint8_t>(std::clamp(sa_ps2 * 2, 0, 255));
                if (dtest_.zwrite) {
                    depth_[pidx] = z;
                }
            }
        }
    }
};

class NullRenderer final : public IRenderer {
public:
    const char* backend_name() const override { return "Null (Benchmark)"; }
    bool init(int, int, bool) override { return true; }
    void shutdown() override { keys_.clear(); }
    void begin_frame() override {}
    void end_frame() override {}
    void clear(uint8_t, uint8_t, uint8_t, uint8_t) override {}
    void set_scissor(int, int, int, int) override {}
    void set_blend(const GsBlendState&) override {}
    void set_alpha_test(const GsAlphaTestState&) override {}
    void set_depth_test(const GsDepthTestState&) override {}
    void upload_texture(uint64_t key, int, int, const uint32_t*) override {
        if (keys_.size() > 4096) keys_.clear();
        keys_.insert(key);
    }
    bool has_texture(uint64_t key) const override { return keys_.find(key) != keys_.end(); }
    void draw_triangles(const GsVertex*, size_t, uint64_t, bool, bool) override {}
    bool save_png(const std::string&) override { return false; }
    bool pump_events() override { return true; }
private:
    std::unordered_set<uint64_t> keys_;
};

} // namespace

IRenderer* create_software_renderer() {
    return new SoftwareRenderer();
}

IRenderer* create_null_renderer() {
    return new NullRenderer();
}

} // namespace bfe
