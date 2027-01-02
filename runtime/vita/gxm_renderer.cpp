#if defined(BFE_ENABLE_GXM) && BFE_ENABLE_GXM

#include "renderer.h"
#include "display_transform.h"
#include "battle_bg_interp.h"
#include "quad_interp.h"
#include "overlay_ui.h"
#include "gotf_font.h"
#include "force_crash_list.h"
#include "weapon_chart.h"
#include "generated_shaders.h"
#include "png_writer.h"
#include "../video/mpeg2_decoder.h"

#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bfe {

namespace {

constexpr int kVitaWidth        = 960;
constexpr int kVitaHeight       = 544;
constexpr int kVitaStride       = 960;
constexpr int kDisplayBuffers   = 3; // Triple buffering (ref/mh3-wii presentation.md)
#if BFE_HAS_COMPILED_GXM_SHADERS
constexpr uint32_t kRingVertCap = 65536; // ~2.36 MB per slot x 3 slots (~7.1 MB)
#endif

struct GxmVertex {
    float x, y, z;
    float u, v;
    float r, g, b, a;
};

struct DisplayCallbackData {
    void* addr;
};

void display_callback(const void* callback_data) {
    const auto* cb = static_cast<const DisplayCallbackData*>(callback_data);
    SceDisplayFrameBuf fb{};
    fb.size        = sizeof(SceDisplayFrameBuf);
    fb.base        = cb->addr;
    fb.pitch       = kVitaStride;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    fb.width       = kVitaWidth;
    fb.height      = kVitaHeight;
    sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    sceDisplayWaitSetFrameBuf();
}

void* gpu_alloc(SceKernelMemBlockType type, uint32_t size, uint32_t alignment,
                uint32_t attribs, SceUID* out_uid) {
    if (type == SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW) {
        size = (size + 256u * 1024u - 1u) & ~(256u * 1024u - 1u);
    } else {
        size = (size + 4095u) & ~4095u;
    }
    (void)alignment;
    SceUID uid = sceKernelAllocMemBlock("bfe_gxm", type, size, nullptr);
    if (uid < 0) return nullptr;
    void* base = nullptr;
    if (sceKernelGetMemBlockBase(uid, &base) < 0) {
        sceKernelFreeMemBlock(uid);
        return nullptr;
    }
    if (attribs != 0) {
        if (sceGxmMapMemory(base, size, static_cast<SceGxmMemoryAttribFlags>(attribs)) < 0) {
            sceKernelFreeMemBlock(uid);
            return nullptr;
        }
    }
    *out_uid = uid;
    return base;
}

void gpu_free(SceUID uid, void* base, bool mapped) {
    if (base && mapped) {
        sceGxmUnmapMemory(base);
    }
    if (uid >= 0) {
        sceKernelFreeMemBlock(uid);
    }
}

#if BFE_HAS_COMPILED_GXM_SHADERS
void* patcher_host_alloc(void*, uint32_t size) { return std::malloc(size); }
void  patcher_host_free(void*, void* mem) { std::free(mem); }
#endif

struct GxmTexEntry {
    SceUID uid = -1;
    void*  data = nullptr;
    int    width = 0;
    int    height = 0;
    SceGxmTexture gxm_tex{};
};

// O(1) flat open-addressing texture table for Core 1 GXM draw dispatch
// (eliminates std::unordered_map pointer-chasing across 2x draw passes per 30Hz battle frame).
class GxmTexTable {
public:
    static constexpr size_t kCap = 8192u; // power of 2

    struct Slot {
        uint64_t    key = 0;
        GxmTexEntry entry{};
    };

    void ensure_alloc() {
        if (!slots_) {
            slots_.reset(new (std::nothrow) Slot[kCap]());
        }
    }

    void clear() {
        if (slots_) {
            for (size_t i = 0; i < kCap; ++i) slots_[i].key = 0;
        }
        count_ = 0;
    }

    GxmTexEntry* find(uint64_t key) const {
        if (!slots_ || key == 0) return nullptr;
        size_t idx = static_cast<size_t>((key ^ (key >> 33)) & (kCap - 1u));
        for (size_t probe = 0; probe < kCap; ++probe) {
            uint64_t k = slots_[idx].key;
            if (k == key) return &slots_[idx].entry;
            if (k == 0) return nullptr;
            idx = (idx + 1u) & (kCap - 1u);
        }
        return nullptr;
    }

    GxmTexEntry* insert_or_assign(uint64_t key, const GxmTexEntry& e) {
        if (key == 0) return nullptr;
        ensure_alloc();
        if (!slots_) return nullptr;
        if (count_ >= (kCap * 3u) / 4u) clear();
        size_t idx = static_cast<size_t>((key ^ (key >> 33)) & (kCap - 1u));
        for (size_t probe = 0; probe < kCap; ++probe) {
            uint64_t k = slots_[idx].key;
            if (k == key) {
                slots_[idx].entry = e;
                return &slots_[idx].entry;
            }
            if (k == 0) {
                slots_[idx].key = key;
                slots_[idx].entry = e;
                ++count_;
                return &slots_[idx].entry;
            }
            idx = (idx + 1u) & (kCap - 1u);
        }
        return nullptr;
    }

private:
    std::unique_ptr<Slot[]> slots_;
    size_t count_ = 0;
};

struct CachedQuadInfo {
    uint64_t tex_key;
    uint32_t vtx_start;
    float    cx, cy, w, h;
    float    u0, v0, u1, v1;
    uint8_t  flags;
};

#if BFE_HAS_COMPILED_GXM_SHADERS
constexpr int kPacketSlots = 3;

struct GxmTexUploadCmd {
    uint64_t        key = 0;
    int             w = 0;
    int             h = 0;
    const uint32_t* pixels = nullptr;
    bool            reset_before = false;
};

// Chunked pixel staging buffer to prevent huge contiguous vector reallocations
// (which caused std::bad_alloc OOM crashes on PS Vita after texture arena resets).
struct GxmPixelStaging {
    static constexpr size_t kChunkPixels = 65536u; // 256 KiB per chunk
    static constexpr size_t kKeepChunks  = 4u;     // Keep up to 1 MiB pooled per slot

    std::vector<std::unique_ptr<uint32_t[]>> chunks;
    size_t cur_chunk = 0;
    size_t cur_used  = 0;
    std::vector<std::unique_ptr<uint32_t[]>> large_blocks;

    uint32_t* allocate(size_t n_pixels) {
        if (n_pixels == 0) return nullptr;
        if (n_pixels > kChunkPixels) {
            uint32_t* raw = new (std::nothrow) uint32_t[n_pixels];
            if (!raw) return nullptr;
            large_blocks.emplace_back(raw);
            return raw;
        }
        if (cur_chunk < chunks.size() && cur_used + n_pixels > kChunkPixels) {
            ++cur_chunk;
            cur_used = 0;
        }
        if (cur_chunk >= chunks.size()) {
            uint32_t* raw = new (std::nothrow) uint32_t[kChunkPixels];
            if (!raw) return nullptr;
            chunks.emplace_back(raw);
            cur_chunk = chunks.size() - 1;
            cur_used = 0;
        }
        uint32_t* dst = chunks[cur_chunk].get() + cur_used;
        cur_used += n_pixels;
        return dst;
    }

    void reset_for_next_frame() {
        cur_chunk = 0;
        cur_used  = 0;
        large_blocks.clear();
        if (chunks.size() > kKeepChunks) {
            chunks.resize(kKeepChunks);
            chunks.shrink_to_fit();
        }
    }
};

struct GxmDrawCmd {
    size_t           vtx_start = 0;
    size_t           vtx_count = 0;
    uint64_t         tex_key = 0;
    bool             textured = false;
    bool             modulate = false;
    bool             is_battle_bg = false;
    GsBlendState     blend{};
    GsAlphaTestState atest{};
    GsDepthTestState dtest{};
};

struct GxmFramePacket {
    bool reset_arena = false;
    bool has_game_draws = false;
    int  extra_vsyncs = 0;
    bool battle_cam_valid = false;
    int32_t battle_cam_x = 0;
    int32_t battle_cam_y = 0;
    float battle_sx = 1.0f;
    float battle_sy = 1.0f;
    bool is_movie_frame = false;
    bool movie_is_yuv = false;
    bool movie_interlaced = false;
    bool movie_tff = true;
    int  movie_w = 0;
    int  movie_h = 0;
    std::vector<GxmTexUploadCmd> uploads;
    GxmPixelStaging              pixel_staging;
    std::vector<uint8_t>         movie_yuv;
    std::vector<uint32_t>        movie_rgba;
    std::unique_ptr<GxmVertex[]> verts;
    size_t                       verts_count = 0;
    std::vector<GxmDrawCmd>      cmds;
};

static const float* get_u8_to_float_lut() {
    static float lut[256];
    static bool inited = false;
    if (!inited) {
        for (int i = 0; i < 256; ++i) lut[i] = static_cast<float>(i) * (1.0f / 255.0f);
        inited = true;
    }
    return lut;
}
#endif

class GxmRenderer final : public IRenderer {
public:
    ~GxmRenderer() override { shutdown(); }

    const char* backend_name() const override {
#if BFE_HAS_COMPILED_GXM_SHADERS
        return "Vita-GXM";
#else
        return "Vita-GXM (Display/SW-Blit)";
#endif
    }

