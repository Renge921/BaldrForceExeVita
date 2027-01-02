#if defined(BFE_ENABLE_GL) && BFE_ENABLE_GL

#include "renderer.h"
#include "display_transform.h"
#include "overlay_ui.h"
#include "gotf_font.h"
#include "force_crash_list.h"
#include "weapon_chart.h"
#include "png_writer.h"
#include <SDL2/SDL.h>
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace bfe {

namespace {

constexpr uint64_t kWallpaperTexKey   = 0xBEEF000000000010ull;
constexpr uint64_t kOverlayMenuKey    = 0xBEEF000000000011ull;
constexpr uint64_t kOverlayToastKey   = 0xBEEF000000000012ull;
constexpr uint64_t kOverlayConfirmKey = 0xBEEF000000000013ull;
constexpr uint64_t kOverlayChartKey   = 0xBEEF000000000014ull;

const char* kVertShaderSrc = R"(
#version 330 core
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in vec4 a_col;
uniform vec2 u_res;
out vec2 v_uv;
out vec4 v_col;
void main() {
    float nx = (a_pos.x / u_res.x) * 2.0 - 1.0;
    float ny = 1.0 - (a_pos.y / u_res.y) * 2.0;
    gl_Position = vec4(nx, ny, a_pos.z * 2.0 - 1.0, 1.0);
    v_uv = a_uv;
    v_col = a_col;
}
)";

const char* kFragShaderSrc = R"(
#version 330 core
in vec2 v_uv;
in vec4 v_col;
uniform sampler2D u_tex;
uniform int u_textured;
uniform int u_modulate;
uniform int u_atest_en;
uniform int u_atest_fn;
uniform float u_atest_ref;
out vec4 FragColor;
void main() {
    vec4 col = v_col;
    if (u_textured != 0) {
        vec4 tc = texture(u_tex, v_uv);
        if (u_modulate != 0) {
            col = clamp(tc * (v_col * 2.0), 0.0, 1.0);
        } else {
            col = tc;
        }
    }
    if (u_atest_en != 0) {
        float a = col.a * 128.0;
        bool pass = true;
        if (u_atest_fn == 0) pass = false;
        else if (u_atest_fn == 2) pass = (a <  u_atest_ref);
        else if (u_atest_fn == 3) pass = (a <= u_atest_ref);
        else if (u_atest_fn == 4) pass = (abs(a - u_atest_ref) < 0.5);
        else if (u_atest_fn == 5) pass = (a >= u_atest_ref);
        else if (u_atest_fn == 6) pass = (a >  u_atest_ref);
        else if (u_atest_fn == 7) pass = (abs(a - u_atest_ref) >= 0.5);
        if (!pass) discard;
    }
    FragColor = col;
}
)";

