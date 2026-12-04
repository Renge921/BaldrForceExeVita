#pragma once

#include "app_config.h"
#include <cstddef>
#include <cstdint>
#include <string>

namespace bfe {

struct GsVertex {
    float    x = 0.0f;
    float    y = 0.0f;
    float    z = 0.0f;
    float    u = 0.0f;
    float    v = 0.0f;
    float    q = 1.0f;
    uint8_t  r = 128;
    uint8_t  g = 128;
    uint8_t  b = 128;
    uint8_t  a = 128;
};

struct GsBlendState {
    bool    enabled = false;
    uint8_t a = 0;   // 0=Cs, 1=Cd, 2=0
    uint8_t b = 1;   // 0=Cs, 1=Cd, 2=0
    uint8_t c = 0;   // 0=As, 1=Ad, 2=FIX
    uint8_t d = 1;   // 0=Cs, 1=Cd, 2=0
    uint8_t fix = 0; // 0..128 (0x80 = 1.0)
};

struct GsAlphaTestState {
    bool    enabled = false;
    uint8_t atst = 1; // 0=NEVER, 1=ALWAYS, 2=LESS, 3=LEQUAL, 4=EQUAL, 5=GEQUAL, 6=GREATER, 7=NOTEQUAL
    uint8_t aref = 0;
    uint8_t afail = 0;
};

struct GsDepthTestState {
    bool    enabled = false;
    uint8_t ztst = 1; // 0=NEVER, 1=ALWAYS, 2=GEQUAL, 3=GREATER
    bool    zwrite = true;
};

struct RendererPerfStats {
    double avg_wait_ms   = 0.0;
    double avg_render_ms = 0.0;
    uint32_t avg_cmds    = 0;
};

// Abstract renderer interface: implemented by Linux OpenGL (GlRenderer),
// SoftwareRenderer (headless fallback), and future PS Vita GXM (GxmRenderer).
class IRenderer {
public:
    virtual ~IRenderer() = default;

    virtual const char* backend_name() const = 0;
    virtual bool init(int width, int height, bool headless) = 0;
    virtual void shutdown() = 0;

    virtual void begin_frame() = 0;
    virtual void end_frame() = 0;
    virtual void end_frame_with_pacing(int extra_vsyncs) {
        (void)extra_vsyncs;
        end_frame();
    }
    virtual bool supports_yuv420_present() const { return false; }
    virtual void present_yuv420_frame(const uint8_t* /*y*/, const uint8_t* /*cb*/, const uint8_t* /*cr*/,
                                      int /*width*/, int /*height*/,
                                      bool /*interlaced*/ = false, bool /*top_field_first*/ = true) {}
    virtual void present_rgba_frame(const uint32_t* rgba8, int width, int height) {
        if (!rgba8 || width <= 0 || height <= 0) return;
        constexpr uint64_t kMovieTexKey = 0xBEEF000000000001ull;
        begin_frame();
        clear(0, 0, 0, 255);
        GsBlendState b{};
        GsAlphaTestState at{};
        GsDepthTestState dt{};
        dt.enabled = false;
        dt.zwrite = false;
        set_scissor(0, 0, 640, 448);
        set_blend(b);
        set_alpha_test(at);
        set_depth_test(dt);
        upload_texture(kMovieTexKey, width, height, rgba8);
        GsVertex v[6]{};
        auto set_v = [&](int i, float x, float y, float u, float tv) {
            v[i].x = x; v[i].y = y; v[i].z = 0.5f;
            v[i].u = u; v[i].v = tv; v[i].q = 1.0f;
            v[i].r = 128; v[i].g = 128; v[i].b = 128; v[i].a = 128;
        };
        set_v(0, 0.0f,   0.0f,   0.0f, 0.0f);
        set_v(1, 640.0f, 0.0f,   1.0f, 0.0f);
        set_v(2, 640.0f, 448.0f, 1.0f, 1.0f);
        set_v(3, 0.0f,   0.0f,   0.0f, 0.0f);
        set_v(4, 640.0f, 448.0f, 1.0f, 1.0f);
        set_v(5, 0.0f,   448.0f, 0.0f, 1.0f);
        draw_triangles(v, 6, kMovieTexKey, true, false);
        end_frame();
    }
    virtual void clear(uint8_t r, uint8_t g, uint8_t b, uint8_t a) = 0;

    virtual void set_scissor(int x0, int y0, int x1, int y1) = 0;
    virtual void set_blend(const GsBlendState& blend) = 0;
    virtual void set_alpha_test(const GsAlphaTestState& atest) = 0;
    virtual void set_depth_test(const GsDepthTestState& dtest) = 0;

    virtual void upload_texture(uint64_t key, int width, int height, const uint32_t* rgba8) = 0;
    virtual bool has_texture(uint64_t /*key*/) const { return true; }
    virtual void draw_triangles(const GsVertex* verts, size_t count,
                                uint64_t tex_key, bool textured, bool modulate) = 0;

    virtual bool save_png(const std::string& path) = 0;
    virtual bool pump_events() = 0;
    virtual bool consume_perf_stats(RendererPerfStats& /*out*/) { return false; }

    // Display mode, ADV scroll, battle widescreen, wallpaper & overlay UI hooks
    virtual void set_display_config(const DisplayConfig& /*disp*/, const AppConfig& /*cfg*/) {}
    virtual void set_wallpaper(int /*width*/, int /*height*/, const uint32_t* /*rgba8*/) {}
};

// Factory helpers
IRenderer* create_software_renderer();
IRenderer* create_null_renderer();
#if defined(BFE_ENABLE_GL) && BFE_ENABLE_GL
IRenderer* create_gl_renderer();
#endif
#if defined(BFE_ENABLE_GXM) && BFE_ENABLE_GXM
IRenderer* create_gxm_renderer();
#endif

} // namespace bfe