    bool init(int width, int height, bool headless) override {
        (void)headless;
        gs_w_ = width > 0 ? width : 640;
        gs_h_ = height > 0 ? height : 448;
        sc_x0_ = 0; sc_y0_ = 0; sc_x1_ = gs_w_; sc_y1_ = gs_h_;

        // 1. Initialize GXM runtime
        SceGxmInitializeParams init_params{};
        init_params.flags                        = 0;
        init_params.displayQueueMaxPendingCount  = kDisplayBuffers - 1;
        init_params.displayQueueCallback         = display_callback;
        init_params.displayQueueCallbackDataSize = sizeof(DisplayCallbackData);
        init_params.parameterBufferSize          = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE;
        int err = sceGxmInitialize(&init_params);
        if (err < 0) {
            std::fprintf(stderr, "[GXM] sceGxmInitialize failed: 0x%08X\n", unsigned(err));
            return false;
        }
        gxm_inited_ = true;

        // 2. Allocate GXM ring buffers & context
        vdm_buf_ = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                             SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE, 4,
                             SCE_GXM_MEMORY_ATTRIB_READ, &vdm_uid_);
        vtx_ring_buf_ = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                  SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE, 4,
                                  SCE_GXM_MEMORY_ATTRIB_READ, &vtx_ring_uid_);
        frag_ring_buf_ = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                   SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE, 4,
                                   SCE_GXM_MEMORY_ATTRIB_READ, &frag_ring_uid_);
        frag_usse_buf_ = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                   SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE, 4096,
                                   0, &frag_usse_uid_);
        if (!vdm_buf_ || !vtx_ring_buf_ || !frag_ring_buf_ || !frag_usse_buf_) {
            std::fprintf(stderr, "[GXM] Ring buffer allocation failed\n");
            shutdown();
            return false;
        }
        uint32_t frag_usse_offset = 0;
        sceGxmMapFragmentUsseMemory(frag_usse_buf_, SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE, &frag_usse_offset);

        host_ctx_mem_ = std::malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE);
        SceGxmContextParams ctx_params{};
        ctx_params.hostMem                       = host_ctx_mem_;
        ctx_params.hostMemSize                   = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
        ctx_params.vdmRingBufferMem              = vdm_buf_;
        ctx_params.vdmRingBufferMemSize          = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
        ctx_params.vertexRingBufferMem           = vtx_ring_buf_;
        ctx_params.vertexRingBufferMemSize       = SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE;
        ctx_params.fragmentRingBufferMem         = frag_ring_buf_;
        ctx_params.fragmentRingBufferMemSize     = SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE;
        ctx_params.fragmentUsseRingBufferMem     = frag_usse_buf_;
        ctx_params.fragmentUsseRingBufferMemSize = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
        ctx_params.fragmentUsseRingBufferOffset  = frag_usse_offset;

        err = sceGxmCreateContext(&ctx_params, &ctx_);
        if (err < 0) {
            std::fprintf(stderr, "[GXM] sceGxmCreateContext failed: 0x%08X\n", unsigned(err));
            shutdown();
            return false;
        }

        // 3. Create 960x544 render target
        SceGxmRenderTargetParams rt_params{};
        rt_params.flags                = 0;
        rt_params.width                = kVitaWidth;
        rt_params.height               = kVitaHeight;
        rt_params.scenesPerFrame       = 1;
        rt_params.multisampleMode      = SCE_GXM_MULTISAMPLE_NONE;
        rt_params.multisampleLocations = 0;
        rt_params.driverMemBlock       = -1;
        err = sceGxmCreateRenderTarget(&rt_params, &render_target_);
        if (err < 0) {
            std::fprintf(stderr, "[GXM] sceGxmCreateRenderTarget failed: 0x%08X\n", unsigned(err));
            shutdown();
            return false;
        }

        // 4. Allocate double-buffered CDRAM color buffers + depth/stencil buffer
        const uint32_t fb_bytes = kVitaStride * kVitaHeight * 4u;
        for (int i = 0; i < kDisplayBuffers; ++i) {
            fb_data_[i] = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, fb_bytes, 256,
                                    SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE,
                                    &fb_uid_[i]);
            if (!fb_data_[i]) {
                std::fprintf(stderr, "[GXM] CDRAM framebuffer %d alloc failed\n", i);
                shutdown();
                return false;
            }
            std::memset(fb_data_[i], 0, fb_bytes);
            sceGxmColorSurfaceInit(&fb_surf_[i],
                                   SCE_GXM_COLOR_FORMAT_A8B8G8R8,
                                   SCE_GXM_COLOR_SURFACE_LINEAR,
                                   SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                   SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT,
                                   kVitaWidth, kVitaHeight, kVitaStride,
                                   fb_data_[i]);
            sceGxmSyncObjectCreate(&fb_sync_[i]);
        }

        const uint32_t aligned_w = (kVitaWidth + SCE_GXM_TILE_SIZEX - 1) & ~(SCE_GXM_TILE_SIZEX - 1);
        const uint32_t aligned_h = (kVitaHeight + SCE_GXM_TILE_SIZEY - 1) & ~(SCE_GXM_TILE_SIZEY - 1);
        const uint32_t depth_bytes = aligned_w * aligned_h * 4u;
        depth_data_ = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, depth_bytes, 256,
                                SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE,
                                &depth_uid_);
        if (depth_data_) {
            sceGxmDepthStencilSurfaceInit(&depth_surf_,
                                          SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24,
                                          SCE_GXM_DEPTH_STENCIL_SURFACE_TILED,
                                          aligned_w, depth_data_, nullptr);
            sceGxmDepthStencilSurfaceSetForceLoadMode(&depth_surf_, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
            sceGxmDepthStencilSurfaceSetForceStoreMode(&depth_surf_, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED);
            sceGxmDepthStencilSurfaceSetBackgroundDepth(&depth_surf_, 0.0f);
        }

#if BFE_HAS_COMPILED_GXM_SHADERS
        if (!init_hardware_shaders()) {
            std::fprintf(stderr, "[GXM] Hardware shader init failed\n");
            shutdown();
            return false;
        }
#else
        // Software-rasterize fallback buffer (640x448) blitted to CDRAM framebuffer
        sw_fb_.assign(static_cast<size_t>(gs_w_) * static_cast<size_t>(gs_h_), 0xFF000000u);
        sw_zbuf_.assign(static_cast<size_t>(gs_w_) * static_cast<size_t>(gs_h_), 0.0f);
#endif

        std::printf("[GXM] Initialized %s (Vita %dx%d <- GS %dx%d, RenderThread=Core1)\n",
                    backend_name(), kVitaWidth, kVitaHeight, gs_w_, gs_h_);
#if BFE_HAS_COMPILED_GXM_SHADERS
        u8_to_float_ = get_u8_to_float_lut();
        known_tex_clear();
        for (int i = 0; i < kPacketSlots; ++i) {
            packets_[i].verts.reset(new GxmVertex[kRingVertCap]);
            packets_[i].verts_count = 0;
            packets_[i].cmds.reserve(1024);
        }
        prev_verts_.reset(new GxmVertex[kRingVertCap]);
        interp_verts_.reset(new GxmVertex[kRingVertCap]);
        prev_verts_count_ = 0;
        prev_valid_ = false;
        prev_cmds_.reserve(1024);
        cur_pkt_idx_ = 0;
        submit_head_ = 0;
        submit_tail_ = 0;
        render_quit_.store(false, std::memory_order_relaxed);
        ready_sema_ = sceKernelCreateSema("bfe_gxm_ready", 0, 0, kPacketSlots, nullptr);
        free_sema_  = sceKernelCreateSema("bfe_gxm_free",  0, kPacketSlots - 1, kPacketSlots, nullptr);
        render_tid_ = sceKernelCreateThread("bfe_gxm_render", &GxmRenderer::render_thread_entry,
                                            0x40, 256 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_1, nullptr);
        if (ready_sema_ >= 0 && free_sema_ >= 0 && render_tid_ >= 0) {
            GxmRenderer* self = this;
            if (sceKernelStartThread(render_tid_, sizeof(self), &self) >= 0) {
                render_thread_running_ = true;
            }
        }
        update_cached_transforms();
        if (!render_thread_running_) {
            begin_frame();
        }
#else
        begin_frame();
#endif
        return true;
    }

    void shutdown() override {
        if (!gxm_inited_) return;
#if BFE_HAS_COMPILED_GXM_SHADERS
        if (render_thread_running_) {
            render_quit_.store(true, std::memory_order_release);
            sceKernelSignalSema(ready_sema_, 1);
            sceKernelWaitThreadEnd(render_tid_, nullptr, nullptr);
            render_thread_running_ = false;
        }
        if (render_tid_ >= 0) {
            sceKernelDeleteThread(render_tid_);
            render_tid_ = -1;
        }
        if (ready_sema_ >= 0) {
            sceKernelDeleteSema(ready_sema_);
            ready_sema_ = -1;
        }
        if (free_sema_ >= 0) {
            sceKernelDeleteSema(free_sema_);
            free_sema_ = -1;
        }
        known_tex_clear();
        approx_arena_used_ = 0;
#endif
        if (ctx_) {
#if BFE_HAS_COMPILED_GXM_SHADERS
            if (in_scene_) {
                flush_batch();
                sceGxmEndScene(ctx_, nullptr, nullptr);
                in_scene_ = false;
            }
#endif
            sceGxmFinish(ctx_);
        }
        sceGxmDisplayQueueFinish();
        textures_.clear();
#if BFE_HAS_COMPILED_GXM_SHADERS
        gpu_free(tex_arena_uid_, tex_arena_base_, true);
        tex_arena_uid_ = -1; tex_arena_base_ = nullptr;
        tex_arena_used_ = 0;
        for (int i = 0; i < 2; ++i) {
            gpu_free(movie_tex_uid_[i], movie_tex_data_[i], true);
            movie_tex_uid_[i] = -1;
            movie_tex_data_[i] = nullptr;
        }
        movie_tex_w_ = movie_tex_h_ = 0;
#endif

#if BFE_HAS_COMPILED_GXM_SHADERS
        gpu_free(dummy_tex_uid_, dummy_tex_data_, true);
        dummy_tex_uid_ = -1; dummy_tex_data_ = nullptr;
        if (patcher_) {
            if (gs_vp_) sceGxmShaderPatcherReleaseVertexProgram(patcher_, gs_vp_);
            for (int b = 0; b < 4; ++b) {
                if (gs_fp_atest_[b])     sceGxmShaderPatcherReleaseFragmentProgram(patcher_, gs_fp_atest_[b]);
                if (gs_fp_tex_mod_[b])   sceGxmShaderPatcherReleaseFragmentProgram(patcher_, gs_fp_tex_mod_[b]);
                if (gs_fp_tex_decal_[b]) sceGxmShaderPatcherReleaseFragmentProgram(patcher_, gs_fp_tex_decal_[b]);
                if (gs_fp_col_[b])       sceGxmShaderPatcherReleaseFragmentProgram(patcher_, gs_fp_col_[b]);
            }
            if (clear_vp_) sceGxmShaderPatcherReleaseVertexProgram(patcher_, clear_vp_);
            if (clear_fp_) sceGxmShaderPatcherReleaseFragmentProgram(patcher_, clear_fp_);
            if (gs_v_id_)           sceGxmShaderPatcherUnregisterProgram(patcher_, gs_v_id_);
            if (gs_f_id_)           sceGxmShaderPatcherUnregisterProgram(patcher_, gs_f_id_);
            if (gs_f_tex_mod_id_)   sceGxmShaderPatcherUnregisterProgram(patcher_, gs_f_tex_mod_id_);
            if (gs_f_tex_decal_id_) sceGxmShaderPatcherUnregisterProgram(patcher_, gs_f_tex_decal_id_);
            if (gs_f_col_id_)       sceGxmShaderPatcherUnregisterProgram(patcher_, gs_f_col_id_);
            if (clear_v_id_) sceGxmShaderPatcherUnregisterProgram(patcher_, clear_v_id_);
            if (clear_f_id_) sceGxmShaderPatcherUnregisterProgram(patcher_, clear_f_id_);
            sceGxmShaderPatcherDestroy(patcher_);
            patcher_ = nullptr;
        }
        if (patcher_frag_usse_) {
            sceGxmUnmapFragmentUsseMemory(patcher_frag_usse_);
            gpu_free(patcher_frag_usse_uid_, patcher_frag_usse_, false);
            patcher_frag_usse_uid_ = -1; patcher_frag_usse_ = nullptr;
        }
        if (patcher_vtx_usse_) {
            sceGxmUnmapVertexUsseMemory(patcher_vtx_usse_);
            gpu_free(patcher_vtx_usse_uid_, patcher_vtx_usse_, false);
            patcher_vtx_usse_uid_ = -1; patcher_vtx_usse_ = nullptr;
        }
        gpu_free(patcher_buf_uid_, patcher_buf_, true);
        patcher_buf_uid_ = -1; patcher_buf_ = nullptr;
        for (int i = 0; i < kDisplayBuffers; ++i) {
            gpu_free(vtx_buf_uid_[i], vtx_buf_[i], true);
            vtx_buf_uid_[i] = -1; vtx_buf_[i] = nullptr;
        }
        gpu_free(clear_vtx_uid_, clear_vtx_buf_, true);
        clear_vtx_uid_ = -1; clear_vtx_buf_ = nullptr;
        gpu_free(idx_buf_uid_, idx_buf_, true);
        idx_buf_uid_ = -1; idx_buf_ = nullptr;
#endif

        gpu_free(depth_uid_, depth_data_, true);
        depth_uid_ = -1; depth_data_ = nullptr;

        for (int i = 0; i < kDisplayBuffers; ++i) {
            if (fb_sync_[i]) {
                sceGxmSyncObjectDestroy(fb_sync_[i]);
                fb_sync_[i] = nullptr;
            }
            gpu_free(fb_uid_[i], fb_data_[i], true);
            fb_uid_[i] = -1; fb_data_[i] = nullptr;
        }
        if (render_target_) {
            sceGxmDestroyRenderTarget(render_target_);
            render_target_ = nullptr;
        }
        if (ctx_) {
            sceGxmDestroyContext(ctx_);
            ctx_ = nullptr;
        }
        if (host_ctx_mem_) {
            std::free(host_ctx_mem_);
            host_ctx_mem_ = nullptr;
        }
        if (frag_usse_buf_) {
            sceGxmUnmapFragmentUsseMemory(frag_usse_buf_);
            gpu_free(frag_usse_uid_, frag_usse_buf_, false);
            frag_usse_uid_ = -1; frag_usse_buf_ = nullptr;
        }
        gpu_free(frag_ring_uid_, frag_ring_buf_, true);
        gpu_free(vtx_ring_uid_, vtx_ring_buf_, true);
        gpu_free(vdm_uid_, vdm_buf_, true);
        frag_ring_uid_ = vtx_ring_uid_ = vdm_uid_ = -1;
        frag_ring_buf_ = vtx_ring_buf_ = vdm_buf_ = nullptr;

        sceGxmTerminate();
        gxm_inited_ = false;
    }

    void begin_frame() override {
        adv_ui_started_ = false;
        if (!gxm_inited_) return;
#if BFE_HAS_COMPILED_GXM_SHADERS
        if (render_thread_running_) {
            // Next frame packet is already prepared by end_frame()
            return;
        }
        frame_disp_cfg_ = disp_cfg_;
        vtx_cursor_ = 0;
        batch_active_ = false;
        batch_count_  = 0;
        if (in_scene_) return;
        if (tex_arena_base_ && tex_arena_cap_ > 0 &&
            tex_arena_used_ > (tex_arena_cap_ * 3u) / 4u) {
            sceGxmFinish(ctx_);
            textures_.clear();
            cur_tex_key_ = 0;
            last_tex_key_ = 0;
            last_tex_ptr_ = nullptr;
            tex_arena_used_ = 0;
        }
        begin_scene_internal(true);
#else
        vtx_cursor_ = 0;
#endif
    }

    void update_cached_transforms() {
        cached_tr_bg_ = compute_screen_transform(kVitaWidth, kVitaHeight, frame_disp_cfg_, true);
        cached_tr_ui_ = compute_screen_transform(kVitaWidth, kVitaHeight, frame_disp_cfg_, false);
        const bool wide_active =
            frame_disp_cfg_.event_battle_active ||
            (frame_disp_cfg_.adv_mode == AdvDisplayMode::WIDE_16_9);
        cached_need_adv_layer_check_ =
            wide_active &&
            (frame_disp_cfg_.scene_mode == SceneMode::AdvNormal ||
             frame_disp_cfg_.scene_mode == SceneMode::AdvHideWindow ||
             (frame_disp_cfg_.event_battle_active && frame_disp_cfg_.scene_mode == SceneMode::Other));
    }

    void set_display_config(const DisplayConfig& disp, const AppConfig& cfg) override {
        disp_cfg_ = disp;
        app_cfg_ = cfg;
#if BFE_HAS_COMPILED_GXM_SHADERS
        if (!render_thread_running_ || packets_[cur_pkt_idx_].verts_count == 0) {
            frame_disp_cfg_ = disp;
            update_cached_transforms();
        }
#else
        frame_disp_cfg_ = disp;
#endif
    }

    void set_wallpaper(int width, int height, const uint32_t* rgba8) override {
        if (!rgba8 || width <= 0 || height <= 0) return;
        wp_w_ = width;
        wp_h_ = height;
        wp_rgba_.assign(rgba8, rgba8 + static_cast<size_t>(width) * static_cast<size_t>(height));
        wp_tex_key_ = 0xBEEF000000010000ull + (++wp_gen_);
    }

    void end_frame() override {
        if (!gxm_inited_) return;
#if BFE_HAS_COMPILED_GXM_SHADERS
        if (render_thread_running_) {
            GxmFramePacket& pkt = packets_[cur_pkt_idx_];
            // battle_cam_* is populated during hle_battle_draw_map() and pushed into disp_cfg_
            // by hle_vsync() right before end_frame() (after the first DMA kick has already
            // locked frame_disp_cfg_). Read from disp_cfg_ first so the current frame's camera
            // coordinates are never lost or delayed by 1 frame.
            const bool cam_valid = disp_cfg_.battle_cam_valid || frame_disp_cfg_.battle_cam_valid;
            pkt.battle_cam_valid = cam_valid;
            pkt.battle_cam_x     = disp_cfg_.battle_cam_valid ? disp_cfg_.battle_cam_x : frame_disp_cfg_.battle_cam_x;
            pkt.battle_cam_y     = disp_cfg_.battle_cam_valid ? disp_cfg_.battle_cam_y : frame_disp_cfg_.battle_cam_y;
            if (pkt.battle_cam_valid) {
                const ScreenTransform2D btr =
                    compute_screen_transform(kVitaWidth, kVitaHeight, frame_disp_cfg_, true);
                pkt.battle_sx = btr.sx;
                pkt.battle_sy = btr.sy;
            }
            if (!pkt.is_movie_frame && pkt.has_game_draws) {
                emit_wallpaper_and_overlay_to_packet();
            }
            submit_queue_[submit_tail_] = cur_pkt_idx_;
            submit_tail_ = (submit_tail_ + 1) % kPacketSlots;
            sceKernelSignalSema(ready_sema_, 1);

            uint64_t t0 = sceKernelGetProcessTimeWide();
            sceKernelWaitSema(free_sema_, 1, nullptr);
            uint64_t t1 = sceKernelGetProcessTimeWide();
            perf_wait_us_.fetch_add(t1 - t0, std::memory_order_relaxed);
            perf_wait_frames_.fetch_add(1u, std::memory_order_relaxed);

            cur_pkt_idx_ = (cur_pkt_idx_ + 1) % kPacketSlots;
            GxmFramePacket& next = packets_[cur_pkt_idx_];
            next.uploads.clear();
            if (next.uploads.capacity() > 512u) {
                std::vector<GxmTexUploadCmd>().swap(next.uploads);
            }
            next.pixel_staging.reset_for_next_frame();
            if (!pkt.is_movie_frame) {
                if (!next.movie_yuv.empty() || next.movie_yuv.capacity() > 0) {
                    std::vector<uint8_t>().swap(next.movie_yuv);
                }
                if (!next.movie_rgba.empty() || next.movie_rgba.capacity() > 0) {
                    std::vector<uint32_t>().swap(next.movie_rgba);
                }
            }
            next.verts_count = 0;
            next.cmds.clear();
            if (next.cmds.capacity() > 4096u) {
                std::vector<GxmDrawCmd>().swap(next.cmds);
                next.cmds.reserve(1024u);
            }
            next.reset_arena = false;
            next.has_game_draws = false;
            next.extra_vsyncs = 0;
            next.battle_cam_valid = false;
            next.battle_cam_x = 0;
            next.battle_cam_y = 0;
            next.battle_sx = 1.0f;
            next.battle_sy = 1.0f;
            next.is_movie_frame = false;
            next.movie_w = 0;
            next.movie_h = 0;
            adv_ui_started_ = false;
            frame_disp_cfg_ = disp_cfg_;
            frame_disp_cfg_.battle_cam_valid = false;
            update_cached_transforms();
            if (tex_arena_cap_ > 0 && approx_arena_used_ > (tex_arena_cap_ * 3u) / 4u) {
                next.reset_arena = true;
                known_tex_clear();
                last_known_tex_key_ = 0;
                approx_arena_used_ = 0;
            }
            return;
        }
        if (!in_scene_) return;
        flush_batch();
        int err_e = sceGxmEndScene(ctx_, nullptr, nullptr);
        in_scene_ = false;
        sceGxmPadHeartbeat(&fb_surf_[back_idx_], fb_sync_[back_idx_]);
        DisplayCallbackData cb{ fb_data_[back_idx_] };
        int err_q = sceGxmDisplayQueueAddEntry(fb_sync_[front_idx_], fb_sync_[back_idx_], &cb);
        if ((err_e < 0 || err_q < 0) && !logged_draw_err_) {
            std::printf("[GXM] end_frame err: EndScene=0x%08X QueueAdd=0x%08X\n",
                        unsigned(err_e), unsigned(err_q));
            logged_draw_err_ = true;
        }
#else
        blit_sw_to_cdram(static_cast<uint32_t*>(fb_data_[back_idx_]));
        DisplayCallbackData cb{ fb_data_[back_idx_] };
        display_callback(&cb);
#endif
        front_idx_ = back_idx_;
        back_idx_  = (back_idx_ + 1) % kDisplayBuffers;
    }

    void end_frame_with_pacing(int extra_vsyncs) override {
#if BFE_HAS_COMPILED_GXM_SHADERS
        if (render_thread_running_) {
            packets_[cur_pkt_idx_].extra_vsyncs = std::clamp(extra_vsyncs, 0, 4);
            end_frame();
            return;
        }
#endif
        end_frame();
        for (int i = 0; i < extra_vsyncs; ++i) {
            sceDisplayWaitVblankStart();
        }
    }

    bool supports_yuv420_present() const override {
#if BFE_HAS_COMPILED_GXM_SHADERS
        return gxm_inited_ && render_thread_running_;
#else
        return false;
#endif
    }

    void present_yuv420_frame(const uint8_t* y, const uint8_t* cb, const uint8_t* cr,
                              int width, int height,
                              bool interlaced = false, bool top_field_first = true) override {
        if (!gxm_inited_ || !y || !cb || !cr || width <= 0 || height <= 0) return;
#if BFE_HAS_COMPILED_GXM_SHADERS
        if (render_thread_running_) {
            GxmFramePacket& pkt = packets_[cur_pkt_idx_];
            pkt.uploads.clear();
            pkt.cmds.clear();
            pkt.verts_count = 0;
            pkt.extra_vsyncs = 0;
            pkt.is_movie_frame = true;
            pkt.movie_is_yuv = true;
            pkt.movie_interlaced = interlaced;
            pkt.movie_tff = top_field_first;
            pkt.movie_w = width;
            pkt.movie_h = height;
            size_t y_sz = static_cast<size_t>(width) * static_cast<size_t>(height);
            size_t c_sz = static_cast<size_t>(width >> 1) * static_cast<size_t>(height >> 1);
            pkt.movie_yuv.resize(y_sz + c_sz * 2u);
            std::memcpy(pkt.movie_yuv.data(), y, y_sz);
            std::memcpy(pkt.movie_yuv.data() + y_sz, cb, c_sz);
            std::memcpy(pkt.movie_yuv.data() + y_sz + c_sz, cr, c_sz);
            end_frame();
            return;
        }
#endif
    }

    void present_rgba_frame(const uint32_t* rgba8, int width, int height) override {
        if (!gxm_inited_ || !rgba8 || width <= 0 || height <= 0) return;
#if BFE_HAS_COMPILED_GXM_SHADERS
        if (render_thread_running_) {
            GxmFramePacket& pkt = packets_[cur_pkt_idx_];
            pkt.uploads.clear();
            pkt.cmds.clear();
            pkt.verts_count = 0;
            pkt.extra_vsyncs = 0;
            pkt.is_movie_frame = true;
            pkt.movie_is_yuv = false;
            pkt.movie_w = width;
            pkt.movie_h = height;
            size_t n_px = static_cast<size_t>(width) * static_cast<size_t>(height);
            pkt.movie_rgba.resize(n_px);
            std::memcpy(pkt.movie_rgba.data(), rgba8, n_px * 4u);
            end_frame();
            return;
        }
#endif
        IRenderer::present_rgba_frame(rgba8, width, height);
    }

    void clear(uint8_t r, uint8_t g, uint8_t b, uint8_t a) override {
#if !BFE_HAS_COMPILED_GXM_SHADERS
        uint32_t abgr = (static_cast<uint32_t>(a) << 24) |
                        (static_cast<uint32_t>(b) << 16) |
                        (static_cast<uint32_t>(g) << 8)  |
                        static_cast<uint32_t>(r);
        std::fill(sw_fb_.begin(), sw_fb_.end(), abgr);
        std::fill(sw_zbuf_.begin(), sw_zbuf_.end(), 0.0f);
#else
        (void)r; (void)g; (void)b; (void)a;
#endif
    }

    void set_scissor(int x0, int y0, int x1, int y1) override {
        sc_x0_ = std::max(0, std::min(x0, gs_w_));
        sc_y0_ = std::max(0, std::min(y0, gs_h_));
        sc_x1_ = std::max(sc_x0_, std::min(x1, gs_w_));
        sc_y1_ = std::max(sc_y0_, std::min(y1, gs_h_));
    }

    void set_blend(const GsBlendState& blend) override { blend_ = blend; }
    void set_alpha_test(const GsAlphaTestState& atest) override { atest_ = atest; }
    void set_depth_test(const GsDepthTestState& dtest) override { dtest_ = dtest; }

    bool has_texture(uint64_t key) const override {
#if BFE_HAS_COMPILED_GXM_SHADERS
        if (render_thread_running_) {
            if (key != 0 && key == last_known_tex_key_) return true;
            if (known_tex_contains(key)) {
                last_known_tex_key_ = key;
                return true;
            }
            return false;
        }
        if (key != 0 && key == last_tex_key_ && last_tex_ptr_ != nullptr) return true;
        return textures_.find(key) != nullptr;
#else
        return sw_textures_.find(key) != sw_textures_.end();
#endif
    }

    void upload_texture(uint64_t key, int width, int height, const uint32_t* rgba8) override {
        if (!rgba8 || width <= 0 || height <= 0) return;
#if BFE_HAS_COMPILED_GXM_SHADERS
        if (!tex_arena_base_) return;
        if (render_thread_running_) {
            if (known_tex_contains(key)) return;
            uint32_t stride = (static_cast<uint32_t>(width) + 7u) & ~7u;
            uint32_t bytes  = (stride * static_cast<uint32_t>(height) * 4u + 15u) & ~15u;
            bool reset_before = false;
            if (approx_arena_used_ + bytes > tex_arena_cap_) {
                if (bytes > tex_arena_cap_) return;
                reset_before = true;
                known_tex_clear();
                last_known_tex_key_ = 0;
                approx_arena_used_ = 0;
            }
            GxmFramePacket& pkt = packets_[cur_pkt_idx_];
            size_t n_px = static_cast<size_t>(width) * static_cast<size_t>(height);
            uint32_t* staged = pkt.pixel_staging.allocate(n_px);
            if (!staged) {
                // OOM failsafe: skip staging rather than throwing std::bad_alloc
                return;
            }
            std::memcpy(staged, rgba8, n_px * 4u);
            pkt.uploads.push_back({ key, width, height, staged, reset_before });
            known_tex_insert(key);
            last_known_tex_key_ = key;
            approx_arena_used_ += bytes;
            return;
        }
        upload_texture_gxm(key, width, height, rgba8);
#else
        SwTex& t = sw_textures_[key];
        t.w = width;
        t.h = height;
        t.pixels.assign(rgba8, rgba8 + static_cast<size_t>(width) * height);
#endif
    }

    void draw_triangles(const GsVertex* verts, size_t count,
                        uint64_t tex_key, bool textured, bool modulate) override {
        if (!verts || count < 3) return;
#if BFE_HAS_COMPILED_GXM_SHADERS
        if (render_thread_running_) {
            GxmFramePacket& pkt = packets_[cur_pkt_idx_];
            size_t start = pkt.verts_count;
            if (start + count > kRingVertCap) return;
            pkt.verts_count = start + count;
            pkt.has_game_draws = true;
            GxmVertex* __restrict dst = pkt.verts.get() + start;
            const float* __restrict lut = u8_to_float_;
            const bool is_battle_bg = (verts[0].z <= -1.5f);
            const ScreenTransform2D& tr = cached_need_adv_layer_check_
                ? (is_adv_wide_bg_layer(verts, count, textured, frame_disp_cfg_, adv_ui_started_)
                       ? cached_tr_bg_ : cached_tr_ui_)
                : cached_tr_ui_;
            for (size_t i = 0; i < count; ++i) {
                const GsVertex& v = verts[i];
                float z = v.z;
                if (z < 0.0f) z = 0.0f;
                else if (z > 1.0f) z = 1.0f;
                dst[i].x = v.x * tr.sx + tr.ox;
                dst[i].y = v.y * tr.sy + tr.oy;
                dst[i].z = z;
                dst[i].u = v.u;
                dst[i].v = v.v;
                dst[i].r = lut[v.r];
                dst[i].g = lut[v.g];
                dst[i].b = lut[v.b];
                dst[i].a = lut[v.a];
            }
            bool use_tex = false;
            if (textured) {
                if (tex_key != 0 && tex_key == last_known_tex_key_) {
                    use_tex = true;
                } else if (known_tex_contains(tex_key)) {
                    last_known_tex_key_ = tex_key;
                    use_tex = true;
                }
            }
            uint64_t eff_key = use_tex ? tex_key : 0ull;
            auto can_merge = [&](const GxmDrawCmd& c) {
                if (c.is_battle_bg != is_battle_bg) return false;
                if (c.textured != use_tex || (use_tex && c.tex_key != eff_key)) return false;
                if (c.modulate != modulate) return false;
                if (c.blend.enabled != blend_.enabled) return false;
                if (blend_.enabled && (c.blend.a != blend_.a || c.blend.b != blend_.b ||
                                       c.blend.c != blend_.c || c.blend.d != blend_.d)) return false;
                if (c.dtest.enabled != dtest_.enabled || c.dtest.ztst != dtest_.ztst || c.dtest.zwrite != dtest_.zwrite) return false;
                if (c.atest.enabled != atest_.enabled) return false;
                if (atest_.enabled && (c.atest.atst != atest_.atst || c.atest.aref != atest_.aref)) return false;
                return (c.vtx_count + count <= 65535u);
            };
            if (!pkt.cmds.empty() && can_merge(pkt.cmds.back())) {
                pkt.cmds.back().vtx_count += count;
            } else {
                pkt.cmds.push_back({ start, count, eff_key, use_tex, modulate, is_battle_bg, blend_, atest_, dtest_ });
            }
            return;
        }
        if (!in_scene_) begin_frame();
        if (!in_scene_ || !vtx_buf_[back_idx_] || !idx_buf_) return;
        if (vtx_cursor_ + count > kRingVertCap) {
            flush_batch();
            return;
        }

        SceGxmDepthFunc dfunc = SCE_GXM_DEPTH_FUNC_ALWAYS;
        if (dtest_.enabled && dtest_.ztst >= 2) {
            dfunc = (dtest_.ztst == 2) ? SCE_GXM_DEPTH_FUNC_GREATER_EQUAL : SCE_GXM_DEPTH_FUNC_GREATER;
        }
        SceGxmDepthWriteMode dwrite = dtest_.zwrite ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED;
        const SceGxmTexture* tex_ptr = nullptr;
        if (textured) {
            if (tex_key == last_tex_key_ && last_tex_ptr_ != nullptr) {
                tex_ptr = last_tex_ptr_;
            } else {
                if (GxmTexEntry* te = textures_.find(tex_key)) {
                    tex_ptr = &te->gxm_tex;
                    last_tex_key_ = tex_key;
                    last_tex_ptr_ = tex_ptr;
                }
            }
        }
        bool use_tex = (tex_ptr != nullptr);
        uint64_t eff_key = use_tex ? tex_key : 0ull;
        bool need_atest = atest_.enabled && atest_.atst != 1u;
        SceGxmFragmentProgram* fp = select_fragment_program(blend_, use_tex, modulate, need_atest);

        auto atest_same = [](const GsAlphaTestState& a, const GsAlphaTestState& b) {
            if (a.enabled != b.enabled) return false;
            if (!a.enabled) return true;
            return a.atst == b.atst && a.aref == b.aref;
        };

        constexpr size_t kMaxDrawVerts = 65535; // multiple of 3, fits in 16-bit index buffer
        if (count > kMaxDrawVerts) {
            flush_batch();
            auto* dst = static_cast<GxmVertex*>(vtx_buf_[back_idx_]) + vtx_cursor_;
            convert_vertices(dst, verts, count);
            for (size_t off = 0; off < count; off += kMaxDrawVerts) {
                size_t chunk = std::min(count - off, kMaxDrawVerts);
                batch_active_   = true;
                batch_start_    = vtx_cursor_ + off;
                batch_count_    = chunk;
                batch_fp_       = fp;
                batch_dfunc_    = dfunc;
                batch_dwrite_   = dwrite;
                batch_tex_key_  = eff_key;
                batch_tex_ptr_  = tex_ptr;
                batch_use_tex_  = use_tex;
                batch_modulate_ = modulate;
                batch_atest_    = atest_;
                flush_batch();
            }
            vtx_cursor_ += count;
            return;
        }

        bool compatible = batch_active_ &&
                          batch_fp_ == fp &&
                          batch_dfunc_ == dfunc &&
                          batch_dwrite_ == dwrite &&
                          batch_use_tex_ == use_tex &&
                          (!use_tex || batch_tex_key_ == eff_key) &&
                          batch_modulate_ == modulate &&
                          atest_same(batch_atest_, atest_) &&
                          (batch_count_ + count <= kMaxDrawVerts);
        if (!compatible) {
            flush_batch();
            batch_active_   = true;
            batch_start_    = vtx_cursor_;
            batch_count_    = 0;
            batch_fp_       = fp;
            batch_dfunc_    = dfunc;
            batch_dwrite_   = dwrite;
            batch_tex_key_  = eff_key;
            batch_tex_ptr_  = tex_ptr;
            batch_use_tex_  = use_tex;
            batch_modulate_ = modulate;
            batch_atest_    = atest_;
        }

        auto* dst = static_cast<GxmVertex*>(vtx_buf_[back_idx_]) + vtx_cursor_;
        convert_vertices(dst, verts, count);
        batch_count_ += count;
        vtx_cursor_  += count;
#else
        draw_triangles_sw(verts, count, tex_key, textured, modulate);
#endif
    }

    bool save_png(const std::string& path) override {
#if !BFE_HAS_COMPILED_GXM_SHADERS
        return write_rgba8_png(path, gs_w_, gs_h_,
                               reinterpret_cast<const uint8_t*>(sw_fb_.data()));
#else
        (void)path;
        return false;
#endif
    }

    bool pump_events() override {
        return true;
    }

    bool consume_perf_stats(RendererPerfStats& out) override {
#if BFE_HAS_COMPILED_GXM_SHADERS
        uint64_t wf = perf_wait_frames_.exchange(0, std::memory_order_relaxed);
        uint64_t wu = perf_wait_us_.exchange(0, std::memory_order_relaxed);
        uint64_t rf = perf_render_frames_.exchange(0, std::memory_order_relaxed);
        uint64_t ru = perf_render_us_.exchange(0, std::memory_order_relaxed);
        uint64_t rc = perf_render_cmds_.exchange(0, std::memory_order_relaxed);
        if (wf == 0 && rf == 0) return false;
        out.avg_wait_ms   = wf ? (static_cast<double>(wu) / (1000.0 * wf)) : 0.0;
        out.avg_render_ms = rf ? (static_cast<double>(ru) / (1000.0 * rf)) : 0.0;
        out.avg_cmds      = rf ? static_cast<uint32_t>(rc / rf) : 0u;
        return true;
#else
        (void)out;
        return false;
#endif
    }

