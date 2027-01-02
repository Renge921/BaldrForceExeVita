#pragma once

#include "renderer.h"
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bfe {

struct GsStats {
    uint64_t gif_packets = 0;
    uint64_t gif_image_bytes = 0;
    uint64_t draw_calls = 0;
    uint64_t triangles_drawn = 0;
    uint64_t textures_uploaded = 0;
    uint64_t tex_resolve_calls = 0;
    uint64_t tex_pending_hits = 0;
    uint64_t tex_slot_hits = 0;
    uint64_t tex_vram_scans = 0;
    uint64_t hwreg_flushes = 0;
    uint64_t draws_atest_gt = 0;
    uint64_t draws_atest_other = 0;
    uint64_t draws_noatest_tex = 0;
    uint64_t draws_untex = 0;
};

// PS2 Graphics Synthesizer (GS) state, 4MB virtual VRAM, texture/CLUT cache,
// and GIF packet parser (PACKED / REGLIST / IMAGE).
class GsState {
public:
    static constexpr size_t VRAM_SIZE = 4u * 1024u * 1024u; // 4 MB

    GsState();

    void reset();
    void set_renderer(IRenderer* renderer) { renderer_ = renderer; }
    IRenderer* renderer() const { return renderer_; }

    // Feed a GIF packet stream (stop_on_eop=true for VU1 XGKICK, false for DMA/VIF DIRECT buffers)
    // Set caller_owns_buffer=true only when caller guarantees `data` remains valid until materialize_pending_hwreg().
    void process_gif_packet(const uint8_t* data, size_t byte_len, bool stop_on_eop = true,
                            bool caller_owns_buffer = false);

    // Fast path for H3D VU1 Render-to-CLUT microcode (16 or 128 RGBA points from VU1 data mem)
    bool write_clut_points_from_vu1(uint64_t gif_tag_lo, uint64_t gif_tag_hi,
                                    float base_x, float base_y,
                                    int cols, int rows,
                                    const uint8_t* rgba_qwords);

    // Direct batched draw path for H3D VU1 2D sprite/strip microcode (0x00C..0x01A, 0x004..0x00A)
    // Bypasses vu1_mem GIF serialization, GIF re-parsing, and per-triangle state setup.
    bool submit_vu1_2d_strip(uint64_t gif_tag_lo, uint64_t gif_tag_hi,
                             float off_x, float off_y,
                             uint32_t n_verts, bool has_uv,
                             const uint8_t* vu1_mem, uint32_t in_q);

    // Direct draw path for H3D VU1 2-vertex SPRITE microcode (0x01C/0x01E textured, 0x020/0x022 untextured)
    bool submit_vu1_sprite(uint64_t gif_tag_lo, uint64_t gif_tag_hi,
                           float off_x, float off_y,
                           bool has_uv,
                           const uint8_t* vu1_mem, uint32_t xtop);

    // Direct SCISSOR_1 (0x40) / SCISSOR_2 (0x41) setter for VU1 column-strip merging
    void set_scissor_reg(uint8_t gs_reg, uint64_t val) {
        if (gs_reg == 0x40u) scissor_[0] = val;
        else if (gs_reg == 0x41u) scissor_[1] = val;
    }

    // Handle GS privileged register writes (0x12000000..0x12001080)
    void write_priv_reg(uint32_t offset, uint64_t val);

    // Frame boundary notification (called on VSync; extra_vsyncs > 0 triggers 60fps interpolated pacing)
    void on_vsync(int extra_vsyncs = 0);

    // Ensure any zero-copy pointer referencing a transient DMA buffer is materialized before buffer reuse
    void materialize_pending_hwreg();

    const GsStats& stats() const { return stats_; }
    uint8_t* vram() { return vram_.data(); }
    void set_widescreen_width(float w) { widescreen_virt_w_ = (w > 640.0f) ? w : 640.0f; }
    void set_skip_draw(bool skip) { skip_draw_ = skip; }
    bool skip_draw() const { return skip_draw_; }

private:
    IRenderer* renderer_ = nullptr;
    float widescreen_virt_w_ = 640.0f;
    bool skip_draw_ = false;
    std::vector<uint8_t> vram_;
    GsStats stats_{};

    // Active GS internal registers
    uint32_t prim_reg_ = 0;
    uint32_t prmode_reg_ = 0;
    bool     prmodecont_ = true;

    // Vertex attributes
    uint8_t  cur_r_ = 128, cur_g_ = 128, cur_b_ = 128, cur_a_ = 128;
    float    cur_s_ = 0.0f, cur_t_ = 0.0f, cur_q_ = 1.0f;
    float    cur_u_ = 0.0f, cur_v_ = 0.0f;

    // Context 0/1 registers (XYOFFSET, SCISSOR, TEX0, ALPHA, TEST, FRAME, ZBUF)
    int32_t  ofx_[2] = { 0, 0 };
    int32_t  ofy_[2] = { 0, 0 };
    uint64_t scissor_[2] = { 0, 0 };
    uint64_t tex0_[2] = { 0, 0 };
    uint64_t alpha_[2] = { 0, 0 };
    uint64_t test_[2] = { 0, 0 };
    uint64_t frame_[2] = { 0, 0 };
    uint64_t zbuf_[2] = { 0, 0 };
    uint64_t clamp_[2] = { 0, 0 };

    // BITBLT / Host->Local VRAM transfer state
    uint32_t blt_dbp_ = 0;   // destination base pointer (in 64-word / 256-byte blocks)
    uint32_t blt_dbw_ = 1;   // destination buffer width (in 64-pixel units)
    uint32_t blt_dpsm_ = 0;  // pixel storage format
    uint32_t trx_dsax_ = 0;
    uint32_t trx_dsay_ = 0;
    uint32_t trx_rrw_ = 0;
    uint32_t trx_rrh_ = 0;
    uint32_t trx_dir_ = 3;   // 0=Host->Local
    uint32_t trx_cur_x_ = 0;
    uint32_t trx_cur_y_ = 0;
    size_t   gif_img_rem_bytes_ = 0;

    // Fast continuous-buffer hash + multi-slot lazy VRAM writeback for full-texture HWREG transfers.
    // Holding up to 16 pending PSMT8H/PSMT4HH/PSMT4HL slots avoids flushing already-drawn or
    // non-overlapping streamed textures to the 4MB vram_ buffer (eliminates battle fl=300+ storms).
    struct PendingHwregSlot {
        bool     active = false;
        bool     consumed = false;
        uint32_t dbp = 0xFFFFFFFFu;
        uint32_t dbw = 1u;
        uint32_t dpsm = 0xFFu;
        uint32_t w = 0;
        uint32_t h = 0;
        uint32_t bytes = 0;
        uint32_t hash1 = 2166136261u;
        uint32_t hash2 = 0x9E3779B9u;
        uint32_t page_start = 0;
        uint32_t page_count = 0;
        uint32_t lru_tick = 0;
        const uint8_t* src_ptr = nullptr;
        size_t         src_size = 0;
        std::vector<uint8_t> buf;
    };
    static constexpr size_t kMaxPendingSlots = 64;
    PendingHwregSlot pending_slots_[kMaxPendingSlots];
    uint64_t pending_active_mask_ = 0;
    int      active_hwreg_slot_ = -1;
    int      last_pending_slot_ = -1;
    uint32_t pending_lru_clock_ = 0;

    // Last non-pending (direct-to-VRAM) full-texture HWREG hash for O(1) lookup
    uint32_t hwreg_hash1_ = 2166136261u;
    uint32_t hwreg_hash2_ = 0x9E3779B9u;
    uint32_t hwreg_bytes_ = 0;
    uint32_t hwreg_dbp_   = 0xFFFFFFFFu;
    uint32_t hwreg_dbw_   = 1u;
    uint32_t hwreg_dpsm_  = 0xFFu;
    uint32_t hwreg_w_     = 0;
    uint32_t hwreg_h_     = 0;
    bool     hwreg_origin_zero_ = false;

    // Per-8KB-page VRAM generation tracking (split low-24bit RGB vs high-8bit Alpha/PSMT8H/4H
    // so PSMT8H/4HH/4HL UI streaming does not invalidate co-located PSMCT24 framebuffers)
    static constexpr size_t VRAM_PAGES = VRAM_SIZE / 8192u;
    uint32_t vram_clock_ = 1;
    uint32_t page_gen_lo_[VRAM_PAGES] = {};
    uint32_t page_gen_hi_[VRAM_PAGES] = {};
    struct TexSlotCache {
        uint64_t page_sig = 0;
        uint64_t content_key = 0;
    };
    uint64_t last_slot_key_ = 0;
    uint64_t last_slot_sig_ = 0;
    uint64_t last_slot_content_key_ = 0;
    std::unordered_map<uint64_t, TexSlotCache> tex_slot_cache_;
    static constexpr size_t kContentTableSize = 8192u; // power of 2, open addressing
    uint64_t content_table_[kContentTableSize] = {};
    size_t   content_count_ = 0;
    bool content_table_contains(uint64_t key) const;
    void content_table_insert(uint64_t key);
    void content_table_clear();
    std::vector<uint32_t> decode_buf_;

    // 16-entry direct-mapped CLUT cache: prevents thrashing when multiple battle enemies,
    // projectiles, effects, and UI elements alternate between different CLUTs per frame.
    static constexpr size_t kClutCacheSize = 16u;
    struct ClutCacheEntry {
        bool     valid = false;
        uint32_t cbp = 0;
        uint32_t cpsm = 0;
        uint32_t csm = 0;
        uint32_t csa = 0;
        int      entries = 0;
        uint64_t sig = 0;
        uint32_t h1 = 0;
        uint32_t h2 = 0;
        uint32_t rgba[256] = {};
    };
    ClutCacheEntry clut_cache_[kClutCacheSize]{};

    // Cached renderer state to avoid redundant virtual calls per draw
    bool render_state_valid_ = false;
    uint64_t last_ren_scissor_ = 0;
    uint64_t last_ren_alpha_ = 0;
    bool     last_ren_abe_ = false;
    uint64_t last_ren_test_ = 0;
    bool     last_ren_zwrite_ = true;

    void sync_renderer_state(int ctxt, bool abe, GsAlphaTestState& out_at);

    // Vertex queue for primitive assembly
    std::vector<GsVertex> vqueue_;

    void write_gs_reg(uint8_t reg, uint64_t val);
    void write_packed_reg(uint8_t reg, uint64_t lo, uint64_t hi);
    void write_hwreg_data(const uint8_t* data, size_t bytes);
    void commit_hwreg_to_vram(uint32_t dbp, uint32_t dbw, uint32_t dpsm,
                              uint32_t dsax, uint32_t dsay, uint32_t rrw, uint32_t rrh,
                              uint32_t& cur_x, uint32_t& cur_y,
                              const uint8_t* data, size_t bytes);
    void flush_pending_slot(int idx);
    void flush_overlapping_pending(uint32_t p0, uint32_t pcnt, uint32_t psm, int skip_idx = -1);
    void flush_pending_hwreg();
    void write_vram_pixel(uint32_t bp, uint32_t bw, uint32_t psm, uint32_t x, uint32_t y, uint32_t raw_val);
    uint32_t read_vram_pixel(uint32_t bp, uint32_t bw, uint32_t psm, uint32_t x, uint32_t y) const;

    void kick_vertex(int32_t x16, int32_t y16, uint32_t z, bool draw_kick);
    void flush_primitive();
    uint64_t ensure_texture_uploaded(int ctxt, int& out_w, int& out_h);
};

} // namespace bfe