GLuint compile_shader(GLenum type, const char* src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetShaderInfoLog(sh, sizeof(log), nullptr, log);
        std::fprintf(stderr, "[GL] Shader compile error: %s\n", log);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

class GlRenderer final : public IRenderer {
public:
    const char* backend_name() const override { return "SDL2 + OpenGL 3.3 Core"; }

    bool init(int width, int height, bool headless) override {
        width_ = width > 0 ? width : 960;
        height_ = height > 0 ? height : 544;
        headless_ = headless;

        if (SDL_Init(SDL_INIT_VIDEO) != 0) {
            std::fprintf(stderr, "[GL] SDL_Init failed: %s\n", SDL_GetError());
            return false;
        }

        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);

        Uint32 flags = SDL_WINDOW_OPENGL | (headless ? SDL_WINDOW_HIDDEN : SDL_WINDOW_SHOWN);
        window_ = SDL_CreateWindow("BALDR FORCE EXE (960x544 Native)",
                                   SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                   width_, height_, flags);
        if (!window_) {
            std::fprintf(stderr, "[GL] SDL_CreateWindow failed: %s\n", SDL_GetError());
            SDL_Quit();
            return false;
        }

        gl_ctx_ = SDL_GL_CreateContext(window_);
        if (!gl_ctx_) {
            std::fprintf(stderr, "[GL] SDL_GL_CreateContext failed: %s\n", SDL_GetError());
            SDL_DestroyWindow(window_);
            window_ = nullptr;
            SDL_Quit();
            return false;
        }

        GLuint vs = compile_shader(GL_VERTEX_SHADER, kVertShaderSrc);
        GLuint fs = compile_shader(GL_FRAGMENT_SHADER, kFragShaderSrc);
        if (!vs || !fs) return false;
        prog_ = glCreateProgram();
        glAttachShader(prog_, vs);
        glAttachShader(prog_, fs);
        glLinkProgram(prog_);
        glDeleteShader(vs);
        glDeleteShader(fs);

        glGenVertexArrays(1, &vao_);
        glGenBuffers(1, &vbo_);
        glBindVertexArray(vao_);
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(GsVertex), reinterpret_cast<void*>(offsetof(GsVertex, x)));
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(GsVertex), reinterpret_cast<void*>(offsetof(GsVertex, u)));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(GsVertex), reinterpret_cast<void*>(offsetof(GsVertex, r)));

        glViewport(0, 0, width_, height_);
        clear(0, 0, 0, 255);
        return true;
    }

    void shutdown() override {
        for (auto& kv : tex_map_) glDeleteTextures(1, &kv.second);
        tex_map_.clear();
        if (vbo_) { glDeleteBuffers(1, &vbo_); vbo_ = 0; }
        if (vao_) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
        if (prog_) { glDeleteProgram(prog_); prog_ = 0; }
        if (gl_ctx_) { SDL_GL_DeleteContext(gl_ctx_); gl_ctx_ = nullptr; }
        if (window_) { SDL_DestroyWindow(window_); window_ = nullptr; }
        SDL_Quit();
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
        has_wallpaper_ = true;
        upload_texture(kWallpaperTexKey, width, height, rgba8);
    }

    void begin_frame() override {
        adv_ui_started_ = false;
        frame_has_draws_ = false;
        frame_disp_cfg_ = disp_cfg_;
    }

    void draw_overlay_if_needed() {
        if (disp_cfg_.overlay.chart_open) {
            OverlayUiCanvas::render_weapon_chart(disp_cfg_.overlay, global_weapon_chart_data(),
                                                 global_gotf_font(), chart_rgba_);
            upload_texture(kOverlayChartKey, OverlayUiCanvas::kChartW, OverlayUiCanvas::kChartH, chart_rgba_.data());
            float cx = (static_cast<float>(width_) - OverlayUiCanvas::kChartW) * 0.5f;
            float cy = (static_cast<float>(height_) - OverlayUiCanvas::kChartH) * 0.5f;
            draw_native_quad(cx, cy, cx + OverlayUiCanvas::kChartW, cy + OverlayUiCanvas::kChartH,
                             kOverlayChartKey, true);
        } else if (disp_cfg_.overlay.fc_list_open) {
            OverlayUiCanvas::render_force_crash_list(disp_cfg_.overlay, global_force_crash_list_data(),
                                                     global_gotf_font(), chart_rgba_);
            upload_texture(kOverlayChartKey, OverlayUiCanvas::kChartW, OverlayUiCanvas::kChartH, chart_rgba_.data());
            float cx = (static_cast<float>(width_) - OverlayUiCanvas::kChartW) * 0.5f;
            float cy = (static_cast<float>(height_) - OverlayUiCanvas::kChartH) * 0.5f;
            draw_native_quad(cx, cy, cx + OverlayUiCanvas::kChartW, cy + OverlayUiCanvas::kChartH,
                             kOverlayChartKey, true);
        } else if (disp_cfg_.overlay.open) {
            OverlayUiCanvas::render_menu(disp_cfg_, app_cfg_, menu_rgba_);
            upload_texture(kOverlayMenuKey, OverlayUiCanvas::kMenuW, OverlayUiCanvas::kMenuH, menu_rgba_.data());
            float mx = (static_cast<float>(width_) - OverlayUiCanvas::kMenuW) * 0.5f;
            float my = (static_cast<float>(height_) - OverlayUiCanvas::kMenuH) * 0.5f;
            draw_native_quad(mx, my, mx + OverlayUiCanvas::kMenuW, my + OverlayUiCanvas::kMenuH,
                             kOverlayMenuKey, true);
        }
        if (disp_cfg_.overlay.confirm_open) {
            OverlayUiCanvas::render_confirm(disp_cfg_.overlay, confirm_rgba_);
            upload_texture(kOverlayConfirmKey, OverlayUiCanvas::kConfirmW, OverlayUiCanvas::kConfirmH, confirm_rgba_.data());
            float cx = (static_cast<float>(width_) - OverlayUiCanvas::kConfirmW) * 0.5f;
            float cy = (static_cast<float>(height_) - OverlayUiCanvas::kConfirmH) * 0.5f;
            draw_native_quad(cx, cy, cx + OverlayUiCanvas::kConfirmW, cy + OverlayUiCanvas::kConfirmH,
                             kOverlayConfirmKey, true);
        }
        if (disp_cfg_.overlay.toast_frames > 0 && !disp_cfg_.overlay.toast_text.empty()) {
            if (disp_cfg_.overlay.toast_text != cached_toast_text_) {
                cached_toast_text_ = disp_cfg_.overlay.toast_text;
                OverlayUiCanvas::render_toast(cached_toast_text_, toast_rgba_);
                upload_texture(kOverlayToastKey, OverlayUiCanvas::kToastW, OverlayUiCanvas::kToastH, toast_rgba_.data());
            }
            float tx = (static_cast<float>(width_) - OverlayUiCanvas::kToastW) * 0.5f;
            float ty = 14.0f;
            draw_native_quad(tx, ty, tx + OverlayUiCanvas::kToastW, ty + OverlayUiCanvas::kToastH,
                             kOverlayToastKey, true);
        }
    }

    void end_frame() override {
        if (!frame_has_draws_ && has_presented_frame_) {
            return;
        }
        if (frame_has_draws_) has_presented_frame_ = true;
        draw_overlay_if_needed();
        if (window_ && !headless_) {
            SDL_GL_SwapWindow(window_);
        }
    }

    void end_frame_with_pacing(int extra_vsyncs) override {
        if (!frame_has_draws_ && has_presented_frame_) {
            return;
        }
        if (frame_has_draws_) has_presented_frame_ = true;
        draw_overlay_if_needed();
        if (window_ && !headless_) {
            int total = 1 + std::max(0, extra_vsyncs);
            for (int i = 0; i < total; ++i) {
                SDL_GL_SwapWindow(window_);
            }
        }
    }

    void clear(uint8_t r, uint8_t g, uint8_t b, uint8_t a) override {
        glDisable(GL_SCISSOR_TEST);
        glDepthMask(GL_TRUE);
        glClearDepth(0.0);
        glClearColor(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }

    void set_scissor(int x0, int y0, int x1, int y1) override {
        sc_x0_ = x0; sc_y0_ = y0; sc_x1_ = x1; sc_y1_ = y1;
        glDisable(GL_SCISSOR_TEST);
    }

    void set_blend(const GsBlendState& blend) override {
        if (blend.enabled) {
            glEnable(GL_BLEND);
            if (blend.b == 2 && blend.d == 1) {
                GLenum src_rgb = (blend.c == 1) ? GL_DST_ALPHA : GL_SRC_ALPHA;
                glBlendFuncSeparate(src_rgb, GL_ONE, GL_ONE, GL_ZERO);
            } else {
                glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
            }
        } else {
            glDisable(GL_BLEND);
        }
    }

    void set_alpha_test(const GsAlphaTestState& atest) override { atest_ = atest; }

    void set_depth_test(const GsDepthTestState& dtest) override {
        if (dtest.enabled && dtest.ztst >= 2) {
            glEnable(GL_DEPTH_TEST);
            glDepthFunc(dtest.ztst == 2 ? GL_GEQUAL : GL_GREATER);
        } else {
            glDisable(GL_DEPTH_TEST);
        }
        glDepthMask(dtest.zwrite ? GL_TRUE : GL_FALSE);
    }

    void upload_texture(uint64_t key, int width, int height, const uint32_t* rgba8) override {
        GLuint tid = 0;
        auto it = tex_map_.find(key);
        if (it != tex_map_.end()) {
            tid = it->second;
        } else {
            glGenTextures(1, &tid);
            tex_map_[key] = tid;
        }
        glBindTexture(GL_TEXTURE_2D, tid);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba8);
    }

    bool has_texture(uint64_t key) const override {
        return tex_map_.find(key) != tex_map_.end();
    }

    void draw_triangles(const GsVertex* verts, size_t count,
                        uint64_t tex_key, bool textured, bool modulate) override {
        if (!frame_has_draws_) {
            frame_has_draws_ = true;
            clear(0, 0, 0, 255);
            if (has_wallpaper_ && should_draw_wallpaper(width_, height_, frame_disp_cfg_)) {
                draw_native_quad(0.0f, 0.0f, static_cast<float>(width_), static_cast<float>(height_),
                                 kWallpaperTexKey, false);
            }
        }
        bool is_bg = is_adv_wide_bg_layer(verts, count, textured, frame_disp_cfg_, adv_ui_started_);
        ScreenTransform2D tr = compute_screen_transform(width_, height_, frame_disp_cfg_, is_bg);

        xform_verts_.resize(count);
        for (size_t i = 0; i < count; ++i) {
            xform_verts_[i] = verts[i];
            xform_verts_[i].x = verts[i].x * tr.sx + tr.ox;
            xform_verts_[i].y = verts[i].y * tr.sy + tr.oy;
            if (xform_verts_[i].z < 0.0f) xform_verts_[i].z = 0.0f;
        }

        // Apply scissor mapped to output space
        int sx0 = std::clamp(static_cast<int>(sc_x0_ * tr.sx + tr.ox), 0, width_ - 1);
        int sy0 = std::clamp(static_cast<int>(sc_y0_ * tr.sy + tr.oy), 0, height_ - 1);
        int sx1 = std::clamp(static_cast<int>((sc_x1_ + 1) * tr.sx + tr.ox), sx0, width_);
        int sy1 = std::clamp(static_cast<int>((sc_y1_ + 1) * tr.sy + tr.oy), sy0, height_);
        if (is_bg) {
            sx0 = 0; sy0 = 0; sx1 = width_; sy1 = height_;
        }
        glEnable(GL_SCISSOR_TEST);
        glScissor(sx0, height_ - sy1, std::max(0, sx1 - sx0), std::max(0, sy1 - sy0));

        submit_native_triangles(xform_verts_.data(), count, tex_key, textured, modulate);
    }

    bool save_png(const std::string& path) override {
        std::vector<uint8_t> buf(static_cast<size_t>(width_) * static_cast<size_t>(height_) * 4u);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, width_, height_, GL_RGBA, GL_UNSIGNED_BYTE, buf.data());
        size_t row = static_cast<size_t>(width_) * 4u;
        std::vector<uint8_t> flipped(buf.size());
        for (int y = 0; y < height_; ++y) {
            std::memcpy(flipped.data() + static_cast<size_t>(y) * row,
                        buf.data() + static_cast<size_t>(height_ - 1 - y) * row, row);
        }
        for (size_t i = 3; i < flipped.size(); i += 4) flipped[i] = 255;
        return write_rgba8_png(path, width_, height_, flipped.data());
    }

    bool pump_events() override {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) return false;
        }
        return true;
    }