private:
#if BFE_HAS_COMPILED_GXM_SHADERS
    static int render_thread_entry(SceSize args, void* argp) {
        if (args < sizeof(GxmRenderer*) || !argp) return 0;
        GxmRenderer* self = nullptr;
        std::memcpy(&self, argp, sizeof(self));
        if (self) self->render_thread_loop();
        return 0;
    }

    void render_thread_loop() {
        for (;;) {
            if (sceKernelWaitSema(ready_sema_, 1, nullptr) < 0) break;
            if (render_quit_.load(std::memory_order_acquire)) break;
            int idx = submit_queue_[submit_head_];
            submit_head_ = (submit_head_ + 1) % kPacketSlots;
            render_packet_on_gxm(packets_[idx]);
            sceKernelSignalSema(free_sema_, 1);
        }
    }

    void upload_texture_gxm(uint64_t key, int width, int height, const uint32_t* rgba8) {
        if (!tex_arena_base_ || !rgba8 || width <= 0 || height <= 0) return;
        if (GxmTexEntry* existing = textures_.find(key)) {
            if (existing->width == width && existing->height == height) {
                return;
            }
        }
        uint32_t stride = (static_cast<uint32_t>(width) + 7u) & ~7u;
        uint32_t bytes  = stride * static_cast<uint32_t>(height) * 4u;
        uint32_t aligned_off = (tex_arena_used_ + 15u) & ~15u;
        if (aligned_off + bytes > tex_arena_cap_) {
            flush_batch();
            bool was_in_scene = in_scene_;
            if (was_in_scene) {
                sceGxmEndScene(ctx_, nullptr, nullptr);
                in_scene_ = false;
            }
            sceGxmFinish(ctx_);
            textures_.clear();
            cur_tex_key_ = 0;
            last_tex_key_ = 0;
            last_tex_ptr_ = nullptr;
            tex_arena_used_ = 0;
            aligned_off = 0;
            if (was_in_scene) {
                begin_scene_internal(false);
            }
            if (bytes > tex_arena_cap_) return;
        }
        void* dst_ptr = static_cast<uint8_t*>(tex_arena_base_) + aligned_off;
        tex_arena_used_ = aligned_off + bytes;
        for (int y = 0; y < height; ++y) {
            std::memcpy(static_cast<uint32_t*>(dst_ptr) + static_cast<size_t>(y) * stride,
                        rgba8 + static_cast<size_t>(y) * width, static_cast<size_t>(width) * 4u);
        }
        GxmTexEntry entry{};
        entry.uid    = -1;
        entry.data   = dst_ptr;
        entry.width  = width;
        entry.height = height;
        sceGxmTextureInitLinear(&entry.gxm_tex, dst_ptr,
                                SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR,
                                width, height, 0);
        sceGxmTextureSetMinFilter(&entry.gxm_tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
        sceGxmTextureSetMagFilter(&entry.gxm_tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
        sceGxmTextureSetUAddrMode(&entry.gxm_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(&entry.gxm_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
        if (GxmTexEntry* ins = textures_.insert_or_assign(key, entry)) {
            last_tex_key_ = key;
            last_tex_ptr_ = &ins->gxm_tex;
        }
    }

    SceGxmFragmentProgram* select_fragment_program(const GsBlendState& blend,
                                                   bool use_tex, bool modulate, bool need_atest) const {
        int b = 0;
        if (blend.enabled) {
            if (blend.b == 2 && blend.d == 1) {
                // PS2 GS ALPHA_1: (Cs - 0) * Ad + Cd (c=1: DST_ALPHA) vs (Cs - 0) * As + Cd (c=0: SRC_ALPHA)
                b = (blend.c == 1) ? 3 : 2;
            } else {
                b = 1;
            }
        }
        if (need_atest) return gs_fp_atest_[b];
        if (!use_tex)   return gs_fp_col_[b];
        return modulate ? gs_fp_tex_mod_[b] : gs_fp_tex_decal_[b];
    }

    void ensure_movie_textures(int w, int h) {
        if (movie_tex_w_ == w && movie_tex_h_ == h && movie_tex_data_[0] && movie_tex_data_[1]) {
            return;
        }
        sceGxmFinish(ctx_);
        for (int i = 0; i < 2; ++i) {
            gpu_free(movie_tex_uid_[i], movie_tex_data_[i], true);
            movie_tex_uid_[i] = -1;
            movie_tex_data_[i] = nullptr;
        }
        uint32_t stride = (static_cast<uint32_t>(w) + 7u) & ~7u;
        uint32_t bytes  = (stride * static_cast<uint32_t>(h) * 4u + 15u) & ~15u;
        for (int i = 0; i < 2; ++i) {
            movie_tex_data_[i] = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, bytes, 256,
                                           SCE_GXM_MEMORY_ATTRIB_READ, &movie_tex_uid_[i]);
            if (!movie_tex_data_[i]) {
                movie_tex_data_[i] = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, bytes, 4096,
                                               SCE_GXM_MEMORY_ATTRIB_READ, &movie_tex_uid_[i]);
            }
            if (!movie_tex_data_[i]) {
                movie_tex_data_[i] = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, bytes, 16,
                                               SCE_GXM_MEMORY_ATTRIB_READ, &movie_tex_uid_[i]);
            }
            if (movie_tex_data_[i]) {
                std::memset(movie_tex_data_[i], 0, bytes);
                sceGxmTextureInitLinear(&movie_tex_[i], movie_tex_data_[i],
                                        SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, w, h, 0);
                sceGxmTextureSetMinFilter(&movie_tex_[i], SCE_GXM_TEXTURE_FILTER_LINEAR);
                sceGxmTextureSetMagFilter(&movie_tex_[i], SCE_GXM_TEXTURE_FILTER_LINEAR);
                sceGxmTextureSetUAddrMode(&movie_tex_[i], SCE_GXM_TEXTURE_ADDR_CLAMP);
                sceGxmTextureSetVAddrMode(&movie_tex_[i], SCE_GXM_TEXTURE_ADDR_CLAMP);

                // Share the same backing memory as two half-height field textures (Top & Bottom)
                // for zero-extra-CDRAM 60 fields/sec Bob deinterlacing
                int fh = h >> 1;
                if (fh > 0) {
                    auto* top_ptr = static_cast<uint8_t*>(movie_tex_data_[i]);
                    auto* bot_ptr = top_ptr + static_cast<size_t>(stride) * static_cast<size_t>(fh) * 4u;
                    sceGxmTextureInitLinear(&movie_field_tex_[i][0], top_ptr,
                                            SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, w, fh, 0);
                    sceGxmTextureInitLinear(&movie_field_tex_[i][1], bot_ptr,
                                            SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, w, fh, 0);
                    for (int f = 0; f < 2; ++f) {
                        sceGxmTextureSetMinFilter(&movie_field_tex_[i][f], SCE_GXM_TEXTURE_FILTER_LINEAR);
                        sceGxmTextureSetMagFilter(&movie_field_tex_[i][f], SCE_GXM_TEXTURE_FILTER_LINEAR);
                        sceGxmTextureSetUAddrMode(&movie_field_tex_[i][f], SCE_GXM_TEXTURE_ADDR_CLAMP);
                        sceGxmTextureSetVAddrMode(&movie_field_tex_[i][f], SCE_GXM_TEXTURE_ADDR_CLAMP);
                    }
                }
            } else {
                std::fprintf(stderr, "[GXM] Failed to allocate movie texture %d (%dx%d, %u bytes)\n",
                             i, w, h, bytes);
            }
        }
        movie_tex_w_ = w;
        movie_tex_h_ = h;
    }

    void render_movie_packet_on_gxm(const GxmFramePacket& pkt) {
        prev_valid_ = false;
        prev_battle_cam_valid_ = false;
        int w = pkt.movie_w;
        int h = pkt.movie_h;
        if (w <= 0 || h <= 0) return;
        size_t y_sz = static_cast<size_t>(w) * static_cast<size_t>(h);
        size_t c_sz = static_cast<size_t>(w >> 1) * static_cast<size_t>(h >> 1);
        if (pkt.movie_is_yuv) {
            if (pkt.movie_yuv.size() < y_sz + c_sz * 2u) return;
        } else {
            if (pkt.movie_rgba.size() < y_sz) return;
        }
        ensure_movie_textures(w, h);
        movie_tex_idx_ ^= 1;
        void* dst = movie_tex_data_[movie_tex_idx_];
        if (!dst) return;

        auto draw_movie_quad = [&](const SceGxmTexture* tex, float v0, float v1) {
            begin_scene_internal(true);
            if (!in_scene_ || !vtx_buf_[back_idx_] || !idx_buf_) return;

            const float content_w = static_cast<float>(kVitaHeight) * (4.0f / 3.0f);
            const float mx0 = (static_cast<float>(kVitaWidth) - content_w) * 0.5f;
            const float mx1 = static_cast<float>(kVitaWidth) - mx0;
            GxmVertex quad[6] = {
                { mx0, 0.0f,                       0.5f, 0.0f, v0, 1.0f, 1.0f, 1.0f, 1.0f },
                { mx1, 0.0f,                       0.5f, 1.0f, v0, 1.0f, 1.0f, 1.0f, 1.0f },
                { mx1, static_cast<float>(kVitaHeight), 0.5f, 1.0f, v1, 1.0f, 1.0f, 1.0f, 1.0f },
                { mx0, 0.0f,                       0.5f, 0.0f, v0, 1.0f, 1.0f, 1.0f, 1.0f },
                { mx1, static_cast<float>(kVitaHeight), 0.5f, 1.0f, v1, 1.0f, 1.0f, 1.0f, 1.0f },
                { mx0, static_cast<float>(kVitaHeight), 0.5f, 0.0f, v1, 1.0f, 1.0f, 1.0f, 1.0f },
            };
            std::memcpy(vtx_buf_[back_idx_], quad, sizeof(quad));
            sceGxmSetFrontDepthFunc(ctx_, SCE_GXM_DEPTH_FUNC_ALWAYS);
            sceGxmSetBackDepthFunc(ctx_, SCE_GXM_DEPTH_FUNC_ALWAYS);
            sceGxmSetFrontDepthWriteEnable(ctx_, SCE_GXM_DEPTH_WRITE_DISABLED);
            sceGxmSetBackDepthWriteEnable(ctx_, SCE_GXM_DEPTH_WRITE_DISABLED);
            sceGxmSetFragmentProgram(ctx_, gs_fp_tex_decal_[0]);
            sceGxmSetFragmentTexture(ctx_, 0, tex);
            sceGxmSetVertexStream(ctx_, 0, vtx_buf_[back_idx_]);
            sceGxmDraw(ctx_, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
                       static_cast<uint16_t*>(idx_buf_), 6);

            sceGxmEndScene(ctx_, nullptr, nullptr);
            in_scene_ = false;
            sceGxmPadHeartbeat(&fb_surf_[back_idx_], fb_sync_[back_idx_]);
            DisplayCallbackData cb{ fb_data_[back_idx_] };
            sceGxmDisplayQueueAddEntry(fb_sync_[front_idx_], fb_sync_[back_idx_], &cb);
            front_idx_ = back_idx_;
            back_idx_  = (back_idx_ + 1) % kDisplayBuffers;
        };

        uint32_t stride = (static_cast<uint32_t>(w) + 7u) & ~7u;
        if (pkt.movie_is_yuv && pkt.movie_interlaced && ((h & 1) == 0) && stride == static_cast<uint32_t>(w)) {
            // 60 fields/sec Bob deinterlacing: convert even rows -> Top field tex, odd rows -> Bottom field tex
            const uint8_t* y_p  = pkt.movie_yuv.data();
            const uint8_t* cb_p = y_p + y_sz;
            const uint8_t* cr_p = cb_p + c_sz;
            int fh = h >> 1;
            auto* top_dst = static_cast<uint32_t*>(dst);
            auto* bot_dst = top_dst + static_cast<size_t>(w) * static_cast<size_t>(fh);
            Mpeg2Decoder::yuv420_to_rgba8_fields(y_p, cb_p, cr_p, w, h, top_dst, bot_dst);

            int field_order[2] = { pkt.movie_tff ? 0 : 1, pkt.movie_tff ? 1 : 0 };
            float inv_fh = 1.0f / static_cast<float>(fh);
            for (int step = 0; step < 2; ++step) {
                int f = field_order[step];
                // Sub-pixel vertical alignment (+0.25 field texel for Top, -0.25 for Bottom) eliminates Bob jitter
                float dv = (f == 0) ? (0.25f * inv_fh) : (-0.25f * inv_fh);
                draw_movie_quad(&movie_field_tex_[movie_tex_idx_][f], dv, 1.0f + dv);
            }
            return;
        }

        if (pkt.movie_is_yuv && stride == static_cast<uint32_t>(w)) {
            // Core 1 performs NEON YUV420->RGBA8 directly into CDRAM texture memory while Core 0+2 decode next frame
            const uint8_t* y_p  = pkt.movie_yuv.data();
            const uint8_t* cb_p = y_p + y_sz;
            const uint8_t* cr_p = cb_p + c_sz;
            Mpeg2Decoder::yuv420_to_rgba8_rows(y_p, cb_p, cr_p, w, 0, h, static_cast<uint32_t*>(dst));
        } else if (!pkt.movie_is_yuv && stride == static_cast<uint32_t>(w)) {
            std::memcpy(dst, pkt.movie_rgba.data(), y_sz * 4u);
        } else if (!pkt.movie_is_yuv) {
            auto* dst32 = static_cast<uint32_t*>(dst);
            const uint32_t* src32 = pkt.movie_rgba.data();
            for (int y = 0; y < h; ++y) {
                std::memcpy(dst32 + static_cast<size_t>(y) * stride,
                            src32 + static_cast<size_t>(y) * static_cast<size_t>(w),
                            static_cast<size_t>(w) * 4u);
            }
        }

        draw_movie_quad(&movie_tex_[movie_tex_idx_], 0.0f, 1.0f);
    }

    void build_interpolated_verts(const GxmFramePacket& pkt, float alpha) {
        size_t n_cur = std::min(pkt.verts_count, static_cast<size_t>(kRingVertCap));
        std::memcpy(interp_verts_.get(), pkt.verts.get(), n_cur * sizeof(GxmVertex));
        interp_verts_count_ = n_cur;
        interp_cmds_.clear();
        if (!prev_valid_ || prev_verts_count_ == 0 || n_cur == 0) {
            interp_cmds_ = pkt.cmds;
            return;
        }

        // Compute coherent screen-space scroll vector for battle floor tilemaps directly from
        // the rendered prev/cur floor quads (zero H3D 1-frame queue lag, auto-rejects zoom/cuts).
        // Battle floor tiles are dynamically split/clipped at viewport edges on every scroll step,
        // so per-quad UV matching causes edge-tile seams and block flicker. Instead, shift all
        // previous and current battle-BG tiles by one exact consensus delta so edges stay seamlessly covered.
        bool coherent_bg = false;
        float bg_dx = 0.0f, bg_dy = 0.0f;
        const GxmVertex* pv = prev_verts_.get();
        {
            constexpr size_t kMaxBgQuads = 128;
            BattleBgQuad prev_bg_quads[kMaxBgQuads];
            BattleBgQuad cur_bg_quads[kMaxBgQuads];
            size_t prev_bg_n = 0;
            size_t cur_bg_n = 0;
            auto collect_bg_quads = [](const std::vector<GxmDrawCmd>& cmds,
                                       const GxmVertex* verts, size_t verts_cnt,
                                       BattleBgQuad* out, size_t& out_n) {
                for (const auto& cmd : cmds) {
                    if (!cmd.is_battle_bg || !cmd.textured) continue;
                    if ((cmd.vtx_count % 6u) != 0 || cmd.vtx_start + cmd.vtx_count > verts_cnt) continue;
                    for (size_t off = 0; off < cmd.vtx_count && out_n < kMaxBgQuads; off += 6u) {
                        const GxmVertex* q = verts + cmd.vtx_start + off;
                        float min_x = q[0].x, max_x = q[0].x;
                        float min_y = q[0].y, max_y = q[0].y;
                        float min_u = q[0].u, max_u = q[0].u;
                        float min_v = q[0].v, max_v = q[0].v;
                        for (int k = 1; k < 6; ++k) {
                            if (q[k].x < min_x) min_x = q[k].x;
                            if (q[k].x > max_x) max_x = q[k].x;
                            if (q[k].y < min_y) min_y = q[k].y;
                            if (q[k].y > max_y) max_y = q[k].y;
                            if (q[k].u < min_u) min_u = q[k].u;
                            if (q[k].u > max_u) max_u = q[k].u;
                            if (q[k].v < min_v) min_v = q[k].v;
                            if (q[k].v > max_v) max_v = q[k].v;
                        }
                        out[out_n++] = { cmd.tex_key, min_x, min_y, max_x - min_x, max_y - min_y,
                                         min_u, min_v, max_u, max_v };
                    }
                }
            };
            collect_bg_quads(prev_cmds_, pv, prev_verts_count_, prev_bg_quads, prev_bg_n);
            collect_bg_quads(pkt.cmds, pkt.verts.get(), n_cur, cur_bg_quads, cur_bg_n);
            if (prev_bg_n > 0 && cur_bg_n > 0) {
                coherent_bg = compute_battle_bg_scroll_delta(prev_bg_quads, prev_bg_n,
                                                             cur_bg_quads, cur_bg_n,
                                                             bg_dx, bg_dy);
            }
        }
        const bool shift_bg = coherent_bg && (std::fabs(bg_dx) > 0.01f || std::fabs(bg_dy) > 0.01f);

        quad_matcher_.clear();
        cur_quads_cache_.clear();

        // Index previous frame non-BG quads (6-vertex sprites) into 64x64px 2D spatial hash.
        // Reuse cached AABBs from the previous frame when available to cut per-quad min/max work in half.
        if (!prev_quads_cache_.empty()) {
            quad_matcher_.reserve(prev_quads_cache_.size());
            for (const auto& pq : prev_quads_cache_) {
                quad_matcher_.add_prev(
                    pq.tex_key, pq.vtx_start,
                    pq.cx, pq.cy, pq.w, pq.h,
                    pq.u0, pq.v0, pq.u1, pq.v1,
                    pq.flags);
            }
        } else {
            for (const auto& cmd : prev_cmds_) {
                if (cmd.is_battle_bg) continue;
                if ((cmd.vtx_count % 6u) != 0 || cmd.vtx_start + cmd.vtx_count > prev_verts_count_) continue;
                uint8_t fl = (cmd.textured ? 1u : 0u) | (cmd.modulate ? 2u : 0u) |
                             (cmd.blend.enabled ? 4u : 0u) | static_cast<uint8_t>((cmd.blend.c & 3u) << 3);
                for (size_t off = 0; off < cmd.vtx_count; off += 6u) {
                    const GxmVertex* q = pv + cmd.vtx_start + off;
                    float min_x = q[0].x, max_x = q[0].x;
                    float min_y = q[0].y, max_y = q[0].y;
                    float min_u = q[0].u, max_u = q[0].u;
                    float min_v = q[0].v, max_v = q[0].v;
                    for (int k = 1; k < 6; ++k) {
                        if (q[k].x < min_x) min_x = q[k].x;
                        if (q[k].x > max_x) max_x = q[k].x;
                        if (q[k].y < min_y) min_y = q[k].y;
                        if (q[k].y > max_y) max_y = q[k].y;
                        if (q[k].u < min_u) min_u = q[k].u;
                        if (q[k].u > max_u) max_u = q[k].u;
                        if (q[k].v < min_v) min_v = q[k].v;
                        if (q[k].v > max_v) max_v = q[k].v;
                    }
                    quad_matcher_.add_prev(
                        cmd.tex_key,
                        static_cast<uint32_t>(cmd.vtx_start + off),
                        0.5f * (min_x + max_x),
                        0.5f * (min_y + max_y),
                        max_x - min_x,
                        max_y - min_y,
                        min_u, min_v, max_u, max_v,
                        fl);
                }
            }
        }

        // Match current frame non-BG quads against previous frame; shift battle-BG quads coherently
        GxmVertex* iv = interp_verts_.get();
        const float prev_bg_sx = alpha * bg_dx;
        const float prev_bg_sy = alpha * bg_dy;
        const float cur_bg_sx  = -(1.0f - alpha) * bg_dx;
        const float cur_bg_sy  = -(1.0f - alpha) * bg_dy;
        bool emitted_prev_bg = false;

        interp_cmds_.reserve(pkt.cmds.size() + (shift_bg ? 64u : 0u));
        for (const auto& cmd : pkt.cmds) {
            if (cmd.is_battle_bg) {
                if (shift_bg) {
                    if (!emitted_prev_bg) {
                        emitted_prev_bg = true;
                        for (const auto& pcmd : prev_cmds_) {
                            if (!pcmd.is_battle_bg || pcmd.vtx_count == 0 ||
                                pcmd.vtx_start + pcmd.vtx_count > prev_verts_count_) {
                                continue;
                            }
                            if (interp_verts_count_ + pcmd.vtx_count > kRingVertCap) break;
                            size_t dst_start = interp_verts_count_;
                            GxmVertex* dst = iv + dst_start;
                            const GxmVertex* src = pv + pcmd.vtx_start;
                            for (size_t k = 0; k < pcmd.vtx_count; ++k) {
                                dst[k] = src[k];
                                dst[k].x += prev_bg_sx;
                                dst[k].y += prev_bg_sy;
                            }
                            interp_verts_count_ += pcmd.vtx_count;
                            GxmDrawCmd moved = pcmd;
                            moved.vtx_start = dst_start;
                            interp_cmds_.push_back(moved);
                        }
                    }
                    if (cmd.vtx_start + cmd.vtx_count <= n_cur) {
                        GxmVertex* dst = iv + cmd.vtx_start;
                        for (size_t k = 0; k < cmd.vtx_count; ++k) {
                            dst[k].x += cur_bg_sx;
                            dst[k].y += cur_bg_sy;
                        }
                    }
                }
                interp_cmds_.push_back(cmd);
                continue;
            }

            interp_cmds_.push_back(cmd);
            if ((cmd.vtx_count % 6u) != 0 || cmd.vtx_start + cmd.vtx_count > n_cur) continue;
            uint8_t fl = (cmd.textured ? 1u : 0u) | (cmd.modulate ? 2u : 0u) |
                         (cmd.blend.enabled ? 4u : 0u) | static_cast<uint8_t>((cmd.blend.c & 3u) << 3);
            for (size_t off = 0; off < cmd.vtx_count; off += 6u) {
                GxmVertex* q = iv + cmd.vtx_start + off;
                float min_x = q[0].x, max_x = q[0].x;
                float min_y = q[0].y, max_y = q[0].y;
                float min_u = q[0].u, max_u = q[0].u;
                float min_v = q[0].v, max_v = q[0].v;
                for (int k = 1; k < 6; ++k) {
                    if (q[k].x < min_x) min_x = q[k].x;
                    if (q[k].x > max_x) max_x = q[k].x;
                    if (q[k].y < min_y) min_y = q[k].y;
                    if (q[k].y > max_y) max_y = q[k].y;
                    if (q[k].u < min_u) min_u = q[k].u;
                    if (q[k].u > max_u) max_u = q[k].u;
                    if (q[k].v < min_v) min_v = q[k].v;
                    if (q[k].v > max_v) max_v = q[k].v;
                }

                float cx = 0.5f * (min_x + max_x);
                float cy = 0.5f * (min_y + max_y);
                float qw = max_x - min_x;
                float qh = max_y - min_y;

                cur_quads_cache_.push_back({
                    cmd.tex_key,
                    static_cast<uint32_t>(cmd.vtx_start + off),
                    cx, cy, qw, qh,
                    min_u, min_v, max_u, max_v,
                    fl
                });

                float best_d2 = 0.0f;
                int best = quad_matcher_.match_and_consume(
                    cmd.tex_key, fl, cmd.textured,
                    cx, cy, qw, qh,
                    min_u, min_v, max_u, max_v,
                    best_d2);
                if (best >= 0) {
                    const GxmVertex* pq = pv + quad_matcher_.quads()[best].vtx_start;
                    if (cmd.textured && best_d2 > 0.01f) {
                        for (int k = 0; k < 6; ++k) {
                            q[k].x = pq[k].x + (q[k].x - pq[k].x) * alpha;
                            q[k].y = pq[k].y + (q[k].y - pq[k].y) * alpha;
                            q[k].a = pq[k].a + (q[k].a - pq[k].a) * alpha;
                        }
                    } else {
                        for (int k = 0; k < 6; ++k) {
                            q[k].a = pq[k].a + (q[k].a - pq[k].a) * alpha;
                        }
                    }
                }
            }
        }
    }

    void submit_scene_with_verts(const GxmVertex* verts, size_t verts_count,
                                 const std::vector<GxmDrawCmd>& cmds) {
        begin_scene_internal(true);
        if (!in_scene_ || !vtx_buf_[back_idx_] || !idx_buf_) return;

        if (verts_count > 0) {
            size_t n_copy = std::min(verts_count, static_cast<size_t>(kRingVertCap));
            std::memcpy(vtx_buf_[back_idx_], verts, n_copy * sizeof(GxmVertex));
        }

        for (const auto& cmd : cmds) {
            if (cmd.vtx_count < 3 || cmd.vtx_start + cmd.vtx_count > kRingVertCap) continue;
            SceGxmDepthFunc dfunc = SCE_GXM_DEPTH_FUNC_ALWAYS;
            if (cmd.dtest.enabled && cmd.dtest.ztst >= 2) {
                dfunc = (cmd.dtest.ztst == 2) ? SCE_GXM_DEPTH_FUNC_GREATER_EQUAL : SCE_GXM_DEPTH_FUNC_GREATER;
            }
            SceGxmDepthWriteMode dwrite = cmd.dtest.zwrite ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED;

            bool use_tex = cmd.textured;
            const SceGxmTexture* tex_ptr = nullptr;
            if (use_tex) {
                if (cmd.tex_key == last_tex_key_ && last_tex_ptr_ != nullptr) {
                    tex_ptr = last_tex_ptr_;
                } else {
                    if (GxmTexEntry* te = textures_.find(cmd.tex_key)) {
                        tex_ptr = &te->gxm_tex;
                        last_tex_key_ = cmd.tex_key;
                        last_tex_ptr_ = tex_ptr;
                    } else {
                        use_tex = false;
                    }
                }
            }
            bool need_atest = cmd.atest.enabled && cmd.atest.atst != 1u;
            SceGxmFragmentProgram* fp = select_fragment_program(cmd.blend, use_tex, cmd.modulate, need_atest);

            if (dfunc != cur_dfunc_) {
                sceGxmSetFrontDepthFunc(ctx_, dfunc);
                sceGxmSetBackDepthFunc(ctx_, dfunc);
                cur_dfunc_ = dfunc;
            }
            if (dwrite != cur_dwrite_) {
                sceGxmSetFrontDepthWriteEnable(ctx_, dwrite);
                sceGxmSetBackDepthWriteEnable(ctx_, dwrite);
                cur_dwrite_ = dwrite;
            }
            if (fp != cur_fp_) {
                sceGxmSetFragmentProgram(ctx_, fp);
                cur_fp_ = fp;
            }

            if (use_tex && tex_ptr) {
                if (cur_tex_key_ != cmd.tex_key) {
                    sceGxmSetFragmentTexture(ctx_, 0, tex_ptr);
                    cur_tex_key_ = cmd.tex_key;
                }
            } else if (need_atest) {
                if (dummy_tex_data_ && cur_tex_key_ != UINT64_MAX) {
                    sceGxmSetFragmentTexture(ctx_, 0, &dummy_tex_);
                    cur_tex_key_ = UINT64_MAX;
                }
            }

            if (need_atest) {
                float flags_uni[4] = {
                    use_tex ? 1.0f : 0.0f,
                    cmd.modulate ? 1.0f : 0.0f,
                    1.0f,
                    static_cast<float>(cmd.atest.atst)
                };
                float aref_uni[4] = { static_cast<float>(cmd.atest.aref), 0.0f, 0.0f, 0.0f };
                void* f_uni_buf = nullptr;
                if (sceGxmReserveFragmentDefaultUniformBuffer(ctx_, &f_uni_buf) >= 0 && f_uni_buf) {
                    if (u_flags_)     sceGxmSetUniformDataF(f_uni_buf, u_flags_, 0, 4, flags_uni);
                    if (u_alpha_ref_) sceGxmSetUniformDataF(f_uni_buf, u_alpha_ref_, 0, 4, aref_uni);
                }
            }

            auto* base_vtx = static_cast<GxmVertex*>(vtx_buf_[back_idx_]) + cmd.vtx_start;
            sceGxmSetVertexStream(ctx_, 0, base_vtx);
            sceGxmDraw(ctx_, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
                       static_cast<uint16_t*>(idx_buf_), cmd.vtx_count);
        }

        int err_e = sceGxmEndScene(ctx_, nullptr, nullptr);
        in_scene_ = false;
        sceGxmPadHeartbeat(&fb_surf_[back_idx_], fb_sync_[back_idx_]);
        DisplayCallbackData cb{ fb_data_[back_idx_] };
        int err_q = sceGxmDisplayQueueAddEntry(fb_sync_[front_idx_], fb_sync_[back_idx_], &cb);
        if ((err_e < 0 || err_q < 0) && !logged_draw_err_) {
            std::printf("[GXM] render_packet err: EndScene=0x%08X QueueAdd=0x%08X\n",
                        unsigned(err_e), unsigned(err_q));
            logged_draw_err_ = true;
        }
        front_idx_ = back_idx_;
        back_idx_  = (back_idx_ + 1) % kDisplayBuffers;
    }

    void render_packet_on_gxm(const GxmFramePacket& pkt) {
        if (pkt.is_movie_frame) {
            render_movie_packet_on_gxm(pkt);
            return;
        }
        uint64_t t_start = sceKernelGetProcessTimeWide();
        if (pkt.reset_arena) {
            sceGxmFinish(ctx_);
            textures_.clear();
            cur_tex_key_ = 0;
            last_tex_key_ = 0;
            last_tex_ptr_ = nullptr;
            tex_arena_used_ = 0;
            prev_valid_ = false;
            prev_quads_cache_.clear();
            prev_battle_cam_valid_ = false;
        }
        for (const auto& up : pkt.uploads) {
            if (up.reset_before) {
                sceGxmFinish(ctx_);
                textures_.clear();
                cur_tex_key_ = 0;
                last_tex_key_ = 0;
                last_tex_ptr_ = nullptr;
                tex_arena_used_ = 0;
                prev_valid_ = false;
                prev_quads_cache_.clear();
                prev_battle_cam_valid_ = false;
            }
            if (up.pixels) {
                upload_texture_gxm(up.key, up.w, up.h, up.pixels);
            }
        }

        // Preserve the currently displayed framebuffer when the game calls VSync without
        // issuing any draw calls (e.g., 1-2 frame ALLPAC asset loads during character stand
        // expression/pose changes). Matches real PS2 hardware where sceGsSyncV does not clear.
        int extra = std::clamp(pkt.extra_vsyncs, 0, 4);
        if (!pkt.has_game_draws && has_presented_game_frame_) {
            for (int step = 0; step <= extra; ++step) {
                sceDisplayWaitVblankStart();
            }
            uint64_t t_end = sceKernelGetProcessTimeWide();
            perf_render_us_.fetch_add(t_end - t_start, std::memory_order_relaxed);
            perf_render_frames_.fetch_add(1u, std::memory_order_relaxed);
            return;
        }

        // Emit interpolated intermediate frames across extra VSyncs (e.g., 30Hz logic -> 60fps smooth display)
        bool built_cur_quads = false;
        if (extra > 0 && prev_valid_ && prev_verts_ && interp_verts_ && pkt.verts_count > 0) {
            for (int step = 1; step <= extra; ++step) {
                float alpha = static_cast<float>(step) / static_cast<float>(extra + 1);
                build_interpolated_verts(pkt, alpha);
                built_cur_quads = true;
                submit_scene_with_verts(interp_verts_.get(), interp_verts_count_, interp_cmds_);
            }
        } else if (extra > 0) {
            for (int step = 0; step < extra; ++step) {
                submit_scene_with_verts(pkt.verts.get(), pkt.verts_count, pkt.cmds);
            }
        }

        submit_scene_with_verts(pkt.verts.get(), pkt.verts_count, pkt.cmds);
        if (pkt.has_game_draws) {
            has_presented_game_frame_ = true;
        }

        // Snapshot current frame for next frame's 60fps motion interpolation
        if (prev_verts_) {
            size_t n_snap = std::min(pkt.verts_count, static_cast<size_t>(kRingVertCap));
            if (n_snap > 0) {
                std::memcpy(prev_verts_.get(), pkt.verts.get(), n_snap * sizeof(GxmVertex));
            }
            prev_verts_count_ = n_snap;
            prev_cmds_ = pkt.cmds;
            if (built_cur_quads && n_snap > 0) {
                prev_quads_cache_.swap(cur_quads_cache_);
            } else {
                prev_quads_cache_.clear();
            }
            prev_valid_ = (n_snap > 0);
            prev_battle_cam_valid_ = (n_snap > 0) && pkt.battle_cam_valid;
            prev_battle_cam_x_ = pkt.battle_cam_x;
            prev_battle_cam_y_ = pkt.battle_cam_y;
        }

        uint64_t t_end = sceKernelGetProcessTimeWide();
        perf_render_us_.fetch_add(t_end - t_start, std::memory_order_relaxed);
        perf_render_frames_.fetch_add(1u, std::memory_order_relaxed);
        perf_render_cmds_.fetch_add(pkt.cmds.size(), std::memory_order_relaxed);
    }

    static void convert_vertices(GxmVertex* dst, const GsVertex* verts, size_t count) {
        constexpr float kInv255 = 1.0f / 255.0f;
        GxmVertex tmp[16];
        size_t i = 0;
        while (i < count) {
            size_t chunk = std::min<size_t>(16u, count - i);
            for (size_t k = 0; k < chunk; ++k) {
                const GsVertex& v = verts[i + k];
                float z = v.z;
                if (z < 0.0f) z = 0.0f;
                else if (z > 1.0f) z = 1.0f;
                tmp[k].x = v.x;
                tmp[k].y = v.y;
                tmp[k].z = z;
                tmp[k].u = v.u;
                tmp[k].v = v.v;
                tmp[k].r = v.r * kInv255;
                tmp[k].g = v.g * kInv255;
                tmp[k].b = v.b * kInv255;
                tmp[k].a = v.a * kInv255;
            }
            // Burst-copy into uncached GPU vertex ring buffer to engage ARMv7 write combining
            std::memcpy(dst + i, tmp, chunk * sizeof(GxmVertex));
            i += chunk;
        }
    }

    void begin_scene_internal(bool clear_bg) {
        int err = sceGxmBeginScene(ctx_, 0, render_target_, nullptr, nullptr,
                                   fb_sync_[back_idx_], &fb_surf_[back_idx_],
                                   depth_data_ ? &depth_surf_ : nullptr);
        if (err < 0) {
            std::fprintf(stderr, "[GXM] sceGxmBeginScene failed: 0x%08X\n", unsigned(err));
            return;
        }
        in_scene_ = true;
        sceGxmSetViewport(ctx_,
                          kVitaWidth * 0.5f,  kVitaWidth * 0.5f,
                          kVitaHeight * 0.5f, -kVitaHeight * 0.5f,
                          0.0f, 1.0f);
        sceGxmSetRegionClip(ctx_, SCE_GXM_REGION_CLIP_NONE, 0, 0, kVitaWidth - 1, kVitaHeight - 1);
        sceGxmSetCullMode(ctx_, SCE_GXM_CULL_NONE);
        sceGxmSetFrontDepthFunc(ctx_, SCE_GXM_DEPTH_FUNC_ALWAYS);
        sceGxmSetBackDepthFunc(ctx_, SCE_GXM_DEPTH_FUNC_ALWAYS);
        sceGxmSetFrontDepthWriteEnable(ctx_, SCE_GXM_DEPTH_WRITE_DISABLED);
        sceGxmSetBackDepthWriteEnable(ctx_, SCE_GXM_DEPTH_WRITE_DISABLED);
        if (clear_bg) {
            clear_scene_bg(0.0f, 0.0f, 0.0f, 1.0f);
        }
        // Native 960x544 pixel coordinate system (vertices are already transformed by DisplayTransform)
        vp_uni_[0] = 2.0f / static_cast<float>(kVitaWidth);
        vp_uni_[1] = 2.0f / static_cast<float>(kVitaHeight);
        vp_uni_[2] = 1.0f;
        vp_uni_[3] = 1.0f;
        if (gs_vp_) {
            sceGxmSetVertexProgram(ctx_, gs_vp_);
            // Upload shared frame viewport uniform once per scene (ref/mh3-wii precomputed-draws.md)
            void* v_uni_buf = nullptr;
            sceGxmReserveVertexDefaultUniformBuffer(ctx_, &v_uni_buf);
            if (v_uni_buf && u_viewport_) {
                sceGxmSetUniformDataF(v_uni_buf, u_viewport_, 0, 4, vp_uni_);
            }
        }
        cur_fp_      = nullptr;
        cur_tex_key_ = 0;
        cur_dfunc_   = SCE_GXM_DEPTH_FUNC_ALWAYS;
        cur_dwrite_  = SCE_GXM_DEPTH_WRITE_DISABLED;
    }

    void flush_batch() {
        if (!batch_active_ || batch_count_ == 0 || !in_scene_ || !vtx_buf_[back_idx_] || !idx_buf_) {
            batch_active_ = false;
            batch_count_  = 0;
            return;
        }
        if (batch_dfunc_ != cur_dfunc_) {
            sceGxmSetFrontDepthFunc(ctx_, batch_dfunc_);
            sceGxmSetBackDepthFunc(ctx_, batch_dfunc_);
            cur_dfunc_ = batch_dfunc_;
        }
        if (batch_dwrite_ != cur_dwrite_) {
            sceGxmSetFrontDepthWriteEnable(ctx_, batch_dwrite_);
            sceGxmSetBackDepthWriteEnable(ctx_, batch_dwrite_);
            cur_dwrite_ = batch_dwrite_;
        }
        if (batch_fp_ != cur_fp_) {
            sceGxmSetFragmentProgram(ctx_, batch_fp_);
            cur_fp_ = batch_fp_;
        }

        bool use_tex = batch_use_tex_ && (batch_tex_ptr_ != nullptr);
        bool need_atest = batch_atest_.enabled && batch_atest_.atst != 1u;
        if (use_tex) {
            if (cur_tex_key_ != batch_tex_key_) {
                sceGxmSetFragmentTexture(ctx_, 0, batch_tex_ptr_);
                cur_tex_key_ = batch_tex_key_;
            }
        } else if (need_atest) {
            if (dummy_tex_data_ && cur_tex_key_ != UINT64_MAX) {
                sceGxmSetFragmentTexture(ctx_, 0, &dummy_tex_);
                cur_tex_key_ = UINT64_MAX;
            }
        }

        if (need_atest) {
            float flags_uni[4] = {
                use_tex ? 1.0f : 0.0f,
                batch_modulate_ ? 1.0f : 0.0f,
                1.0f,
                static_cast<float>(batch_atest_.atst)
            };
            float aref_uni[4] = { static_cast<float>(batch_atest_.aref), 0.0f, 0.0f, 0.0f };
            void* f_uni_buf = nullptr;
            int err_fu = sceGxmReserveFragmentDefaultUniformBuffer(ctx_, &f_uni_buf);
            if (err_fu < 0 && !logged_draw_err_) {
                std::printf("[GXM] ReserveFragUniform err=0x%08X\n", unsigned(err_fu));
                logged_draw_err_ = true;
            }
            if (f_uni_buf) {
                if (u_flags_)     sceGxmSetUniformDataF(f_uni_buf, u_flags_, 0, 4, flags_uni);
                if (u_alpha_ref_) sceGxmSetUniformDataF(f_uni_buf, u_alpha_ref_, 0, 4, aref_uni);
            }
        }

        auto* base_vtx = static_cast<GxmVertex*>(vtx_buf_[back_idx_]) + batch_start_;
        sceGxmSetVertexStream(ctx_, 0, base_vtx);
        int err_d = sceGxmDraw(ctx_, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
                               static_cast<uint16_t*>(idx_buf_), batch_count_);
        if (err_d < 0 && !logged_draw_err_) {
            std::printf("[GXM] sceGxmDraw err=0x%08X (batch=%lu)\n",
                        unsigned(err_d), static_cast<unsigned long>(batch_count_));
            logged_draw_err_ = true;
        }
        batch_active_ = false;
        batch_count_  = 0;
    }

    void clear_scene_bg(float r, float g, float b, float a) {
        if (!in_scene_ || !clear_vp_ || !clear_fp_ || !clear_vtx_buf_ || !idx_buf_) return;
        sceGxmSetFrontDepthFunc(ctx_, SCE_GXM_DEPTH_FUNC_ALWAYS);
        sceGxmSetBackDepthFunc(ctx_, SCE_GXM_DEPTH_FUNC_ALWAYS);
        sceGxmSetFrontDepthWriteEnable(ctx_, SCE_GXM_DEPTH_WRITE_DISABLED);
        sceGxmSetBackDepthWriteEnable(ctx_, SCE_GXM_DEPTH_WRITE_DISABLED);
        sceGxmSetVertexProgram(ctx_, clear_vp_);
        sceGxmSetFragmentProgram(ctx_, clear_fp_);
        float col[4] = { r, g, b, a };
        void* f_uni = nullptr;
        sceGxmReserveFragmentDefaultUniformBuffer(ctx_, &f_uni);
        if (f_uni && u_clear_color_) {
            sceGxmSetUniformDataF(f_uni, u_clear_color_, 0, 4, col);
        }
        sceGxmSetVertexStream(ctx_, 0, clear_vtx_buf_);
        sceGxmDraw(ctx_, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
                   static_cast<uint16_t*>(idx_buf_), 6);
    }

    bool init_hardware_shaders() {
        constexpr uint32_t kPatcherBufSize = 128 * 1024;
        constexpr uint32_t kPatcherUsseSize = 128 * 1024;
        patcher_buf_ = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, kPatcherBufSize, 4,
                                 SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE, &patcher_buf_uid_);
        patcher_vtx_usse_ = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, kPatcherUsseSize, 4096,
                                      0, &patcher_vtx_usse_uid_);
        patcher_frag_usse_ = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, kPatcherUsseSize, 4096,
                                       0, &patcher_frag_usse_uid_);
        if (!patcher_buf_ || !patcher_vtx_usse_ || !patcher_frag_usse_) {
            std::fprintf(stderr, "[GXM] Shader patcher memory allocation failed\n");
            return false;
        }
        uint32_t vtx_usse_offset = 0;
        uint32_t frag_usse_offset = 0;
        int err = sceGxmMapVertexUsseMemory(patcher_vtx_usse_, kPatcherUsseSize, &vtx_usse_offset);
        if (err < 0) {
            std::fprintf(stderr, "[GXM] sceGxmMapVertexUsseMemory failed: 0x%08X\n", unsigned(err));
            return false;
        }
        err = sceGxmMapFragmentUsseMemory(patcher_frag_usse_, kPatcherUsseSize, &frag_usse_offset);
        if (err < 0) {
            std::fprintf(stderr, "[GXM] sceGxmMapFragmentUsseMemory failed: 0x%08X\n", unsigned(err));
            return false;
        }

        SceGxmShaderPatcherParams sp{};
        sp.userData            = nullptr;
        sp.hostAllocCallback   = patcher_host_alloc;
        sp.hostFreeCallback    = patcher_host_free;
        sp.bufferAllocCallback = nullptr;
        sp.bufferFreeCallback  = nullptr;
        sp.bufferMem           = patcher_buf_;
        sp.bufferMemSize       = kPatcherBufSize;
        sp.vertexUsseMem       = patcher_vtx_usse_;
        sp.vertexUsseMemSize   = kPatcherUsseSize;
        sp.vertexUsseOffset    = vtx_usse_offset;
        sp.fragmentUsseMem     = patcher_frag_usse_;
        sp.fragmentUsseMemSize = kPatcherUsseSize;
        sp.fragmentUsseOffset  = frag_usse_offset;
        err = sceGxmShaderPatcherCreate(&sp, &patcher_);
        if (err < 0) {
            std::fprintf(stderr, "[GXM] sceGxmShaderPatcherCreate failed: 0x%08X\n", unsigned(err));
            return false;
        }

        const auto* v_prog = reinterpret_cast<const SceGxmProgram*>(g_gxm_gs_v_gxp);
        const auto* f_prog = reinterpret_cast<const SceGxmProgram*>(g_gxm_gs_f_gxp);
        const auto* f_tex_mod_prog = reinterpret_cast<const SceGxmProgram*>(g_gxm_gs_f_tex_mod_gxp);
        const auto* f_tex_decal_prog = reinterpret_cast<const SceGxmProgram*>(g_gxm_gs_f_tex_decal_gxp);
        const auto* f_col_prog = reinterpret_cast<const SceGxmProgram*>(g_gxm_gs_f_col_gxp);
        if (sceGxmShaderPatcherRegisterProgram(patcher_, v_prog, &gs_v_id_) < 0) return false;
        if (sceGxmShaderPatcherRegisterProgram(patcher_, f_prog, &gs_f_id_) < 0) return false;
        if (sceGxmShaderPatcherRegisterProgram(patcher_, f_tex_mod_prog, &gs_f_tex_mod_id_) < 0) return false;
        if (sceGxmShaderPatcherRegisterProgram(patcher_, f_tex_decal_prog, &gs_f_tex_decal_id_) < 0) return false;
        if (sceGxmShaderPatcherRegisterProgram(patcher_, f_col_prog, &gs_f_col_id_) < 0) return false;

        const SceGxmProgramParameter* p_pos = sceGxmProgramFindParameterByName(v_prog, "a_pos");
        const SceGxmProgramParameter* p_uv  = sceGxmProgramFindParameterByName(v_prog, "a_uv");
        const SceGxmProgramParameter* p_col = sceGxmProgramFindParameterByName(v_prog, "a_col");
        if (!p_pos || !p_uv || !p_col) return false;
        u_viewport_  = sceGxmProgramFindParameterByName(v_prog, "u_viewport");
        u_flags_     = sceGxmProgramFindParameterByName(f_prog, "u_flags");
        u_alpha_ref_ = sceGxmProgramFindParameterByName(f_prog, "u_alpha_ref");

        SceGxmVertexAttribute attrs[3]{};
        attrs[0].streamIndex    = 0;
        attrs[0].offset         = offsetof(GxmVertex, x);
        attrs[0].format         = SCE_GXM_ATTRIBUTE_FORMAT_F32;
        attrs[0].componentCount = 3;
        attrs[0].regIndex       = sceGxmProgramParameterGetResourceIndex(p_pos);

        attrs[1].streamIndex    = 0;
        attrs[1].offset         = offsetof(GxmVertex, u);
        attrs[1].format         = SCE_GXM_ATTRIBUTE_FORMAT_F32;
        attrs[1].componentCount = 2;
        attrs[1].regIndex       = sceGxmProgramParameterGetResourceIndex(p_uv);

        attrs[2].streamIndex    = 0;
        attrs[2].offset         = offsetof(GxmVertex, r);
        attrs[2].format         = SCE_GXM_ATTRIBUTE_FORMAT_F32;
        attrs[2].componentCount = 4;
        attrs[2].regIndex       = sceGxmProgramParameterGetResourceIndex(p_col);

        SceGxmVertexStream stream{};
        stream.stride      = sizeof(GxmVertex);
        stream.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;

        if (sceGxmShaderPatcherCreateVertexProgram(patcher_, gs_v_id_, attrs, 3, &stream, 1, &gs_vp_) < 0)
            return false;

        // Standard alpha blend, SrcAlpha additive, and DstAlpha additive (2-pass ADV stand/face mask compositing)
        SceGxmBlendInfo alpha_bi{};
        alpha_bi.colorMask = SCE_GXM_COLOR_MASK_ALL;
        alpha_bi.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
        alpha_bi.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
        alpha_bi.colorSrc  = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
        alpha_bi.colorDst  = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        alpha_bi.alphaSrc  = SCE_GXM_BLEND_FACTOR_ONE;
        alpha_bi.alphaDst  = SCE_GXM_BLEND_FACTOR_ZERO;
        SceGxmBlendInfo add_bi = alpha_bi;
        add_bi.colorSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
        add_bi.colorDst = SCE_GXM_BLEND_FACTOR_ONE;
        SceGxmBlendInfo dst_alpha_add_bi = alpha_bi;
        dst_alpha_add_bi.colorSrc = SCE_GXM_BLEND_FACTOR_DST_ALPHA;
        dst_alpha_add_bi.colorDst = SCE_GXM_BLEND_FACTOR_ONE;
        const SceGxmBlendInfo* blend_infos[4] = { nullptr, &alpha_bi, &add_bi, &dst_alpha_add_bi };

        auto patch_4 = [&](SceGxmShaderPatcherId id, SceGxmFragmentProgram* out[4]) -> bool {
            for (int b = 0; b < 4; ++b) {
                if (sceGxmShaderPatcherCreateFragmentProgram(
                        patcher_, id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
                        SCE_GXM_MULTISAMPLE_NONE, blend_infos[b], v_prog, &out[b]) < 0)
                    return false;
            }
            return true;
        };
        if (!patch_4(gs_f_id_, gs_fp_atest_)) return false;
        if (!patch_4(gs_f_tex_mod_id_, gs_fp_tex_mod_)) return false;
        if (!patch_4(gs_f_tex_decal_id_, gs_fp_tex_decal_)) return false;
        if (!patch_4(gs_f_col_id_, gs_fp_col_)) return false;

        // Fullscreen clear shader
        const auto* cv_prog = reinterpret_cast<const SceGxmProgram*>(g_gxm_clear_v_gxp);
        const auto* cf_prog = reinterpret_cast<const SceGxmProgram*>(g_gxm_clear_f_gxp);
        if (sceGxmShaderPatcherRegisterProgram(patcher_, cv_prog, &clear_v_id_) >= 0 &&
            sceGxmShaderPatcherRegisterProgram(patcher_, cf_prog, &clear_f_id_) >= 0) {
            const SceGxmProgramParameter* cp_pos = sceGxmProgramFindParameterByName(cv_prog, "a_pos");
            u_clear_color_ = sceGxmProgramFindParameterByName(cf_prog, "u_clear_color");
            if (cp_pos) {
                SceGxmVertexAttribute cattr{};
                cattr.streamIndex    = 0;
                cattr.offset         = 0;
                cattr.format         = SCE_GXM_ATTRIBUTE_FORMAT_F32;
                cattr.componentCount = 2;
                cattr.regIndex       = sceGxmProgramParameterGetResourceIndex(cp_pos);
                SceGxmVertexStream cstream{};
                cstream.stride      = sizeof(float) * 2;
                cstream.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
                sceGxmShaderPatcherCreateVertexProgram(patcher_, clear_v_id_, &cattr, 1, &cstream, 1, &clear_vp_);
                sceGxmShaderPatcherCreateFragmentProgram(
                    patcher_, clear_f_id_, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
                    SCE_GXM_MULTISAMPLE_NONE, nullptr, cv_prog, &clear_fp_);
            }
        }
        clear_vtx_buf_ = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                   6 * 2 * sizeof(float), 16,
                                   SCE_GXM_MEMORY_ATTRIB_READ, &clear_vtx_uid_);
        if (clear_vtx_buf_) {
            static const float kQuad[12] = {
                -1.0f, -1.0f,  1.0f, -1.0f,  1.0f,  1.0f,
                -1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f
            };
            std::memcpy(clear_vtx_buf_, kQuad, sizeof(kQuad));
        }

        // 1x1 white dummy texture for untextured draws
        dummy_tex_data_ = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 8 * 8 * 4, 16,
                                    SCE_GXM_MEMORY_ATTRIB_READ, &dummy_tex_uid_);
        if (dummy_tex_data_) {
            std::memset(dummy_tex_data_, 0xFF, 8 * 8 * 4);
            sceGxmTextureInitLinear(&dummy_tex_, dummy_tex_data_,
                                    SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 8, 8, 0);
        }

        // Single GPU texture arena: try 48 MiB first (CDRAM then LPDDR), fall back to 32 MiB
        constexpr uint32_t kArenaCandidates[2] = { 48u * 1024u * 1024u, 32u * 1024u * 1024u };
        uint32_t allocated_cap = 0;
        const char* arena_kind = "NONE";
        for (uint32_t cand : kArenaCandidates) {
            tex_arena_base_ = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, cand, 256,
                                        SCE_GXM_MEMORY_ATTRIB_READ, &tex_arena_uid_);
            if (tex_arena_base_) {
                allocated_cap = cand;
                arena_kind = "CDRAM";
                break;
            }
            tex_arena_base_ = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, cand, 256,
                                        SCE_GXM_MEMORY_ATTRIB_READ, &tex_arena_uid_);
            if (tex_arena_base_) {
                allocated_cap = cand;
                arena_kind = "LPDDR_UNCACHE";
                break;
            }
        }
        if (!tex_arena_base_) {
            std::fprintf(stderr, "[GXM] Failed to allocate GPU texture arena\n");
            return false;
        }
        std::printf("[GXM] Texture arena: %u MiB (%s)\n", allocated_cap >> 20, arena_kind);
        tex_arena_cap_  = allocated_cap;
        tex_arena_used_ = 0;

        for (int i = 0; i < kDisplayBuffers; ++i) {
            vtx_buf_[i] = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                    kRingVertCap * sizeof(GxmVertex), 16,
                                    SCE_GXM_MEMORY_ATTRIB_READ, &vtx_buf_uid_[i]);
            if (!vtx_buf_[i]) return false;
        }
        idx_buf_ = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                             65536 * sizeof(uint16_t), 4,
                             SCE_GXM_MEMORY_ATTRIB_READ, &idx_buf_uid_);
        if (!idx_buf_) return false;
        auto* idx = static_cast<uint16_t*>(idx_buf_);
        for (uint32_t i = 0; i < 65536; ++i) idx[i] = static_cast<uint16_t>(i);
        return true;
    }
#else
    struct SwTex {
        int w = 0;
        int h = 0;
        std::vector<uint32_t> pixels;
    };

    void blit_sw_to_cdram(uint32_t* dst) {
        if (!dst || sw_fb_.empty()) return;
        // Scale 640x448 -> 776x544 centered in 960x544 (pillarboxed)
        constexpr int dst_w = 776;
        constexpr int dst_h = kVitaHeight;
        constexpr int off_x = (kVitaWidth - dst_w) / 2;
        for (int y = 0; y < dst_h; ++y) {
            int sy = (y * gs_h_) / dst_h;
            const uint32_t* src_row = sw_fb_.data() + static_cast<size_t>(sy) * gs_w_;
            uint32_t* dst_row = dst + static_cast<size_t>(y) * kVitaStride;
            for (int x = 0; x < dst_w; ++x) {
                int sx = (x * gs_w_) / dst_w;
                dst_row[off_x + x] = src_row[sx];
            }
        }
    }

    void draw_triangles_sw(const GsVertex* verts, size_t count,
                           uint64_t tex_key, bool textured, bool modulate) {
        const SwTex* tex = nullptr;
        if (textured) {
            auto it = sw_textures_.find(tex_key);
            if (it != sw_textures_.end() && !it->second.pixels.empty()) tex = &it->second;
        }
        auto edge = [](float ax, float ay, float bx, float by, float cx, float cy) {
            return (cx - ax) * (by - ay) - (cy - ay) * (bx - ax);
        };
        for (size_t i = 0; i + 2 < count; i += 3) {
            const GsVertex& v0 = verts[i];
            const GsVertex& v1 = verts[i + 1];
            const GsVertex& v2 = verts[i + 2];
            int min_x = std::max(sc_x0_, static_cast<int>(std::floor(std::min({v0.x, v1.x, v2.x}))));
            int max_x = std::min(sc_x1_ - 1, static_cast<int>(std::ceil(std::max({v0.x, v1.x, v2.x}))));
            int min_y = std::max(sc_y0_, static_cast<int>(std::floor(std::min({v0.y, v1.y, v2.y}))));
            int max_y = std::min(sc_y1_ - 1, static_cast<int>(std::ceil(std::max({v0.y, v1.y, v2.y}))));
            float area = edge(v0.x, v0.y, v1.x, v1.y, v2.x, v2.y);
            if (std::fabs(area) < 1e-4f) continue;
            float inv_area = 1.0f / area;

            for (int y = min_y; y <= max_y; ++y) {
                float py = y + 0.5f;
                for (int x = min_x; x <= max_x; ++x) {
                    float px = x + 0.5f;
                    float w0 = edge(v1.x, v1.y, v2.x, v2.y, px, py) * inv_area;
                    float w1 = edge(v2.x, v2.y, v0.x, v0.y, px, py) * inv_area;
                    float w2 = 1.0f - w0 - w1;
                    if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f) continue;

                    int cr = static_cast<int>(w0 * v0.r + w1 * v1.r + w2 * v2.r);
                    int cg = static_cast<int>(w0 * v0.g + w1 * v1.g + w2 * v2.g);
                    int cb = static_cast<int>(w0 * v0.b + w1 * v1.b + w2 * v2.b);
                    int ca = static_cast<int>(w0 * v0.a + w1 * v1.a + w2 * v2.a);

                    if (tex) {
                        float u = w0 * v0.u + w1 * v1.u + w2 * v2.u;
                        float v = w0 * v0.v + w1 * v1.v + w2 * v2.v;
                        int tx = std::max(0, std::min(tex->w - 1, static_cast<int>(u * tex->w)));
                        int ty = std::max(0, std::min(tex->h - 1, static_cast<int>(v * tex->h)));
                        uint32_t tp = tex->pixels[static_cast<size_t>(ty) * tex->w + tx];
                        int tr = tp & 0xFF, tg = (tp >> 8) & 0xFF, tb = (tp >> 16) & 0xFF, ta = (tp >> 24) & 0xFF;
                        if (modulate) {
                            cr = std::min(255, (tr * cr) >> 7);
                            cg = std::min(255, (tg * cg) >> 7);
                            cb = std::min(255, (tb * cb) >> 7);
                            ca = std::min(255, (ta * ca) >> 7);
                        } else {
                            cr = tr; cg = tg; cb = tb; ca = ta;
                        }
                    }
                    if (atest_.enabled && atest_.atst == 6 && ca <= atest_.aref) continue;
                    size_t idx = static_cast<size_t>(y) * gs_w_ + x;
                    if (blend_.enabled) {
                        uint32_t dp = sw_fb_[idx];
                        int dr = dp & 0xFF, dg = (dp >> 8) & 0xFF, db = (dp >> 16) & 0xFF;
                        int alpha = std::min(128, ca);
                        cr = std::min(255, (cr * alpha + dr * (128 - alpha)) >> 7);
                        cg = std::min(255, (cg * alpha + dg * (128 - alpha)) >> 7);
                        cb = std::min(255, (cb * alpha + db * (128 - alpha)) >> 7);
                    }
                    sw_fb_[idx] = 0xFF000000u | (static_cast<uint32_t>(cb) << 16) |
                                  (static_cast<uint32_t>(cg) << 8) | static_cast<uint32_t>(cr);
                }
            }
        }
    }

    std::vector<uint32_t> sw_fb_;
    std::vector<float>    sw_zbuf_;
    std::unordered_map<uint64_t, SwTex> sw_textures_;