private:
    int width_ = 960;
    int height_ = 544;
    bool headless_ = true;
    int sc_x0_ = 0, sc_y0_ = 0, sc_x1_ = 639, sc_y1_ = 447;
    SDL_Window* window_ = nullptr;
    SDL_GLContext gl_ctx_ = nullptr;
    GLuint prog_ = 0;
    GLuint vao_ = 0;
    GLuint vbo_ = 0;
    GsAlphaTestState atest_{};
    DisplayConfig disp_cfg_{};
    DisplayConfig frame_disp_cfg_{};
    bool frame_has_draws_ = false;
    bool has_presented_frame_ = false;
    AppConfig app_cfg_{};
    bool adv_ui_started_ = false;
    bool has_wallpaper_ = false;
    std::string cached_toast_text_;
    std::vector<uint32_t> menu_rgba_;
    std::vector<uint32_t> confirm_rgba_;
    std::vector<uint32_t> chart_rgba_;
    std::vector<uint32_t> toast_rgba_;
    std::vector<GsVertex> xform_verts_;
    std::unordered_map<uint64_t, GLuint> tex_map_;

    void submit_native_triangles(const GsVertex* verts, size_t count,
                                 uint64_t tex_key, bool textured, bool modulate) {
        glUseProgram(prog_);
        glUniform2f(glGetUniformLocation(prog_, "u_res"),
                    static_cast<float>(width_), static_cast<float>(height_));
        glUniform1i(glGetUniformLocation(prog_, "u_textured"), textured ? 1 : 0);
        glUniform1i(glGetUniformLocation(prog_, "u_modulate"), modulate ? 1 : 0);
        glUniform1i(glGetUniformLocation(prog_, "u_atest_en"), atest_.enabled ? 1 : 0);
        glUniform1i(glGetUniformLocation(prog_, "u_atest_fn"), atest_.atst);
        glUniform1f(glGetUniformLocation(prog_, "u_atest_ref"), static_cast<float>(atest_.aref));

        if (textured) {
            auto it = tex_map_.find(tex_key);
            if (it != tex_map_.end()) {
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, it->second);
                glUniform1i(glGetUniformLocation(prog_, "u_tex"), 0);
            }
        }

        glBindVertexArray(vao_);
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(count * sizeof(GsVertex)), verts, GL_STREAM_DRAW);
        glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(count));
    }

    void draw_native_quad(float x0, float y0, float x1, float y1, uint64_t tex_key, bool alpha_blend) {
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
        if (alpha_blend) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        } else {
            glDisable(GL_BLEND);
        }
        GsAlphaTestState saved_at = atest_;
        atest_.enabled = false;
        GsVertex q[6] = {
            { x0, y0, 0.0f, 0.0f, 0.0f, 1.0f, 128, 128, 128, 128 },
            { x1, y0, 0.0f, 1.0f, 0.0f, 1.0f, 128, 128, 128, 128 },
            { x1, y1, 0.0f, 1.0f, 1.0f, 1.0f, 128, 128, 128, 128 },
            { x0, y0, 0.0f, 0.0f, 0.0f, 1.0f, 128, 128, 128, 128 },
            { x1, y1, 0.0f, 1.0f, 1.0f, 1.0f, 128, 128, 128, 128 },
            { x0, y1, 0.0f, 0.0f, 1.0f, 1.0f, 128, 128, 128, 128 },
        };
        submit_native_triangles(q, 6, tex_key, true, false);
        atest_ = saved_at;
    }
};

} // namespace

IRenderer* create_gl_renderer() {
    return new GlRenderer();
}

} // namespace bfe

#endif // BFE_ENABLE_GL