#endif

    bool gxm_inited_ = false;
#if BFE_HAS_COMPILED_GXM_SHADERS
    bool in_scene_        = false;
    bool logged_draw_err_ = false;
#endif
    int  gs_w_ = 640, gs_h_ = 448;
    int  sc_x0_ = 0, sc_y0_ = 0, sc_x1_ = 640, sc_y1_ = 448;
    GsBlendState     blend_{};
    GsAlphaTestState atest_{};
    GsDepthTestState dtest_{};

    SceGxmContext*      ctx_           = nullptr;
    void*               host_ctx_mem_  = nullptr;
    SceGxmRenderTarget* render_target_ = nullptr;

    SceUID vdm_uid_ = -1, vtx_ring_uid_ = -1, frag_ring_uid_ = -1, frag_usse_uid_ = -1;
    void*  vdm_buf_ = nullptr;
    void*  vtx_ring_buf_ = nullptr;
    void*  frag_ring_buf_ = nullptr;
    void*  frag_usse_buf_ = nullptr;

    SceUID             fb_uid_[kDisplayBuffers]  = { -1, -1, -1 };
    void*              fb_data_[kDisplayBuffers] = {};
    SceGxmColorSurface fb_surf_[kDisplayBuffers]{};
    SceGxmSyncObject*  fb_sync_[kDisplayBuffers] = {};
    int                front_idx_ = 0;
    int                back_idx_  = 1;

    SceUID                    depth_uid_ = -1;
    void*                     depth_data_ = nullptr;
    SceGxmDepthStencilSurface depth_surf_{};

    GxmTexTable textures_;
    ScreenTransform2D cached_tr_bg_{};
    ScreenTransform2D cached_tr_ui_{};
    bool cached_need_adv_layer_check_ = false;
    size_t vtx_cursor_ = 0;

#if BFE_HAS_COMPILED_GXM_SHADERS
    SceGxmShaderPatcher*   patcher_           = nullptr;
    SceUID                 patcher_buf_uid_   = -1;
    void*                  patcher_buf_       = nullptr;
    SceUID                 patcher_vtx_usse_uid_  = -1;
    void*                  patcher_vtx_usse_      = nullptr;
    SceUID                 patcher_frag_usse_uid_ = -1;
    void*                  patcher_frag_usse_     = nullptr;
    SceGxmShaderPatcherId  gs_v_id_           = nullptr;
    SceGxmShaderPatcherId  gs_f_id_           = nullptr;
    SceGxmShaderPatcherId  gs_f_tex_mod_id_   = nullptr;
    SceGxmShaderPatcherId  gs_f_tex_decal_id_ = nullptr;
    SceGxmShaderPatcherId  gs_f_col_id_       = nullptr;
    SceGxmVertexProgram*   gs_vp_             = nullptr;
    SceGxmFragmentProgram* gs_fp_atest_[4]     = {};
    SceGxmFragmentProgram* gs_fp_tex_mod_[4]   = {};
    SceGxmFragmentProgram* gs_fp_tex_decal_[4] = {};
    SceGxmFragmentProgram* gs_fp_col_[4]       = {};
    const SceGxmProgramParameter* u_viewport_  = nullptr;
    const SceGxmProgramParameter* u_flags_     = nullptr;
    const SceGxmProgramParameter* u_alpha_ref_ = nullptr;
    SceGxmShaderPatcherId  clear_v_id_        = nullptr;
    SceGxmShaderPatcherId  clear_f_id_        = nullptr;
    SceGxmVertexProgram*   clear_vp_          = nullptr;
    SceGxmFragmentProgram* clear_fp_          = nullptr;
    const SceGxmProgramParameter* u_clear_color_ = nullptr;
    SceUID clear_vtx_uid_ = -1;
    void*  clear_vtx_buf_ = nullptr;
    SceUID dummy_tex_uid_ = -1;
    void*  dummy_tex_data_ = nullptr;
    SceGxmTexture dummy_tex_{};
    SceUID vtx_buf_uid_[kDisplayBuffers] = { -1, -1, -1 };
    void*  vtx_buf_[kDisplayBuffers]     = {};
    SceUID idx_buf_uid_ = -1;
    void*  idx_buf_     = nullptr;
    SceUID   tex_arena_uid_  = -1;
    void*    tex_arena_base_ = nullptr;
    uint32_t tex_arena_cap_  = 0;
    uint32_t tex_arena_used_ = 0;
    SceGxmFragmentProgram* cur_fp_      = nullptr;
    uint64_t               cur_tex_key_ = 0;
    uint64_t               last_tex_key_ = 0;
    const SceGxmTexture*   last_tex_ptr_ = nullptr;
    SceGxmDepthFunc        cur_dfunc_   = SCE_GXM_DEPTH_FUNC_ALWAYS;
    SceGxmDepthWriteMode   cur_dwrite_  = SCE_GXM_DEPTH_WRITE_DISABLED;
    bool                   batch_active_   = false;
    size_t                 batch_start_    = 0;
    size_t                 batch_count_    = 0;
    SceGxmFragmentProgram* batch_fp_       = nullptr;
    SceGxmDepthFunc        batch_dfunc_    = SCE_GXM_DEPTH_FUNC_ALWAYS;
    SceGxmDepthWriteMode   batch_dwrite_   = SCE_GXM_DEPTH_WRITE_DISABLED;
    uint64_t               batch_tex_key_  = 0;
    const SceGxmTexture*   batch_tex_ptr_  = nullptr;
    bool                   batch_use_tex_  = false;
    bool                   batch_modulate_ = false;
    GsAlphaTestState       batch_atest_{};
    float                  vp_uni_[4]      = {};

    // Dedicated render thread (Vita Core 1) + 3-slot frame packet ring (ref/mh3-wii render-thread.md)
    bool                   render_thread_running_ = false;
    std::atomic<bool>      render_quit_{false};
    SceUID                 render_tid_   = -1;
    SceUID                 ready_sema_   = -1;
    SceUID                 free_sema_    = -1;
    GxmFramePacket         packets_[kPacketSlots];
    int                    cur_pkt_idx_  = 0;
    int                    submit_queue_[kPacketSlots] = {};
    int                    submit_head_  = 0;
    int                    submit_tail_  = 0;
    static constexpr size_t kKnownTexCap = 8192u;
    uint64_t               known_tex_table_[kKnownTexCap] = {};
    size_t                 known_tex_count_ = 0;
    mutable uint64_t       last_known_tex_key_ = 0;
    const float*           u8_to_float_ = nullptr;
    uint32_t               approx_arena_used_ = 0;

    bool known_tex_contains(uint64_t key) const {
        if (key == 0) return false;
        size_t idx = static_cast<size_t>((key ^ (key >> 33)) & (kKnownTexCap - 1u));
        while (true) {
            uint64_t v = known_tex_table_[idx];
            if (v == key) return true;
            if (v == 0) return false;
            idx = (idx + 1u) & (kKnownTexCap - 1u);
        }
    }
    void known_tex_insert(uint64_t key) {
        if (key == 0) return;
        if (known_tex_count_ >= 4096u) known_tex_clear();
        size_t idx = static_cast<size_t>((key ^ (key >> 33)) & (kKnownTexCap - 1u));
        while (true) {
            uint64_t v = known_tex_table_[idx];
            if (v == key) return;
            if (v == 0) {
                known_tex_table_[idx] = key;
                ++known_tex_count_;
                return;
            }
            idx = (idx + 1u) & (kKnownTexCap - 1u);
        }
    }
    void known_tex_clear() {
        std::memset(known_tex_table_, 0, sizeof(known_tex_table_));
        known_tex_count_ = 0;
    }

    // 60fps motion interpolation state (owned exclusively by Core 1 render thread)
    std::unique_ptr<GxmVertex[]> prev_verts_;
    std::unique_ptr<GxmVertex[]> interp_verts_;
    size_t                       prev_verts_count_ = 0;
    size_t                       interp_verts_count_ = 0;
    std::vector<GxmDrawCmd>      prev_cmds_;
    std::vector<GxmDrawCmd>      interp_cmds_;
    std::vector<CachedQuadInfo>  prev_quads_cache_;
    std::vector<CachedQuadInfo>  cur_quads_cache_;
    QuadSpatialMatcher           quad_matcher_;
    bool                         prev_valid_ = false;
    bool                         prev_battle_cam_valid_ = false;
    int32_t                      prev_battle_cam_x_ = 0;
    int32_t                      prev_battle_cam_y_ = 0;
    bool                         has_presented_game_frame_ = false;

    // Dedicated double-buffered streaming movie textures (owned by Core 1 render thread)
    SceUID        movie_tex_uid_[2]        = { -1, -1 };
    void*         movie_tex_data_[2]       = {};
    SceGxmTexture movie_tex_[2]{};
    SceGxmTexture movie_field_tex_[2][2]{}; // [buf][0=Top, 1=Bottom] sharing movie_tex_data_[buf]
    int           movie_tex_w_             = 0;
    int           movie_tex_h_             = 0;
    int           movie_tex_idx_           = 0;

    // Lightweight per-stage timing accumulators for boot.log diagnostics
    std::atomic<uint64_t>  perf_wait_us_{0};
    std::atomic<uint64_t>  perf_wait_frames_{0};
    std::atomic<uint64_t>  perf_render_us_{0};
    std::atomic<uint64_t>  perf_render_frames_{0};
    std::atomic<uint64_t>  perf_render_cmds_{0};

    // Display mode, 4:3 wallpaper, and lightweight overlay UI state
    DisplayConfig          disp_cfg_{};
    DisplayConfig          frame_disp_cfg_{};
    AppConfig              app_cfg_{};
    bool                   adv_ui_started_ = false;
    int                    wp_w_ = 0;
    int                    wp_h_ = 0;
    std::vector<uint32_t>  wp_rgba_;
    uint64_t               wp_gen_ = 0;
    uint64_t               wp_tex_key_ = 0;
    uint64_t               menu_tex_key_ = 0;
    uint64_t               menu_sig_ = 0;
    uint64_t               confirm_tex_key_ = 0;
    uint64_t               confirm_sig_ = 0;
    uint64_t               chart_tex_key_ = 0;
    uint64_t               chart_sig_ = 0;
    uint64_t               toast_tex_key_ = 0;
    std::string            toast_cached_text_;
    std::vector<uint32_t>  overlay_menu_rgba_;
    std::vector<uint32_t>  overlay_confirm_rgba_;
    std::vector<uint32_t>  overlay_chart_rgba_;
    std::vector<uint32_t>  overlay_toast_rgba_;

    void append_native_quad_to_packet(float x0, float y0, float x1, float y1,
                                      float u0, float v0, float u1, float v1,
                                      uint64_t tex_key, bool alpha_blend) {
        GxmFramePacket& pkt = packets_[cur_pkt_idx_];
        if (pkt.verts_count + 6u > kRingVertCap) return;
        size_t start = pkt.verts_count;
        pkt.verts_count = start + 6u;
        GxmVertex* dst = pkt.verts.get() + start;
        dst[0] = { x0, y0, 1.0f, u0, v0, 1.0f, 1.0f, 1.0f, 1.0f };
        dst[1] = { x1, y0, 1.0f, u1, v0, 1.0f, 1.0f, 1.0f, 1.0f };
        dst[2] = { x1, y1, 1.0f, u1, v1, 1.0f, 1.0f, 1.0f, 1.0f };
        dst[3] = { x0, y0, 1.0f, u0, v0, 1.0f, 1.0f, 1.0f, 1.0f };
        dst[4] = { x1, y1, 1.0f, u1, v1, 1.0f, 1.0f, 1.0f, 1.0f };
        dst[5] = { x0, y1, 1.0f, u0, v1, 1.0f, 1.0f, 1.0f, 1.0f };
        GsBlendState bl{};
        bl.enabled = alpha_blend;
        bl.a = 0; bl.b = 1; bl.c = 0; bl.d = 1;
        GsAlphaTestState at{};
        GsDepthTestState dt{};
        dt.enabled = false;
        dt.zwrite = false;
        pkt.cmds.push_back({ start, 6u, tex_key, true, false, false, bl, at, dt });
    }

    void emit_wallpaper_and_overlay_to_packet() {
        // 1. 4:3 pillarbox wallpaper strips (masks any overdraw outside 4:3 bounds cleanly)
        // Use frame_disp_cfg_ so wallpaper matches the exact transform used for this packet's vertices.
        if (!wp_rgba_.empty() && should_draw_wallpaper(kVitaWidth, kVitaHeight, frame_disp_cfg_)) {
            if (!known_tex_contains(wp_tex_key_)) {
                upload_texture(wp_tex_key_, wp_w_, wp_h_, wp_rgba_.data());
            }
            if (known_tex_contains(wp_tex_key_)) {
                const float content_w = static_cast<float>(kVitaHeight) * (4.0f / 3.0f);
                const float ox = (static_cast<float>(kVitaWidth) - content_w) * 0.5f;
                const float u_l = ox / static_cast<float>(kVitaWidth);
                const float u_r = (static_cast<float>(kVitaWidth) - ox) / static_cast<float>(kVitaWidth);
                append_native_quad_to_packet(0.0f, 0.0f, ox, static_cast<float>(kVitaHeight),
                                             0.0f, 0.0f, u_l, 1.0f, wp_tex_key_, false);
                append_native_quad_to_packet(static_cast<float>(kVitaWidth) - ox, 0.0f,
                                             static_cast<float>(kVitaWidth), static_cast<float>(kVitaHeight),
                                             u_r, 0.0f, 1.0f, 1.0f, wp_tex_key_, false);
            }
        }

        // 2. Weapon development chart / Force Crash list (opened from overlay menu) OR lightweight settings overlay menu (L1+R1+SELECT)
        if (disp_cfg_.overlay.chart_open || disp_cfg_.overlay.fc_list_open) {
            uint64_t csig = 0;
            if (disp_cfg_.overlay.chart_open) {
                csig = disp_cfg_.overlay.chart_snapshot.status_hash ^
                       (static_cast<uint64_t>(disp_cfg_.overlay.chart_tab & 0xF) << 56) ^
                       (static_cast<uint64_t>(disp_cfg_.overlay.chart_selected_id & 0xFF) << 48) ^
                       (global_gotf_font().is_loaded() ? 0x5500000000000000ull : 0xAA00000000000000ull);
            } else {
                csig = disp_cfg_.overlay.fc_snapshot.status_hash ^
                       (static_cast<uint64_t>(disp_cfg_.overlay.fc_tab & 0xF) << 56) ^
                       (static_cast<uint64_t>(disp_cfg_.overlay.fc_selected_id & 0xFF) << 48) ^
                       (global_gotf_font().is_loaded() ? 0x3300000000000000ull : 0xCC00000000000000ull);
            }
            if (csig != chart_sig_ || chart_tex_key_ == 0 || !known_tex_contains(chart_tex_key_)) {
                chart_sig_ = csig;
                chart_tex_key_ = 0xBEEF000000050000ull + (++wp_gen_);
                if (disp_cfg_.overlay.chart_open) {
                    OverlayUiCanvas::render_weapon_chart(disp_cfg_.overlay, global_weapon_chart_data(),
                                                         global_gotf_font(), overlay_chart_rgba_);
                } else {
                    OverlayUiCanvas::render_force_crash_list(disp_cfg_.overlay, global_force_crash_list_data(),
                                                             global_gotf_font(), overlay_chart_rgba_);
                }
                upload_texture(chart_tex_key_, OverlayUiCanvas::kChartW, OverlayUiCanvas::kChartH,
                               overlay_chart_rgba_.data());
            }
            if (known_tex_contains(chart_tex_key_)) {
                float cx = (static_cast<float>(kVitaWidth) - OverlayUiCanvas::kChartW) * 0.5f;
                float cy = (static_cast<float>(kVitaHeight) - OverlayUiCanvas::kChartH) * 0.5f;
                append_native_quad_to_packet(cx, cy,
                                             cx + OverlayUiCanvas::kChartW, cy + OverlayUiCanvas::kChartH,
                                             0.0f, 0.0f, 1.0f, 1.0f, chart_tex_key_, true);
            }
        } else {
            if (!overlay_chart_rgba_.empty()) {
                std::vector<uint32_t>().swap(overlay_chart_rgba_);
            }
            if (disp_cfg_.overlay.open) {
                uint64_t sig = (static_cast<uint64_t>(disp_cfg_.overlay.cursor) << 8) |
                               (static_cast<uint64_t>(app_cfg_.adv_display_mode == AdvDisplayMode::WIDE_16_9 ? 1 : 0) << 0) |
                               (static_cast<uint64_t>(app_cfg_.battle_widescreen ? 1 : 0) << 1) |
                               (static_cast<uint64_t>(app_cfg_.touch_enabled ? 1 : 0) << 2) |
                               (static_cast<uint64_t>(app_cfg_.wallpaper_enabled ? 1 : 0) << 3) |
                               (static_cast<uint64_t>(app_cfg_.voice_continue ? 1 : 0) << 4) |
                               (static_cast<uint64_t>(app_cfg_.cross_route_read_skip ? 1 : 0) << 5) |
                               (static_cast<uint64_t>(app_cfg_.fast_save_screen ? 1 : 0) << 6) | 0x10000ull;
                if (sig != menu_sig_ || menu_tex_key_ == 0 || !known_tex_contains(menu_tex_key_)) {
                    menu_sig_ = sig;
                    menu_tex_key_ = 0xBEEF000000020000ull + (++wp_gen_);
                    OverlayUiCanvas::render_menu(disp_cfg_, app_cfg_, overlay_menu_rgba_);
                    upload_texture(menu_tex_key_, OverlayUiCanvas::kMenuW, OverlayUiCanvas::kMenuH,
                                   overlay_menu_rgba_.data());
                }
                if (known_tex_contains(menu_tex_key_)) {
                    float mx = (static_cast<float>(kVitaWidth) - OverlayUiCanvas::kMenuW) * 0.5f;
                    float my = (static_cast<float>(kVitaHeight) - OverlayUiCanvas::kMenuH) * 0.5f;
                    append_native_quad_to_packet(mx, my,
                                                 mx + OverlayUiCanvas::kMenuW, my + OverlayUiCanvas::kMenuH,
                                                 0.0f, 0.0f, 1.0f, 1.0f, menu_tex_key_, true);
                }
            }
        }

        // 2b. Confirmation dialog overlay (e.g. Backlog Jump OK / CANCEL)
        if (disp_cfg_.overlay.confirm_open) {
            uint64_t csig = (static_cast<uint64_t>(disp_cfg_.overlay.confirm_cursor) << 16) |
                            (static_cast<uint64_t>(disp_cfg_.overlay.confirm_backlog_idx & 0xFFFF) << 0) |
                            0x200000000ull;
            if (csig != confirm_sig_ || confirm_tex_key_ == 0 || !known_tex_contains(confirm_tex_key_)) {
                confirm_sig_ = csig;
                confirm_tex_key_ = 0xBEEF000000040000ull + (++wp_gen_);
                OverlayUiCanvas::render_confirm(disp_cfg_.overlay, overlay_confirm_rgba_);
                upload_texture(confirm_tex_key_, OverlayUiCanvas::kConfirmW, OverlayUiCanvas::kConfirmH,
                               overlay_confirm_rgba_.data());
            }
            if (known_tex_contains(confirm_tex_key_)) {
                float cx = (static_cast<float>(kVitaWidth) - OverlayUiCanvas::kConfirmW) * 0.5f;
                float cy = (static_cast<float>(kVitaHeight) - OverlayUiCanvas::kConfirmH) * 0.5f;
                append_native_quad_to_packet(cx, cy,
                                             cx + OverlayUiCanvas::kConfirmW, cy + OverlayUiCanvas::kConfirmH,
                                             0.0f, 0.0f, 1.0f, 1.0f, confirm_tex_key_, true);
            }
        }

        // 3. Toast notification banner (top-center)
        if (disp_cfg_.overlay.toast_frames > 0 && !disp_cfg_.overlay.toast_text.empty()) {
            if (disp_cfg_.overlay.toast_text != toast_cached_text_ ||
                toast_tex_key_ == 0 || !known_tex_contains(toast_tex_key_)) {
                toast_cached_text_ = disp_cfg_.overlay.toast_text;
                toast_tex_key_ = 0xBEEF000000030000ull + (++wp_gen_);
                OverlayUiCanvas::render_toast(toast_cached_text_, overlay_toast_rgba_);
                upload_texture(toast_tex_key_, OverlayUiCanvas::kToastW, OverlayUiCanvas::kToastH,
                               overlay_toast_rgba_.data());
            }
            if (known_tex_contains(toast_tex_key_)) {
                float tx = (static_cast<float>(kVitaWidth) - OverlayUiCanvas::kToastW) * 0.5f;
                float ty = 14.0f;
                append_native_quad_to_packet(tx, ty,
                                             tx + OverlayUiCanvas::kToastW, ty + OverlayUiCanvas::kToastH,
                                             0.0f, 0.0f, 1.0f, 1.0f, toast_tex_key_, true);
            }
        }
    }
#endif
};

} // namespace

IRenderer* create_gxm_renderer() {
    return new GxmRenderer();
}

} // namespace bfe

#endif // BFE_ENABLE_GXM
