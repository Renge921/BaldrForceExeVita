#include "gs_state.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

namespace bfe {

namespace {

constexpr uint32_t PSMCT32  = 0x00;
constexpr uint32_t PSMCT24  = 0x01;
constexpr uint32_t PSMCT16  = 0x02;
constexpr uint32_t PSMCT16S = 0x0A;
constexpr uint32_t PSMT8    = 0x13;
constexpr uint32_t PSMT4    = 0x14;
constexpr uint32_t PSMT8H   = 0x1B;
constexpr uint32_t PSMT4HL  = 0x24;
constexpr uint32_t PSMT4HH  = 0x2C;

inline uint32_t rgba16_to_rgba32(uint16_t c) {
    uint32_t r = ((c >> 0) & 0x1Fu) << 3;
    uint32_t g = ((c >> 5) & 0x1Fu) << 3;
    uint32_t b = ((c >> 10) & 0x1Fu) << 3;
    uint32_t a = (c & 0x8000u) ? 0x80u : 0x00u; // PS2 1-bit alpha (0x80 = opaque)
    return r | (g << 8) | (b << 16) | (a << 24);
}

inline uint32_t ps2_alpha_to_u8(uint32_t a) {
    // PS2 GS alpha range is 0x00..0x80 (0x80 = 1.0)
    uint32_t v = (a >= 0x80u) ? 255u : (a * 2u);
    return v & 0xFFu;
}

inline uint32_t csm1_clut_index(uint32_t idx) {
    // PS2 GS CSM1 256-entry CLUT swaps entries [8..15] and [16..23] in every 32-entry block
    return (idx & 0xE7u) | ((idx & 0x08u) << 1) | ((idx & 0x10u) >> 1);
}

// Clamp fractional right/bottom edge UVs of H3D 64x64 stand/face tiles so linear filtering
// under half-pixel GPU rasterization (GXM/OpenGL) and 960x544 upscaling never samples into
// the unused tile padding (which contains opaque mask data in most face-diff assets).
inline void clamp_stand_fractional_uvs(GsVertex* verts, size_t count, int tw, int th) {
    if (!verts || count == 0 || tw <= 1 || th <= 1) return;
    float max_u = verts[0].u;
    float max_v = verts[0].v;
    for (size_t i = 1; i < count; ++i) {
        if (verts[i].u > max_u) max_u = verts[i].u;
        if (verts[i].v > max_v) max_v = verts[i].v;
    }
    const float max_u_px = max_u * static_cast<float>(tw);
    const float max_v_px = max_v * static_cast<float>(th);
    const int edge_u = static_cast<int>(std::floor(max_u_px + 0.5f));
    const int edge_v = static_cast<int>(std::floor(max_v_px + 0.5f));
    const bool clamp_u = (edge_u >= 1 && edge_u < tw);
    const bool clamp_v = (edge_v >= 1 && edge_v < th);
    if (!clamp_u && !clamp_v) return;
    const float lim_u = clamp_u ? ((static_cast<float>(edge_u) - 0.5f) / static_cast<float>(tw)) : 1.0f;
    const float lim_v = clamp_v ? ((static_cast<float>(edge_v) - 0.5f) / static_cast<float>(th)) : 1.0f;
    for (size_t i = 0; i < count; ++i) {
        if (clamp_u && verts[i].u > lim_u) verts[i].u = lim_u;
        if (clamp_v && verts[i].v > lim_v) verts[i].v = lim_v;
    }
}

} // namespace

GsState::GsState()
    : vram_(VRAM_SIZE, 0) {
    reset();
}

void GsState::reset() {
    std::memset(vram_.data(), 0, vram_.size());
    stats_ = GsStats{};
    prim_reg_ = 0;
    prmode_reg_ = 0;
    prmodecont_ = true;
    cur_r_ = cur_g_ = cur_b_ = cur_a_ = 128;
    cur_s_ = cur_t_ = 0.0f;
    cur_q_ = 1.0f;
    cur_u_ = cur_v_ = 0.0f;
    for (int i = 0; i < 2; ++i) {
        ofx_[i] = ofy_[i] = 0;
        scissor_[i] = (639ull << 16) | (447ull << 48);
        tex0_[i] = 0;
        alpha_[i] = 0x44ull; // (Cs - Cd) * As + Cd
        test_[i] = 0;
        frame_[i] = 0;
        zbuf_[i] = 0;
        clamp_[i] = 0;
    }
    blt_dbp_ = 0;
    blt_dbw_ = 1;
    blt_dpsm_ = 0;
    trx_dsax_ = trx_dsay_ = trx_rrw_ = trx_rrh_ = 0;
    trx_dir_ = 3;
    trx_cur_x_ = trx_cur_y_ = 0;
    gif_img_rem_bytes_ = 0;
    hwreg_hash1_ = 2166136261u;
    hwreg_hash2_ = 0x9E3779B9u;
    hwreg_bytes_ = 0;
    hwreg_dbp_   = 0xFFFFFFFFu;
    hwreg_dbw_   = 1u;
    hwreg_dpsm_  = 0xFFu;
    hwreg_w_     = 0;
    hwreg_h_     = 0;
    hwreg_origin_zero_ = false;
    active_hwreg_slot_ = -1;
    last_pending_slot_ = -1;
    pending_active_mask_ = 0;
    pending_lru_clock_ = 0;
    for (size_t i = 0; i < kMaxPendingSlots; ++i) {
        pending_slots_[i] = PendingHwregSlot{};
    }
    vram_clock_ = 1;
    std::memset(page_gen_lo_, 0, sizeof(page_gen_lo_));
    std::memset(page_gen_hi_, 0, sizeof(page_gen_hi_));
    last_slot_key_ = 0;
    last_slot_sig_ = 0;
    last_slot_content_key_ = 0;
    tex_slot_cache_.clear();
    content_table_clear();
    for (auto& ce : clut_cache_) ce.valid = false;
    render_state_valid_ = false;
    vqueue_.clear();
}

bool GsState::content_table_contains(uint64_t key) const {
    if (key == 0) return false;
    size_t idx = static_cast<size_t>((key ^ (key >> 33)) & (kContentTableSize - 1u));
    while (true) {
        uint64_t v = content_table_[idx];
        if (v == key) return true;
        if (v == 0) return false;
        idx = (idx + 1u) & (kContentTableSize - 1u);
    }
}

void GsState::content_table_insert(uint64_t key) {
    if (key == 0) return;
    if (content_count_ >= 4096u) {
        content_table_clear();
    }
    size_t idx = static_cast<size_t>((key ^ (key >> 33)) & (kContentTableSize - 1u));
    while (true) {
        uint64_t v = content_table_[idx];
        if (v == key) return;
        if (v == 0) {
            content_table_[idx] = key;
            ++content_count_;
            return;
        }
        idx = (idx + 1u) & (kContentTableSize - 1u);
    }
}

void GsState::content_table_clear() {
    std::memset(content_table_, 0, sizeof(content_table_));
    content_count_ = 0;
}

namespace {

// Expand untextured 640x448 fullscreen overlays (e.g. battle PAUSE dim filter,
// screen fades, flashes, clears) to cover the full 848px true-widescreen field.
inline void expand_battle_fullscreen_quad(GsVertex* verts, size_t count,
                                          bool textured, float wide_w) {
    if (textured || wide_w <= 640.0f || count != 6u) return;
    float min_x = verts[0].x, max_x = verts[0].x;
    float min_y = verts[0].y, max_y = verts[0].y;
    for (size_t i = 1; i < 6u; ++i) {
        if (verts[i].x < min_x) min_x = verts[i].x;
        if (verts[i].x > max_x) max_x = verts[i].x;
        if (verts[i].y < min_y) min_y = verts[i].y;
        if (verts[i].y > max_y) max_y = verts[i].y;
    }
    if (min_x <= 1.0f && max_x >= 639.0f && max_x <= 641.0f &&
        min_y <= 1.0f && max_y >= 447.0f) {
        for (size_t i = 0; i < 6u; ++i) {
            if (verts[i].x >= 639.0f) verts[i].x = wide_w;
        }
    }
}

} // namespace

void GsState::write_priv_reg(uint32_t offset, uint64_t val) {
    (void)offset;
    (void)val;
}

void GsState::on_vsync(int extra_vsyncs) {
    render_state_valid_ = false;
    if (renderer_) {
        renderer_->end_frame_with_pacing(extra_vsyncs);
        renderer_->begin_frame();
    }
}

void GsState::sync_renderer_state(int ctxt, bool abe, GsAlphaTestState& out_at) {
    uint64_t sc = scissor_[ctxt];
    uint64_t al = alpha_[ctxt];
    uint64_t tst = test_[ctxt];
    bool zwrite = ((zbuf_[ctxt] >> 32) & 1u) == 0;

    out_at.enabled = (tst & 1u) != 0;
    out_at.atst    = static_cast<uint8_t>((tst >> 1) & 7u);
    out_at.aref    = static_cast<uint8_t>((tst >> 4) & 0xFFu);
    out_at.afail   = static_cast<uint8_t>((tst >> 12) & 3u);

    if (!render_state_valid_ || sc != last_ren_scissor_) {
        last_ren_scissor_ = sc;
        int sx0 = static_cast<int>(sc & 0x7FFu);
        int sy0 = static_cast<int>((sc >> 32) & 0x7FFu);
        int sx1 = static_cast<int>((sc >> 16) & 0x7FFu);
        int sy1 = static_cast<int>((sc >> 48) & 0x7FFu);
        if (widescreen_virt_w_ > 640.0f && sx1 >= 639) {
            sx1 = static_cast<int>(widescreen_virt_w_) - 1;
        }
        renderer_->set_scissor(sx0, sy0, sx1, sy1);
    }
    if (!render_state_valid_ || al != last_ren_alpha_ || abe != last_ren_abe_) {
        last_ren_alpha_ = al;
        last_ren_abe_ = abe;
        GsBlendState blend{};
        blend.enabled = abe;
        blend.a   = static_cast<uint8_t>((al >> 0) & 3u);
        blend.b   = static_cast<uint8_t>((al >> 2) & 3u);
        blend.c   = static_cast<uint8_t>((al >> 4) & 3u);
        blend.d   = static_cast<uint8_t>((al >> 6) & 3u);
        blend.fix = static_cast<uint8_t>((al >> 32) & 0xFFu);
        renderer_->set_blend(blend);
    }
    if (!render_state_valid_ || tst != last_ren_test_ || zwrite != last_ren_zwrite_) {
        last_ren_test_ = tst;
        last_ren_zwrite_ = zwrite;
        renderer_->set_alpha_test(out_at);
        GsDepthTestState dt{};
        dt.enabled = ((tst >> 16) & 1u) != 0;
        dt.ztst    = static_cast<uint8_t>((tst >> 17) & 3u);
        dt.zwrite  = zwrite;
        renderer_->set_depth_test(dt);
    }
    render_state_valid_ = true;
}

void GsState::write_vram_pixel(uint32_t bp, uint32_t bw, uint32_t psm, uint32_t x, uint32_t y, uint32_t raw_val) {
    constexpr uint32_t kMask = static_cast<uint32_t>(VRAM_SIZE - 1u);
    uint32_t base_byte = (bp << 8) & kMask;
    uint32_t bw_eff = bw ? bw : 1u;

    if (psm == PSMCT32) {
        // 64x32-pixel page layout (8192 bytes/page) so CLUT writes with fbw=10 match clut_bw=1 reads
        uint32_t page = (y >> 5) * bw_eff + (x >> 6);
        uint32_t local = ((y & 31u) << 6) | (x & 63u);
        uint32_t off = (base_byte + (page << 13) + (local << 2)) & kMask;
        uint32_t prev = 0;
        std::memcpy(&prev, vram_.data() + off, 4);
        if (prev != raw_val) {
            std::memcpy(vram_.data() + off, &raw_val, 4);
            uint32_t clk = ++vram_clock_;
            page_gen_lo_[off >> 13] = clk;
            page_gen_hi_[off >> 13] = clk;
        }
    } else if (psm == PSMCT24) {
        // PSMCT24 only modifies the low 24 bits (RGB), preserving the high 8 bits (PSMT8H/4HH/4HL)
        uint32_t page = (y >> 5) * bw_eff + (x >> 6);
        uint32_t local = ((y & 31u) << 6) | (x & 63u);
        uint32_t off = (base_byte + (page << 13) + (local << 2)) & kMask;
        uint32_t prev = 0;
        std::memcpy(&prev, vram_.data() + off, 4);
        uint32_t nv = (prev & 0xFF000000u) | (raw_val & 0x00FFFFFFu);
        if (prev != nv) {
            std::memcpy(vram_.data() + off, &nv, 4);
            page_gen_lo_[off >> 13] = ++vram_clock_;
        }
    } else if (psm == PSMCT16 || psm == PSMCT16S) {
        uint32_t page = (y >> 6) * bw_eff + (x >> 6);
        uint32_t local = ((y & 63u) << 6) | (x & 63u);
        uint32_t off = (base_byte + (page << 13) + (local << 1)) & kMask;
        uint16_t v16 = static_cast<uint16_t>(raw_val & 0xFFFFu);
        uint16_t prev = 0;
        std::memcpy(&prev, vram_.data() + off, 2);
        if (prev != v16) {
            std::memcpy(vram_.data() + off, &v16, 2);
            uint32_t clk = ++vram_clock_;
            page_gen_lo_[off >> 13] = clk;
            page_gen_hi_[off >> 13] = clk;
        }
    } else if (psm == PSMT8) {
        uint32_t stride_px = bw_eff << 6;
        uint32_t off = (base_byte + y * stride_px + x) & kMask;
        uint8_t v8 = static_cast<uint8_t>(raw_val & 0xFFu);
        if (vram_[off] != v8) {
            vram_[off] = v8;
            uint32_t clk = ++vram_clock_;
            page_gen_lo_[off >> 13] = clk;
            page_gen_hi_[off >> 13] = clk;
        }
    } else if (psm == PSMT4) {
        uint32_t stride_px = bw_eff << 6;
        uint32_t px_idx = y * stride_px + x;
        uint32_t off = (base_byte + (px_idx >> 1)) & kMask;
        uint8_t nib = static_cast<uint8_t>(raw_val & 0x0Fu);
        uint8_t nv = (px_idx & 1u)
            ? static_cast<uint8_t>((vram_[off] & 0x0Fu) | (nib << 4))
            : static_cast<uint8_t>((vram_[off] & 0xF0u) | nib);
        if (vram_[off] != nv) {
            vram_[off] = nv;
            uint32_t clk = ++vram_clock_;
            page_gen_lo_[off >> 13] = clk;
            page_gen_hi_[off >> 13] = clk;
        }
    } else if (psm == PSMT8H) {
        uint32_t page = (y >> 5) * bw_eff + (x >> 6);
        uint32_t local = ((y & 31u) << 6) | (x & 63u);
        uint32_t off = (base_byte + (page << 13) + (local << 2) + 3u) & kMask;
        uint8_t v8 = static_cast<uint8_t>(raw_val & 0xFFu);
        if (vram_[off] != v8) {
            vram_[off] = v8;
            page_gen_hi_[off >> 13] = ++vram_clock_;
        }
    } else if (psm == PSMT4HL) {
        uint32_t page = (y >> 5) * bw_eff + (x >> 6);
        uint32_t local = ((y & 31u) << 6) | (x & 63u);
        uint32_t off = (base_byte + (page << 13) + (local << 2) + 3u) & kMask;
        uint8_t nv = static_cast<uint8_t>((vram_[off] & 0xF0u) | (raw_val & 0x0Fu));
        if (vram_[off] != nv) {
            vram_[off] = nv;
            page_gen_hi_[off >> 13] = ++vram_clock_;
        }
    } else if (psm == PSMT4HH) {
        uint32_t page = (y >> 5) * bw_eff + (x >> 6);
        uint32_t local = ((y & 31u) << 6) | (x & 63u);
        uint32_t off = (base_byte + (page << 13) + (local << 2) + 3u) & kMask;
        uint8_t nv = static_cast<uint8_t>((vram_[off] & 0x0Fu) | ((raw_val & 0x0Fu) << 4));
        if (vram_[off] != nv) {
            vram_[off] = nv;
            page_gen_hi_[off >> 13] = ++vram_clock_;
        }
    }
}

uint32_t GsState::read_vram_pixel(uint32_t bp, uint32_t bw, uint32_t psm, uint32_t x, uint32_t y) const {
    uint32_t base_byte = (bp * 256u) % VRAM_SIZE;
    uint32_t bw_eff = std::max(bw, 1u);

    if (psm == PSMCT32 || psm == PSMCT24) {
        uint32_t page = (y >> 5) * bw_eff + (x >> 6);
        uint32_t local = ((y & 31u) << 6) | (x & 63u);
        uint32_t off = (base_byte + page * 8192u + local * 4u) % VRAM_SIZE;
        uint32_t v = 0;
        if (off + 4u <= VRAM_SIZE) std::memcpy(&v, vram_.data() + off, 4);
        if (psm == PSMCT24) v |= 0x80000000u;
        return v;
    } else if (psm == PSMCT16 || psm == PSMCT16S) {
        uint32_t page = (y >> 6) * bw_eff + (x >> 6);
        uint32_t local = ((y & 63u) << 6) | (x & 63u);
        uint32_t off = (base_byte + page * 8192u + local * 2u) % VRAM_SIZE;
        uint16_t v16 = 0;
        if (off + 2u <= VRAM_SIZE) std::memcpy(&v16, vram_.data() + off, 2);
        return rgba16_to_rgba32(v16);
    } else if (psm == PSMT8) {
        uint32_t stride_px = bw_eff * 64u;
        uint32_t off = (base_byte + y * stride_px + x) % VRAM_SIZE;
        return vram_[off];
    } else if (psm == PSMT4) {
        uint32_t stride_px = bw_eff * 64u;
        uint32_t px_idx = y * stride_px + x;
        uint32_t off = (base_byte + (px_idx >> 1)) % VRAM_SIZE;
        return (px_idx & 1u) ? ((vram_[off] >> 4) & 0x0Fu) : (vram_[off] & 0x0Fu);
    } else if (psm == PSMT8H) {
        uint32_t page = (y >> 5) * bw_eff + (x >> 6);
        uint32_t local = ((y & 31u) << 6) | (x & 63u);
        uint32_t off = (base_byte + page * 8192u + local * 4u + 3u) % VRAM_SIZE;
        return vram_[off];
    } else if (psm == PSMT4HL) {
        uint32_t page = (y >> 5) * bw_eff + (x >> 6);
        uint32_t local = ((y & 31u) << 6) | (x & 63u);
        uint32_t off = (base_byte + page * 8192u + local * 4u + 3u) % VRAM_SIZE;
        return vram_[off] & 0x0Fu;
    } else if (psm == PSMT4HH) {
        uint32_t page = (y >> 5) * bw_eff + (x >> 6);
        uint32_t local = ((y & 31u) << 6) | (x & 63u);
        uint32_t off = (base_byte + page * 8192u + local * 4u + 3u) % VRAM_SIZE;
        return (vram_[off] >> 4) & 0x0Fu;
    }
    return 0;
}

namespace {

inline void calc_vram_page_range(uint32_t bp, uint32_t bw, uint32_t psm,
                                 uint32_t w, uint32_t h,
                                 uint32_t& out_p0, uint32_t& out_cnt) {
    if (w == 0 || h == 0) {
        out_p0 = 0;
        out_cnt = 0;
        return;
    }
    uint32_t bw_eff = bw ? bw : 1u;
    uint32_t base_byte = (bp * 256u) % GsState::VRAM_SIZE;
    uint32_t span_bytes = 0;
    if (psm == PSMCT32 || psm == PSMCT24 || psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH) {
        uint32_t max_page = (((h - 1u) >> 5) * bw_eff) + ((w - 1u) >> 6);
        span_bytes = (max_page + 1u) * 8192u;
    } else if (psm == PSMCT16 || psm == PSMCT16S) {
        uint32_t max_page = (((h - 1u) >> 6) * bw_eff) + ((w - 1u) >> 6);
        span_bytes = (max_page + 1u) * 8192u;
    } else if (psm == PSMT8) {
        span_bytes = h * bw_eff * 64u;
    } else {
        span_bytes = (h * bw_eff * 64u + 1u) >> 1;
    }
    constexpr uint32_t kPages = static_cast<uint32_t>(GsState::VRAM_SIZE / 8192u);
    out_p0 = (base_byte >> 13) % kPages;
    uint32_t cnt = ((base_byte & 8191u) + span_bytes + 8191u) >> 13;
    out_cnt = (cnt > kPages) ? kPages : cnt;
}

inline bool pages_overlap(uint32_t a0, uint32_t ac, uint32_t b0, uint32_t bc) {
    if (ac == 0 || bc == 0) return false;
    constexpr uint32_t kPages = static_cast<uint32_t>(GsState::VRAM_SIZE / 8192u);
    if (ac >= kPages || bc >= kPages) return true;
    uint32_t a1 = a0 + ac;
    uint32_t b1 = b0 + bc;
    if (a1 <= kPages && b1 <= kPages) {
        return !(a1 <= b0 || b1 <= a0);
    }
    // Wrap-around case: check [a0, a1) against [b0, b1) modulo kPages
    auto seg_overlap = [](uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1) {
        return !(x1 <= y0 || y1 <= x0);
    };
    uint32_t a0_lo = a0, a1_lo = std::min(a1, kPages);
    uint32_t a0_hi = 0,  a1_hi = (a1 > kPages) ? (a1 - kPages) : 0;
    uint32_t b0_lo = b0, b1_lo = std::min(b1, kPages);
    uint32_t b0_hi = 0,  b1_hi = (b1 > kPages) ? (b1 - kPages) : 0;
    if (seg_overlap(a0_lo, a1_lo, b0_lo, b1_lo)) return true;
    if (a1_hi && seg_overlap(a0_hi, a1_hi, b0_lo, b1_lo)) return true;
    if (b1_hi && seg_overlap(a0_lo, a1_lo, b0_hi, b1_hi)) return true;
    if (a1_hi && b1_hi && seg_overlap(a0_hi, a1_hi, b0_hi, b1_hi)) return true;
    return false;
}

// Pending slots are always PSMT8H / PSMT4HL / PSMT4HH (high 8-bit alpha plane only).
inline bool pending_plane_overlaps(uint32_t slot_dpsm, uint32_t other_psm) {
    if (other_psm == PSMCT24) return false; // low 24-bit RGB only
    if (slot_dpsm == PSMT4HH && other_psm == PSMT4HL) return false; // independent nibbles
    if (slot_dpsm == PSMT4HL && other_psm == PSMT4HH) return false; // independent nibbles
    return true;
}

inline void release_slot_buf(std::vector<uint8_t>& buf) {
    buf.clear();
    if (buf.capacity() > 65536u) {
        std::vector<uint8_t>().swap(buf);
    }
}

} // namespace

void GsState::materialize_pending_hwreg() {
    uint64_t mask = pending_active_mask_;
    while (mask) {
        int i = __builtin_ctzll(mask);
        mask &= mask - 1ull;
        auto& s = pending_slots_[i];
        if (s.active && s.src_ptr) {
            s.buf.assign(s.src_ptr, s.src_ptr + s.src_size);
            s.src_ptr = nullptr;
            s.src_size = 0;
        }
    }
}

void GsState::flush_pending_slot(int idx) {
    if (idx < 0 || idx >= static_cast<int>(kMaxPendingSlots)) return;
    auto& s = pending_slots_[idx];
    if (!s.active) return;
    ++stats_.hwreg_flushes;
    s.active = false;
    pending_active_mask_ &= ~(1ull << idx);
    if (active_hwreg_slot_ == idx) active_hwreg_slot_ = -1;
    const uint8_t* ptr = s.src_ptr ? s.src_ptr : s.buf.data();
    size_t sz = s.src_ptr ? s.src_size : s.buf.size();
    s.src_ptr = nullptr;
    s.src_size = 0;
    if (ptr && sz > 0) {
        uint32_t cx = 0, cy = 0;
        commit_hwreg_to_vram(s.dbp, s.dbw, s.dpsm, 0, 0, s.w, s.h, cx, cy, ptr, sz);
    }
    release_slot_buf(s.buf);
}

void GsState::flush_overlapping_pending(uint32_t p0, uint32_t pcnt, uint32_t psm, int skip_idx) {
    if (pcnt == 0) return;
    uint64_t mask = pending_active_mask_;
    while (mask) {
        int i = __builtin_ctzll(mask);
        mask &= mask - 1ull;
        if (i == skip_idx) continue;
        const auto& s = pending_slots_[i];
        if (pending_plane_overlaps(s.dpsm, psm) &&
            pages_overlap(s.page_start, s.page_count, p0, pcnt)) {
            flush_pending_slot(i);
        }
    }
}

void GsState::flush_pending_hwreg() {
    uint64_t mask = pending_active_mask_;
    while (mask) {
        int i = __builtin_ctzll(mask);
        mask &= mask - 1ull;
        flush_pending_slot(i);
    }
}

void GsState::write_hwreg_data(const uint8_t* data, size_t bytes) {
    if (trx_dir_ != 0 || trx_rrw_ == 0 || trx_rrh_ == 0) return;
    stats_.gif_image_bytes += bytes;

    // Accumulate 64-bit (dual-32-bit) content hash.
    // For small transfers (< 4 KB: fonts, icons, thin UI glyphs), hash every byte.
    // For large textures (>= 4 KB: backgrounds, sprites, battle effects), hash first 256 B +
    // last 256 B + 64 B every 256 B (1/4 stride) to cut Vita LPDDR2 read bandwidth by 75%.
    if (hwreg_origin_zero_ && bytes > 0) {
        uint32_t h1 = (active_hwreg_slot_ >= 0) ? pending_slots_[active_hwreg_slot_].hash1 : hwreg_hash1_;
        uint32_t h2 = (active_hwreg_slot_ >= 0) ? pending_slots_[active_hwreg_slot_].hash2 : hwreg_hash2_;
        auto hash_range = [&](const uint8_t* ptr, size_t len, size_t step_bytes) {
            size_t i = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
            if (len >= 64u) {
                uint32_t init0[4] = { h1, h2, h1 ^ 0x85EBCA6Bu, h2 ^ 0xC2B2AE35u };
                uint32_t init1[4] = { h1 ^ 0x9E3779B9u, h2 ^ 0x7F4A7C15u, h1 ^ 0x1B873593u, h2 ^ 0xCC9E2D51u };
                uint32_t init2[4] = { h1 ^ 0x27D4EB2Du, h2 ^ 0x165667B1u, h1 ^ 0xD3A2646Cu, h2 ^ 0xFD7046C5u };
                uint32_t init3[4] = { h1 ^ 0xB55A4F09u, h2 ^ 0x62A9D9EDu, h1 ^ 0x3C6EF372u, h2 ^ 0xA54FF53Au };
                uint32x4_t v0 = vld1q_u32(init0);
                uint32x4_t v1 = vld1q_u32(init1);
                uint32x4_t v2 = vld1q_u32(init2);
                uint32x4_t v3 = vld1q_u32(init3);
                for (; i + 64u <= len; i += step_bytes) {
                    __builtin_prefetch(ptr + i + step_bytes * 2u, 0, 0);
                    uint32x4_t d0 = vld1q_u32(reinterpret_cast<const uint32_t*>(ptr + i + 0u));
                    uint32x4_t d1 = vld1q_u32(reinterpret_cast<const uint32_t*>(ptr + i + 16u));
                    uint32x4_t d2 = vld1q_u32(reinterpret_cast<const uint32_t*>(ptr + i + 32u));
                    uint32x4_t d3 = vld1q_u32(reinterpret_cast<const uint32_t*>(ptr + i + 48u));
                    v0 = vaddq_u32(veorq_u32(v0, d0), vshlq_n_u32(v0, 5));
                    v1 = vaddq_u32(veorq_u32(v1, d1), vshrq_n_u32(v1, 7));
                    v2 = vaddq_u32(veorq_u32(v2, d2), vshlq_n_u32(v2, 11));
                    v3 = vaddq_u32(veorq_u32(v3, d3), vshrq_n_u32(v3, 13));
                }
                v0 = veorq_u32(v0, v2);
                v1 = veorq_u32(v1, v3);
                uint32_t t0[4], t1[4];
                vst1q_u32(t0, v0);
                vst1q_u32(t1, v1);
                h1 = ((t0[0] ^ t0[2]) * 16777619u) ^ ((t1[0] ^ t1[2]) * 2246822519u);
                h2 = ((t0[1] ^ t0[3]) * 2246822519u) ^ ((t1[1] ^ t1[3]) * 16777619u);
            }
#else
            if (len >= 16u) {
                uint32_t a0 = h1;
                uint32_t a1 = h2;
                uint32_t a2 = h1 ^ 0x85EBCA6Bu;
                uint32_t a3 = h2 ^ 0xC2B2AE35u;
                size_t sc_step = (step_bytes > 64u) ? (step_bytes >> 2) : 16u;
                for (; i + 16u <= len; i += sc_step) {
                    uint32_t w0, w1, w2, w3;
                    std::memcpy(&w0, ptr + i + 0u, 4);
                    std::memcpy(&w1, ptr + i + 4u, 4);
                    std::memcpy(&w2, ptr + i + 8u, 4);
                    std::memcpy(&w3, ptr + i + 12u, 4);
                    a0 = (a0 ^ w0) * 16777619u;
                    a1 = (a1 ^ (w1 + 0x9E3779B9u)) * 2246822519u;
                    a2 = (a2 ^ w2) * 16777619u;
                    a3 = (a3 ^ (w3 + 0x9E3779B9u)) * 2246822519u;
                }
                h1 = (a0 ^ a2) * 16777619u;
                h2 = (a1 ^ a3) * 2246822519u;
            }
#endif
            if (step_bytes == 64u) {
                for (; i + 4u <= len; i += 4u) {
                    uint32_t w;
                    std::memcpy(&w, ptr + i, 4);
                    h1 = (h1 ^ w) * 16777619u;
                    h2 = (h2 ^ (w + 0x9E3779B9u)) * 2246822519u;
                }
                if (i < len) {
                    uint32_t tail = 0;
                    for (size_t j = i; j < len; ++j) {
                        tail |= static_cast<uint32_t>(ptr[j]) << ((j - i) * 8u);
                    }
                    h1 = (h1 ^ tail) * 16777619u;
                    h2 = (h2 ^ (tail + 0x9E3779B9u)) * 2246822519u;
                }
            }
        };

        if (bytes >= 16384u) {
            hash_range(data, 128u, 64u);
            hash_range(data + 128u, bytes - 256u, 512u);
            hash_range(data + bytes - 128u, 128u, 64u);
        } else if (bytes >= 4096u) {
            hash_range(data, 128u, 64u);
            hash_range(data + 128u, bytes - 256u, 256u);
            hash_range(data + bytes - 128u, 128u, 64u);
        } else {
            hash_range(data, bytes, 64u);
        }
        if (active_hwreg_slot_ >= 0) {
            auto& ps = pending_slots_[active_hwreg_slot_];
            ps.hash1 = h1;
            ps.hash2 = h2;
            ps.bytes += static_cast<uint32_t>(bytes);
        } else {
            hwreg_hash1_ = h1;
            hwreg_hash2_ = h2;
            hwreg_bytes_ += static_cast<uint32_t>(bytes);
        }
    }

    // Zero-copy lazy VRAM writeback for full-texture PSMT8H/PSMT4HH/PSMT4HL streaming:
    // If delivered in a single chunk (common case), keep a pointer into the active DMA stream
    // with zero memcpy; fall back to slot.buf only for multi-chunk transfers.
    if (active_hwreg_slot_ >= 0) {
        auto& ps = pending_slots_[active_hwreg_slot_];
        if (bytes > 0) {
            if (!ps.src_ptr && ps.buf.empty()) {
                ps.src_ptr = data;
                ps.src_size = bytes;
            } else {
                if (ps.src_ptr) {
                    ps.buf.assign(ps.src_ptr, ps.src_ptr + ps.src_size);
                    ps.src_ptr = nullptr;
                    ps.src_size = 0;
                }
                size_t old_sz = ps.buf.size();
                ps.buf.resize(old_sz + bytes);
                std::memcpy(ps.buf.data() + old_sz, data, bytes);
            }
        }
        return;
    }

    commit_hwreg_to_vram(blt_dbp_, blt_dbw_, blt_dpsm_,
                         trx_dsax_, trx_dsay_, trx_rrw_, trx_rrh_,
                         trx_cur_x_, trx_cur_y_, data, bytes);
}

void GsState::commit_hwreg_to_vram(uint32_t dbp, uint32_t dbw, uint32_t dpsm,
                                   uint32_t dsax, uint32_t dsay, uint32_t rrw, uint32_t rrh,
                                   uint32_t& cur_x, uint32_t& cur_y,
                                   const uint8_t* data, size_t bytes) {
    if (rrw == 0 || rrh == 0 || bytes == 0) return;

    constexpr uint32_t kMask = static_cast<uint32_t>(VRAM_SIZE - 1u);
    uint8_t* vram_p = vram_.data();
    uint32_t base_byte = (dbp << 8) & kMask;
    uint32_t bw_eff = dbw ? dbw : 1u;
    uint32_t clk = ++vram_clock_;

    if (dpsm == PSMT8H) {
        // Fast batched horizontal-span path for H3D's dominant PSMT8H tile streaming
        size_t i = 0;
        while (i < bytes) {
            uint32_t x = dsax + cur_x;
            uint32_t y = dsay + cur_y;
            uint32_t row_rem  = rrw - cur_x;
            uint32_t page_rem = 64u - (x & 63u);
            uint32_t span = std::min(row_rem, page_rem);
            if (span > bytes - i) span = static_cast<uint32_t>(bytes - i);

            uint32_t page  = (y >> 5) * bw_eff + (x >> 6);
            uint32_t local = ((y & 31u) << 6) | (x & 63u);
            uint32_t off   = (base_byte + (page << 13) + (local << 2) + 3u) & kMask;
            page_gen_hi_[off >> 13] = clk;

            uint8_t* dst = vram_p + off;
            const uint8_t* src = data + i;
            // Within a single 64-pixel page row, off never wraps VRAM_SIZE
            uint32_t k = 0;
            for (; k + 3 < span; k += 4) {
                dst[k << 2]       = src[k];
                dst[(k + 1) << 2] = src[k + 1];
                dst[(k + 2) << 2] = src[k + 2];
                dst[(k + 3) << 2] = src[k + 3];
            }
            for (; k < span; ++k) {
                dst[k << 2] = src[k];
            }

            i += span;
            cur_x += span;
            if (cur_x >= rrw) {
                cur_x = 0;
                if (++cur_y >= rrh) cur_y = 0;
            }
        }
        return;
    }

    if (dpsm == PSMT4HL || dpsm == PSMT4HH) {
        // Fast batched horizontal-span path for 4-bit alpha-plane fonts & UI (PSMT4HL / PSMT4HH)
        const bool is_hh = (dpsm == PSMT4HH);
        size_t i = 0;
        uint32_t nib_phase = 0; // 0 = low nibble, 1 = high nibble
        while (i < bytes) {
            uint32_t x = dsax + cur_x;
            uint32_t y = dsay + cur_y;
            uint32_t row_rem  = rrw - cur_x;
            uint32_t page_rem = 64u - (x & 63u);
            uint32_t rem_nibs = static_cast<uint32_t>((bytes - i) * 2u - nib_phase);
            uint32_t span = std::min({ row_rem, page_rem, rem_nibs });

            uint32_t page  = (y >> 5) * bw_eff + (x >> 6);
            uint32_t local = ((y & 31u) << 6) | (x & 63u);
            uint32_t off   = (base_byte + (page << 13) + (local << 2) + 3u) & kMask;
            page_gen_hi_[off >> 13] = clk;

            uint8_t* dst = vram_p + off;
            uint32_t k = 0;
            if (nib_phase == 1u && k < span) {
                uint8_t nib = (data[i] >> 4) & 0x0Fu;
                dst[k << 2] = is_hh
                    ? static_cast<uint8_t>((dst[k << 2] & 0x0Fu) | (nib << 4))
                    : static_cast<uint8_t>((dst[k << 2] & 0xF0u) | nib);
                ++k;
                ++i;
                nib_phase = 0;
            }
            if (is_hh) {
                for (; k + 1 < span; k += 2, ++i) {
                    uint8_t b = data[i];
                    dst[k << 2]       = static_cast<uint8_t>((dst[k << 2] & 0x0Fu) | ((b & 0x0Fu) << 4));
                    dst[(k + 1) << 2] = static_cast<uint8_t>((dst[(k + 1) << 2] & 0x0Fu) | (b & 0xF0u));
                }
            } else {
                for (; k + 1 < span; k += 2, ++i) {
                    uint8_t b = data[i];
                    dst[k << 2]       = static_cast<uint8_t>((dst[k << 2] & 0xF0u) | (b & 0x0Fu));
                    dst[(k + 1) << 2] = static_cast<uint8_t>((dst[(k + 1) << 2] & 0xF0u) | (b >> 4));
                }
            }
            if (k < span) {
                uint8_t nib = data[i] & 0x0Fu;
                dst[k << 2] = is_hh
                    ? static_cast<uint8_t>((dst[k << 2] & 0x0Fu) | (nib << 4))
                    : static_cast<uint8_t>((dst[k << 2] & 0xF0u) | nib);
                nib_phase = 1;
            }

            cur_x += span;
            if (cur_x >= rrw) {
                cur_x = 0;
                if (++cur_y >= rrh) cur_y = 0;
            }
        }
        return;
    }

    if (dpsm == PSMCT32) {
        size_t n_px = bytes >> 2;
        size_t idx = 0;
        while (idx < n_px) {
            uint32_t x = dsax + cur_x;
            uint32_t y = dsay + cur_y;
            uint32_t row_rem  = rrw - cur_x;
            uint32_t page_rem = 64u - (x & 63u);
            uint32_t span = std::min(row_rem, page_rem);
            if (span > n_px - idx) span = static_cast<uint32_t>(n_px - idx);

            uint32_t page  = (y >> 5) * bw_eff + (x >> 6);
            uint32_t local = ((y & 31u) << 6) | (x & 63u);
            uint32_t off   = (base_byte + (page << 13) + (local << 2)) & kMask;
            page_gen_lo_[off >> 13] = clk;
            page_gen_hi_[off >> 13] = clk;

            std::memcpy(vram_p + off, data + (idx << 2), span << 2);

            idx += span;
            cur_x += span;
            if (cur_x >= rrw) {
                cur_x = 0;
                if (++cur_y >= rrh) cur_y = 0;
            }
        }
        return;
    }

    if (dpsm == PSMT8) {
        uint32_t stride_px = bw_eff << 6;
        size_t i = 0;
        while (i < bytes) {
            uint32_t x = dsax + cur_x;
            uint32_t y = dsay + cur_y;
            uint32_t row_rem = rrw - cur_x;
            uint32_t span = row_rem;
            if (span > bytes - i) span = static_cast<uint32_t>(bytes - i);
            uint32_t off = (base_byte + y * stride_px + x) & kMask;
            if (off + span <= VRAM_SIZE) {
                std::memcpy(vram_p + off, data + i, span);
                page_gen_lo_[off >> 13] = clk;
                page_gen_hi_[off >> 13] = clk;
                page_gen_lo_[(off + span - 1u) >> 13] = clk;
                page_gen_hi_[(off + span - 1u) >> 13] = clk;
            } else {
                for (uint32_t k = 0; k < span; ++k) {
                    uint32_t o = (off + k) & kMask;
                    vram_p[o] = data[i + k];
                    page_gen_lo_[o >> 13] = clk;
                    page_gen_hi_[o >> 13] = clk;
                }
            }
            i += span;
            cur_x += span;
            if (cur_x >= rrw) {
                cur_x = 0;
                if (++cur_y >= rrh) cur_y = 0;
            }
        }
        return;
    }

    auto advance = [&]() {
        ++cur_x;
        if (cur_x >= rrw) {
            cur_x = 0;
            ++cur_y;
            if (cur_y >= rrh) {
                cur_y = 0;
            }
        }
    };

    if (dpsm == PSMCT24) {
        for (size_t i = 0; i + 3 <= bytes; i += 3) {
            uint32_t px = data[i] | (static_cast<uint32_t>(data[i + 1]) << 8) |
                          (static_cast<uint32_t>(data[i + 2]) << 16);
            write_vram_pixel(dbp, dbw, PSMCT24, dsax + cur_x, dsay + cur_y, px);
            advance();
        }
    } else if (dpsm == PSMCT16 || dpsm == PSMCT16S) {
        for (size_t i = 0; i + 2 <= bytes; i += 2) {
            uint16_t px;
            std::memcpy(&px, data + i, 2);
            write_vram_pixel(dbp, dbw, dpsm, dsax + cur_x, dsay + cur_y, px);
            advance();
        }
    } else if (dpsm == PSMT4) {
        for (size_t i = 0; i < bytes; ++i) {
            write_vram_pixel(dbp, dbw, PSMT4, dsax + cur_x, dsay + cur_y, data[i] & 0x0Fu);
            advance();
            write_vram_pixel(dbp, dbw, PSMT4, dsax + cur_x, dsay + cur_y, (data[i] >> 4) & 0x0Fu);
            advance();
        }
    }
}

uint64_t GsState::ensure_texture_uploaded(int ctxt, int& out_w, int& out_h) {
    uint64_t t0 = tex0_[ctxt];
    uint32_t tbp0 = static_cast<uint32_t>(t0 & 0x3FFFull);
    uint32_t tbw  = static_cast<uint32_t>((t0 >> 14) & 0x3Full);
    uint32_t psm  = static_cast<uint32_t>((t0 >> 20) & 0x3Full);
    uint32_t tw_l = static_cast<uint32_t>((t0 >> 26) & 0xFull);
    uint32_t th_l = static_cast<uint32_t>((t0 >> 30) & 0xFull);
    uint32_t cbp  = static_cast<uint32_t>((t0 >> 37) & 0x3FFFull);
    uint32_t cpsm = static_cast<uint32_t>((t0 >> 51) & 0xFull);
    uint32_t csm  = static_cast<uint32_t>((t0 >> 55) & 0x1ull);
    uint32_t csa  = static_cast<uint32_t>((t0 >> 56) & 0x1Full);

    out_w = 1 << std::min(tw_l, 10u);
    out_h = 1 << std::min(th_l, 10u);

    bool paletted = (psm == PSMT8 || psm == PSMT4 || psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH);
    bool is_hi_only = (psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH);

    uint32_t expected_bytes = 0;
    if (psm == PSMT8H || psm == PSMT8) expected_bytes = static_cast<uint32_t>(out_w) * static_cast<uint32_t>(out_h);
    else if (psm == PSMT4 || psm == PSMT4HL || psm == PSMT4HH) expected_bytes = (static_cast<uint32_t>(out_w) * static_cast<uint32_t>(out_h)) >> 1;
    else if (psm == PSMCT32)           expected_bytes = static_cast<uint32_t>(out_w) * static_cast<uint32_t>(out_h) * 4u;
    else if (psm == PSMCT24)           expected_bytes = static_cast<uint32_t>(out_w) * static_cast<uint32_t>(out_h) * 3u;
    else if (psm == PSMCT16 || psm == PSMCT16S) expected_bytes = static_cast<uint32_t>(out_w) * static_cast<uint32_t>(out_h) * 2u;

    // Check if any pending lazy HWREG slot matches this exact full texture
    ++stats_.tex_resolve_calls;
    int matched_slot = -1;
    const uint8_t* pending_data = nullptr;
    uint32_t pending_h1 = 0;
    uint32_t pending_h2 = 0;
    if (expected_bytes > 0) {
        auto try_match_slot = [&](int i) -> bool {
            auto& ps = pending_slots_[i];
            if (ps.dbp == tbp0 && ps.dpsm == psm &&
                ps.w == static_cast<uint32_t>(out_w) && ps.h == static_cast<uint32_t>(out_h) &&
                ps.bytes == expected_bytes &&
                (!paletted || cbp != ps.dbp)) {
                const uint8_t* pd = ps.src_ptr ? ps.src_ptr : ps.buf.data();
                size_t psz = ps.src_ptr ? ps.src_size : ps.buf.size();
                if (psz == expected_bytes && pd != nullptr) {
                    matched_slot = i;
                    pending_data = pd;
                    pending_h1 = ps.hash1;
                    pending_h2 = ps.hash2;
                    ps.consumed = true;
                    ps.lru_tick = ++pending_lru_clock_;
                    last_pending_slot_ = i;
                    return true;
                }
            }
            return false;
        };
        if (last_pending_slot_ >= 0 &&
            (pending_active_mask_ & (1ull << last_pending_slot_)) != 0ull &&
            try_match_slot(last_pending_slot_)) {
            // Fast 1-entry pending slot hit
        } else {
            uint64_t mask = pending_active_mask_;
            while (mask) {
                int i = __builtin_ctzll(mask);
                mask &= mask - 1ull;
                if (try_match_slot(i)) break;
            }
        }
    }
    bool pending_match = (matched_slot >= 0);
    if (!pending_match) {
        // Only flush pending slots whose VRAM pages & bit-planes overlap this texture or its CLUT
        uint32_t tex_p0 = 0, tex_pcnt = 0;
        calc_vram_page_range(tbp0, tbw, psm, static_cast<uint32_t>(out_w), static_cast<uint32_t>(out_h),
                             tex_p0, tex_pcnt);
        flush_overlapping_pending(tex_p0, tex_pcnt, psm);
    }
    if (paletted) {
        uint32_t clut_base_b = (cbp * 256u) % VRAM_SIZE;
        uint32_t clut_p0 = (clut_base_b >> 13) % VRAM_PAGES;
        flush_overlapping_pending(clut_p0, 2u, PSMCT32, matched_slot);
    }

    uint32_t bw_eff = std::max(tbw, 1u);
    uint32_t tex_base = (tbp0 * 256u) % VRAM_SIZE;
    uint64_t sig = 0;
    uint64_t slot_key = t0 & 0x1FFFFFFFFFFFFFFFull; // include CSA[60:56], mask out CLD[63:61]

    if (!pending_match) {
        // Compute per-page VRAM generation signature for only the pages & bit-planes touched by this texture & CLUT
        uint32_t tex_span_bytes = 0;
        if (psm == PSMCT32 || psm == PSMCT24 || is_hi_only) {
            uint32_t max_page = ((static_cast<uint32_t>(out_h - 1) >> 5) * bw_eff) + (static_cast<uint32_t>(out_w - 1) >> 6);
            tex_span_bytes = (max_page + 1u) * 8192u;
        } else if (psm == PSMCT16 || psm == PSMCT16S) {
            uint32_t max_page = ((static_cast<uint32_t>(out_h - 1) >> 6) * bw_eff) + (static_cast<uint32_t>(out_w - 1) >> 6);
            tex_span_bytes = (max_page + 1u) * 8192u;
        } else if (psm == PSMT8) {
            tex_span_bytes = static_cast<uint32_t>(out_h) * bw_eff * 64u;
        } else { // PSMT4
            tex_span_bytes = (static_cast<uint32_t>(out_h) * bw_eff * 64u + 1u) >> 1;
        }

        uint32_t max_g = 0;
        uint32_t sum_g = 0;
        auto acc_range = [&](uint32_t start_byte, uint32_t span_bytes, bool check_lo, bool check_hi) {
            if (span_bytes == 0) return;
            uint32_t p0 = (start_byte >> 13) % VRAM_PAGES;
            uint32_t num_p = ((start_byte & 8191u) + span_bytes + 8191u) >> 13;
            if (num_p > VRAM_PAGES) num_p = VRAM_PAGES;
            for (uint32_t i = 0; i < num_p; ++i) {
                uint32_t idx = (p0 + i) % VRAM_PAGES;
                uint32_t g = 0;
                if (check_lo && check_hi) {
                    g = std::max(page_gen_lo_[idx], page_gen_hi_[idx]);
                } else if (check_lo) {
                    g = page_gen_lo_[idx];
                } else {
                    g = page_gen_hi_[idx];
                }
                if (g > max_g) max_g = g;
                sum_g = sum_g * 131u + g;
            }
        };
        if (psm == PSMCT24) {
            acc_range(tex_base, tex_span_bytes, true, false);
        } else if (is_hi_only) {
            acc_range(tex_base, tex_span_bytes, false, true);
        } else {
            acc_range(tex_base, tex_span_bytes, true, true);
        }
        if (paletted) {
            uint32_t clut_base = (cbp * 256u) % VRAM_SIZE;
            acc_range(clut_base, 8192u, true, true);
        }
        sig = (static_cast<uint64_t>(max_g) << 32) | static_cast<uint64_t>(sum_g);

        if (slot_key == last_slot_key_ && sig == last_slot_sig_ && last_slot_content_key_ != 0 &&
            (!renderer_ || renderer_->has_texture(last_slot_content_key_))) {
            ++stats_.tex_slot_hits;
            return last_slot_content_key_;
        }
        auto slot_it = tex_slot_cache_.find(slot_key);
        if (slot_it != tex_slot_cache_.end() && slot_it->second.page_sig == sig &&
            (!renderer_ || renderer_->has_texture(slot_it->second.content_key))) {
            last_slot_key_ = slot_key;
            last_slot_sig_ = sig;
            last_slot_content_key_ = slot_it->second.content_key;
            ++stats_.tex_slot_hits;
            return slot_it->second.content_key;
        }
    }

    // Build CLUT (if paletted) using 16-entry page-tracked cache, and compute fast dual-32-bit content hash
    const uint32_t* clut = nullptr;
    uint32_t h1 = 2166136261u;
    uint32_t h2 = 0x9E3779B9u;
    auto mix32 = [&](uint32_t v) {
        h1 = (h1 ^ v) * 16777619u;
        h2 = (h2 ^ (v + 0x9E3779B9u)) * 2246822519u;
    };
    mix32((static_cast<uint32_t>(out_w) << 16) | static_cast<uint32_t>(out_h));
    mix32(psm);

    constexpr uint32_t kMask = static_cast<uint32_t>(VRAM_SIZE - 1u);
    const uint8_t* vram_p = vram_.data();

    if (paletted) {
        int entries = (psm == PSMT4 || psm == PSMT4HL || psm == PSMT4HH) ? 16 : 256;
        uint32_t clut_base_b = (cbp << 8) & kMask;
        uint32_t cp0 = (clut_base_b >> 13) % VRAM_PAGES;
        uint32_t cp1 = (cp0 + 1u) % VRAM_PAGES;
        uint32_t cg0 = std::max(page_gen_lo_[cp0], page_gen_hi_[cp0]);
        uint32_t cg1 = std::max(page_gen_lo_[cp1], page_gen_hi_[cp1]);
        uint64_t clut_sig = (static_cast<uint64_t>(cg0) << 32) | static_cast<uint64_t>(cg1);

        uint32_t cidx = (cbp ^ (csa << 2) ^ (static_cast<uint32_t>(entries) >> 4)) & (kClutCacheSize - 1u);
        ClutCacheEntry& ce = clut_cache_[cidx];
        clut = ce.rgba;

        if (!ce.valid || ce.cbp != cbp || ce.cpsm != cpsm ||
            ce.csm != csm || ce.csa != csa ||
            ce.entries != entries || ce.sig != clut_sig) {
            uint32_t ch1 = 2166136261u;
            uint32_t ch2 = 0x9E3779B9u;
            uint32_t csa_off = (entries == 16) ? (csa << 4) : 0u;
            if (cpsm == PSMCT32 && csm == 0) {
                for (int i = 0; i < entries; ++i) {
                    uint32_t ci = csm1_clut_index(csa_off + static_cast<uint32_t>(i));
                    uint32_t cx = ci & 15u;
                    uint32_t cy = ci >> 4;
                    uint32_t page = (cy >> 5) + (cx >> 6);
                    uint32_t local = ((cy & 31u) << 6) | (cx & 63u);
                    uint32_t off = (clut_base_b + (page << 13) + (local << 2)) & kMask;
                    uint32_t raw = 0;
                    std::memcpy(&raw, vram_p + off, 4);
                    uint32_t r = raw & 0xFFu;
                    uint32_t g = (raw >> 8) & 0xFFu;
                    uint32_t b = (raw >> 16) & 0xFFu;
                    uint32_t a = ps2_alpha_to_u8((raw >> 24) & 0xFFu);
                    uint32_t col = r | (g << 8) | (b << 16) | (a << 24);
                    ce.rgba[i] = col;
                    ch1 = (ch1 ^ col) * 16777619u;
                    ch2 = (ch2 ^ (col + 0x9E3779B9u)) * 2246822519u;
                }
            } else {
                uint32_t clut_bw = 1; // 64 px stride for CLUT storage
                for (int i = 0; i < entries; ++i) {
                    uint32_t cx = 0, cy = 0;
                    if (csm == 0) {
                        uint32_t ci = csm1_clut_index(csa_off + static_cast<uint32_t>(i));
                        cx = ci & 15u;
                        cy = ci >> 4;
                    } else {
                        if (entries == 16) {
                            cx = csa_off + static_cast<uint32_t>(i);
                            cy = 0;
                        } else {
                            cx = static_cast<uint32_t>(i) & 15u;
                            cy = static_cast<uint32_t>(i) >> 4;
                        }
                    }
                    uint32_t raw = read_vram_pixel(cbp, clut_bw, cpsm, cx, cy);
                    uint32_t r = raw & 0xFFu;
                    uint32_t g = (raw >> 8) & 0xFFu;
                    uint32_t b = (raw >> 16) & 0xFFu;
                    uint32_t a = ps2_alpha_to_u8((raw >> 24) & 0xFFu);
                    uint32_t col = r | (g << 8) | (b << 16) | (a << 24);
                    ce.rgba[i] = col;
                    ch1 = (ch1 ^ col) * 16777619u;
                    ch2 = (ch2 ^ (col + 0x9E3779B9u)) * 2246822519u;
                }
            }
            ce.valid   = true;
            ce.cbp     = cbp;
            ce.cpsm    = cpsm;
            ce.csm     = csm;
            ce.csa     = csa;
            ce.entries = entries;
            ce.sig     = clut_sig;
            ce.h1      = ch1;
            ce.h2      = ch2;
        }
        mix32(ce.h1);
        mix32(ce.h2);
    }

    // O(1) fast path: if a pending slot or the last direct HWREG transfer wrote this exact full texture at (0,0),
    // reuse its exact content hash without rescanning VRAM at all!
    if (pending_match) {
        ++stats_.tex_pending_hits;
        mix32(pending_h1);
        mix32(pending_h2);
    } else if (hwreg_origin_zero_ && expected_bytes > 0 &&
        hwreg_dbp_ == tbp0 && hwreg_dpsm_ == psm &&
        hwreg_w_ == static_cast<uint32_t>(out_w) && hwreg_h_ == static_cast<uint32_t>(out_h) &&
        hwreg_bytes_ == expected_bytes) {
        ++stats_.tex_pending_hits;
        mix32(hwreg_hash1_);
        mix32(hwreg_hash2_);
    } else if (psm == PSMT8H) {
        ++stats_.tex_vram_scans;
        // Full-pixel 32-bit hash (zero collisions for thin font/menu glyphs)
        for (int y = 0; y < out_h; ++y) {
            uint32_t py_base = (static_cast<uint32_t>(y) >> 5) * bw_eff;
            uint32_t ly = (static_cast<uint32_t>(y) & 31u) << 6;
            for (int bx = 0; bx < out_w; bx += 64) {
                uint32_t page = py_base + (static_cast<uint32_t>(bx) >> 6);
                uint32_t off = (tex_base + (page << 13) + (ly << 2) + 3u) & kMask;
                const uint8_t* p = vram_p + off;
                int lim = std::min(64, out_w - bx);
                int x = 0;
                for (; x + 3 < lim; x += 4) {
                    uint32_t w = static_cast<uint32_t>(p[x << 2]) |
                                 (static_cast<uint32_t>(p[(x + 1) << 2]) << 8) |
                                 (static_cast<uint32_t>(p[(x + 2) << 2]) << 16) |
                                 (static_cast<uint32_t>(p[(x + 3) << 2]) << 24);
                    mix32(w);
                }
                for (; x < lim; ++x) {
                    mix32(p[x << 2]);
                }
            }
        }
    } else if (psm == PSMT4HL || psm == PSMT4HH) {
        ++stats_.tex_vram_scans;
        const uint32_t shift = (psm == PSMT4HH) ? 4u : 0u;
        for (int y = 0; y < out_h; ++y) {
            uint32_t py_base = (static_cast<uint32_t>(y) >> 5) * bw_eff;
            uint32_t ly = (static_cast<uint32_t>(y) & 31u) << 6;
            for (int bx = 0; bx < out_w; bx += 64) {
                uint32_t page = py_base + (static_cast<uint32_t>(bx) >> 6);
                uint32_t off = (tex_base + (page << 13) + (ly << 2) + 3u) & kMask;
                const uint8_t* p = vram_p + off;
                int lim = std::min(64, out_w - bx);
                int x = 0;
                for (; x + 7 < lim; x += 8) {
                    uint32_t w = (((p[x << 2] >> shift) & 0x0Fu)) |
                                 (((p[(x + 1) << 2] >> shift) & 0x0Fu) << 4) |
                                 (((p[(x + 2) << 2] >> shift) & 0x0Fu) << 8) |
                                 (((p[(x + 3) << 2] >> shift) & 0x0Fu) << 12) |
                                 (((p[(x + 4) << 2] >> shift) & 0x0Fu) << 16) |
                                 (((p[(x + 5) << 2] >> shift) & 0x0Fu) << 20) |
                                 (((p[(x + 6) << 2] >> shift) & 0x0Fu) << 24) |
                                 (((p[(x + 7) << 2] >> shift) & 0x0Fu) << 28);
                    mix32(w);
                }
                for (; x < lim; ++x) {
                    mix32((p[x << 2] >> shift) & 0x0Fu);
                }
            }
        }
    } else if (psm == PSMCT32 || psm == PSMCT24) {
        ++stats_.tex_vram_scans;
        const uint32_t px_mask = (psm == PSMCT24) ? 0x00FFFFFFu : 0xFFFFFFFFu;
        for (int y = 0; y < out_h; ++y) {
            uint32_t py_base = (static_cast<uint32_t>(y) >> 5) * bw_eff;
            uint32_t ly = (static_cast<uint32_t>(y) & 31u) << 6;
            for (int bx = 0; bx < out_w; bx += 64) {
                uint32_t page = py_base + (static_cast<uint32_t>(bx) >> 6);
                uint32_t off = (tex_base + (page << 13) + (ly << 2)) & kMask;
                const uint8_t* p = vram_p + off;
                int lim = std::min(64, out_w - bx);
                for (int x = 0; x < lim; ++x) {
                    uint32_t w32 = 0;
                    std::memcpy(&w32, p + (x << 2), 4);
                    mix32(w32 & px_mask);
                }
            }
        }
    } else {
        for (int y = 0; y < out_h; ++y) {
            for (int x = 0; x < out_w; ++x) {
                mix32(read_vram_pixel(tbp0, tbw, psm, static_cast<uint32_t>(x), static_cast<uint32_t>(y)));
            }
        }
    }

    uint64_t content_key = (static_cast<uint64_t>(h1) << 32) | static_cast<uint64_t>(h2);
    if (content_key == 0) content_key = 1ull;
    if (!pending_match) {
        tex_slot_cache_[slot_key] = { sig, content_key };
        last_slot_key_ = slot_key;
        last_slot_sig_ = sig;
        last_slot_content_key_ = content_key;
    }

    if (content_table_contains(content_key) &&
        (!renderer_ || renderer_->has_texture(content_key))) {
        return content_key;
    }

    // Decode texture (and CLUT if paletted) into reusable RGBA8 buffer
    decode_buf_.resize(static_cast<size_t>(out_w) * static_cast<size_t>(out_h));
    uint32_t* rgba = decode_buf_.data();

    if (pending_match && psm == PSMT8H) {
        const uint8_t* src = pending_data;
        const size_t total = static_cast<size_t>(out_w) * static_cast<size_t>(out_h);
        size_t i = 0;
        for (; i + 3 < total; i += 4) {
            rgba[i + 0] = clut[src[i + 0]];
            rgba[i + 1] = clut[src[i + 1]];
            rgba[i + 2] = clut[src[i + 2]];
            rgba[i + 3] = clut[src[i + 3]];
        }
        for (; i < total; ++i) {
            rgba[i] = clut[src[i]];
        }
    } else if (pending_match && (psm == PSMT4HL || psm == PSMT4HH)) {
        const uint8_t* src = pending_data;
        const size_t total_bytes = (static_cast<size_t>(out_w) * static_cast<size_t>(out_h)) >> 1;
        size_t i = 0;
        for (; i + 1 < total_bytes; i += 2) {
            uint8_t b0 = src[i];
            uint8_t b1 = src[i + 1];
            rgba[i * 2 + 0] = clut[b0 & 0x0Fu];
            rgba[i * 2 + 1] = clut[b0 >> 4];
            rgba[i * 2 + 2] = clut[b1 & 0x0Fu];
            rgba[i * 2 + 3] = clut[b1 >> 4];
        }
        for (; i < total_bytes; ++i) {
            uint8_t b = src[i];
            rgba[i * 2]     = clut[b & 0x0Fu];
            rgba[i * 2 + 1] = clut[b >> 4];
        }
    } else if (psm == PSMT8H) {
        for (int y = 0; y < out_h; ++y) {
            uint32_t py_base = (static_cast<uint32_t>(y) >> 5) * bw_eff;
            uint32_t ly = (static_cast<uint32_t>(y) & 31u) << 6;
            uint32_t* dst_row = rgba + static_cast<size_t>(y) * static_cast<size_t>(out_w);
            for (int x = 0; x < out_w; ++x) {
                uint32_t page = py_base + (static_cast<uint32_t>(x) >> 6);
                uint32_t local = ly | (static_cast<uint32_t>(x) & 63u);
                uint32_t off = (tex_base + (page << 13) + (local << 2) + 3u) & kMask;
                dst_row[x] = clut[vram_p[off]];
            }
        }
    } else if (psm == PSMT4HL || psm == PSMT4HH) {
        const uint32_t shift = (psm == PSMT4HH) ? 4u : 0u;
        for (int y = 0; y < out_h; ++y) {
            uint32_t py_base = (static_cast<uint32_t>(y) >> 5) * bw_eff;
            uint32_t ly = (static_cast<uint32_t>(y) & 31u) << 6;
            uint32_t* dst_row = rgba + static_cast<size_t>(y) * static_cast<size_t>(out_w);
            for (int bx = 0; bx < out_w; bx += 64) {
                uint32_t page = py_base + (static_cast<uint32_t>(bx) >> 6);
                uint32_t off = (tex_base + (page << 13) + (ly << 2) + 3u) & kMask;
                const uint8_t* p = vram_p + off;
                int lim = std::min(64, out_w - bx);
                for (int x = 0; x < lim; ++x) {
                    dst_row[bx + x] = clut[(p[x << 2] >> shift) & 0x0Fu];
                }
            }
        }
    } else if (psm == PSMCT24) {
        for (int y = 0; y < out_h; ++y) {
            uint32_t py_base = (static_cast<uint32_t>(y) >> 5) * bw_eff;
            uint32_t ly = (static_cast<uint32_t>(y) & 31u) << 6;
            uint32_t* dst_row = rgba + static_cast<size_t>(y) * static_cast<size_t>(out_w);
            for (int bx = 0; bx < out_w; bx += 64) {
                uint32_t page = py_base + (static_cast<uint32_t>(bx) >> 6);
                uint32_t off = (tex_base + (page << 13) + (ly << 2)) & kMask;
                const uint8_t* p = vram_p + off;
                int lim = std::min(64, out_w - bx);
                for (int x = 0; x < lim; ++x) {
                    uint32_t raw = 0;
                    std::memcpy(&raw, p + (x << 2), 4);
                    dst_row[bx + x] = (raw & 0x00FFFFFFu) | 0xFF000000u;
                }
            }
        }
    } else if (psm == PSMCT32) {
        for (int y = 0; y < out_h; ++y) {
            uint32_t py_base = (static_cast<uint32_t>(y) >> 5) * bw_eff;
            uint32_t ly = (static_cast<uint32_t>(y) & 31u) << 6;
            uint32_t* dst_row = rgba + static_cast<size_t>(y) * static_cast<size_t>(out_w);
            for (int bx = 0; bx < out_w; bx += 64) {
                uint32_t page = py_base + (static_cast<uint32_t>(bx) >> 6);
                uint32_t off = (tex_base + (page << 13) + (ly << 2)) & kMask;
                const uint8_t* p = vram_p + off;
                int lim = std::min(64, out_w - bx);
                for (int x = 0; x < lim; ++x) {
                    uint32_t raw = 0;
                    std::memcpy(&raw, p + (x << 2), 4);
                    uint32_t a = ps2_alpha_to_u8((raw >> 24) & 0xFFu);
                    dst_row[bx + x] = (raw & 0x00FFFFFFu) | (a << 24);
                }
            }
        }
    } else {
        for (int y = 0; y < out_h; ++y) {
            uint32_t* dst_row = rgba + static_cast<size_t>(y) * static_cast<size_t>(out_w);
            for (int x = 0; x < out_w; ++x) {
                uint32_t raw = read_vram_pixel(tbp0, tbw, psm, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                uint32_t c = 0;
                if (paletted) {
                    c = clut[raw & 0xFFu];
                } else {
                    uint32_t r = raw & 0xFFu;
                    uint32_t g = (raw >> 8) & 0xFFu;
                    uint32_t b = (raw >> 16) & 0xFFu;
                    uint32_t a = ps2_alpha_to_u8((raw >> 24) & 0xFFu);
                    c = r | (g << 8) | (b << 16) | (a << 24);
                }
                dst_row[x] = c;
            }
        }
    }

    if (renderer_) {
        renderer_->upload_texture(content_key, out_w, out_h, rgba);
        ++stats_.textures_uploaded;
    }
    content_table_insert(content_key);
    return content_key;
}

void GsState::write_gs_reg(uint8_t reg, uint64_t val) {
    switch (reg) {
        case 0x00: // PRIM
            prim_reg_ = static_cast<uint32_t>(val & 0x7FFu);
            vqueue_.clear();
            break;
        case 0x01: // RGBAQ
            cur_r_ = static_cast<uint8_t>(val & 0xFFu);
            cur_g_ = static_cast<uint8_t>((val >> 8) & 0xFFu);
            cur_b_ = static_cast<uint8_t>((val >> 16) & 0xFFu);
            cur_a_ = static_cast<uint8_t>((val >> 24) & 0xFFu);
            {
                uint32_t qb = static_cast<uint32_t>(val >> 32);
                std::memcpy(&cur_q_, &qb, 4);
            }
            break;
        case 0x02: // ST
            {
                uint32_t sb = static_cast<uint32_t>(val & 0xFFFFFFFFu);
                uint32_t tb = static_cast<uint32_t>(val >> 32);
                std::memcpy(&cur_s_, &sb, 4);
                std::memcpy(&cur_t_, &tb, 4);
            }
            break;
        case 0x03: // UV (10.4 fixed point)
            cur_u_ = static_cast<float>(val & 0x3FFFu) / 16.0f;
            cur_v_ = static_cast<float>((val >> 16) & 0x3FFFu) / 16.0f;
            break;
        case 0x04: // XYZF2
        case 0x0C: // XYZF3
            kick_vertex(static_cast<int32_t>(val & 0xFFFFu),
                        static_cast<int32_t>((val >> 16) & 0xFFFFu),
                        static_cast<uint32_t>((val >> 32) & 0xFFFFFFu),
                        reg == 0x04);
            break;
        case 0x05: // XYZ2
        case 0x0D: // XYZ3
            kick_vertex(static_cast<int32_t>(val & 0xFFFFu),
                        static_cast<int32_t>((val >> 16) & 0xFFFFu),
                        static_cast<uint32_t>(val >> 32),
                        reg == 0x05);
            break;
        case 0x06: tex0_[0] = val; break;
        case 0x07: tex0_[1] = val; break;
        case 0x08: clamp_[0] = val; break;
        case 0x09: clamp_[1] = val; break;
        case 0x18: // XYOFFSET_1
            ofx_[0] = static_cast<int32_t>(val & 0xFFFFu);
            ofy_[0] = static_cast<int32_t>((val >> 32) & 0xFFFFu);
            break;
        case 0x19: // XYOFFSET_2
            ofx_[1] = static_cast<int32_t>(val & 0xFFFFu);
            ofy_[1] = static_cast<int32_t>((val >> 32) & 0xFFFFu);
            break;
        case 0x1A: // PRMODECONT
            prmodecont_ = (val & 1u) != 0;
            break;
        case 0x1B: // PRMODE
            prmode_reg_ = static_cast<uint32_t>(val & 0x7FFu);
            break;
        case 0x40: scissor_[0] = val; break;
        case 0x41: scissor_[1] = val; break;
        case 0x42: alpha_[0] = val; break;
        case 0x43: alpha_[1] = val; break;
        case 0x47: test_[0] = val; break;
        case 0x48: test_[1] = val; break;
        case 0x4C: frame_[0] = val; break;
        case 0x4D: frame_[1] = val; break;
        case 0x4E: zbuf_[0] = val; break;
        case 0x4F: zbuf_[1] = val; break;
        case 0x50: // BITBLTBUF
            blt_dbp_  = static_cast<uint32_t>((val >> 32) & 0x3FFFull);
            blt_dbw_  = static_cast<uint32_t>((val >> 48) & 0x3Full);
            blt_dpsm_ = static_cast<uint32_t>((val >> 56) & 0x3Full);
            break;
        case 0x51: // TRXPOS
            trx_dsax_ = static_cast<uint32_t>((val >> 32) & 0x7FFull);
            trx_dsay_ = static_cast<uint32_t>((val >> 48) & 0x7FFull);
            break;
        case 0x52: // TRXREG
            trx_rrw_ = static_cast<uint32_t>(val & 0xFFFull);
            trx_rrh_ = static_cast<uint32_t>((val >> 32) & 0xFFFull);
            break;
        case 0x53: // TRXDIR
            {
                uint32_t new_dir = static_cast<uint32_t>(val & 3u);
                bool new_origin_zero = (new_dir == 0 && trx_dsax_ == 0 && trx_dsay_ == 0);
                bool use_pending = new_origin_zero && trx_rrw_ > 0 && trx_rrh_ > 0 &&
                                   (blt_dpsm_ == PSMT8H || blt_dpsm_ == PSMT4HH || blt_dpsm_ == PSMT4HL);
                active_hwreg_slot_ = -1;
                trx_dir_ = new_dir;
                trx_cur_x_ = 0;
                trx_cur_y_ = 0;

                if (use_pending) {
                    uint32_t new_p0 = 0, new_pcnt = 0;
                    calc_vram_page_range(blt_dbp_, blt_dbw_, blt_dpsm_, trx_rrw_, trx_rrh_, new_p0, new_pcnt);
                    int reuse_idx = -1;
                    int oldest_idx = 0;
                    uint32_t oldest_tick = 0xFFFFFFFFu;
                    uint64_t mask = pending_active_mask_;
                    while (mask) {
                        int i = __builtin_ctzll(mask);
                        mask &= mask - 1ull;
                        auto& ps = pending_slots_[i];
                        if (ps.lru_tick < oldest_tick) {
                            oldest_tick = ps.lru_tick;
                            oldest_idx = i;
                        }
                        if (!pending_plane_overlaps(ps.dpsm, blt_dpsm_)) continue;
                        bool same_slot = (ps.dbp == blt_dbp_ && ps.dpsm == blt_dpsm_);
                        bool full_overwrite = same_slot && ps.dbw == blt_dbw_ &&
                                              trx_rrw_ >= ps.w && trx_rrh_ >= ps.h;
                        bool overlaps = same_slot || pages_overlap(ps.page_start, ps.page_count, new_p0, new_pcnt);
                        if (!overlaps) continue;
                        // Discard without flushing if fully overwritten or already drawn (consumed)
                        if (full_overwrite || ps.consumed) {
                            ps.active = false;
                            pending_active_mask_ &= ~(1ull << i);
                            ps.src_ptr = nullptr;
                            ps.src_size = 0;
                            release_slot_buf(ps.buf);
                            if (reuse_idx < 0) reuse_idx = i;
                        } else {
                            flush_pending_slot(i);
                            if (reuse_idx < 0) reuse_idx = i;
                        }
                    }
                    int chosen = reuse_idx;
                    if (chosen < 0) {
                        uint64_t free_mask = ~pending_active_mask_;
                        if (free_mask != 0ull) {
                            chosen = __builtin_ctzll(free_mask);
                        } else {
                            // Table full (64 slots): evict oldest slot (discard if consumed, else flush)
                            if (pending_slots_[oldest_idx].consumed) {
                                pending_slots_[oldest_idx].active = false;
                                pending_active_mask_ &= ~(1ull << oldest_idx);
                                pending_slots_[oldest_idx].src_ptr = nullptr;
                                pending_slots_[oldest_idx].src_size = 0;
                                release_slot_buf(pending_slots_[oldest_idx].buf);
                            } else {
                                flush_pending_slot(oldest_idx);
                            }
                            chosen = oldest_idx;
                        }
                    }
                    auto& dst = pending_slots_[chosen];
                    dst.active = true;
                    pending_active_mask_ |= (1ull << chosen);
                    dst.consumed = false;
                    dst.dbp = blt_dbp_;
                    dst.dbw = blt_dbw_;
                    dst.dpsm = blt_dpsm_;
                    dst.w = trx_rrw_;
                    dst.h = trx_rrh_;
                    dst.bytes = 0;
                    dst.hash1 = 2166136261u;
                    dst.hash2 = 0x9E3779B9u;
                    dst.page_start = new_p0;
                    dst.page_count = new_pcnt;
                    dst.lru_tick = ++pending_lru_clock_;
                    dst.src_ptr = nullptr;
                    dst.src_size = 0;
                    release_slot_buf(dst.buf);
                    active_hwreg_slot_ = chosen;
                    hwreg_origin_zero_ = true;
                } else {
                    if (new_dir == 0 && trx_rrw_ > 0 && trx_rrh_ > 0) {
                        uint32_t new_p0 = 0, new_pcnt = 0;
                        calc_vram_page_range(blt_dbp_, blt_dbw_, blt_dpsm_,
                                             trx_dsax_ + trx_rrw_, trx_dsay_ + trx_rrh_,
                                             new_p0, new_pcnt);
                        uint64_t mask = pending_active_mask_;
                        while (mask) {
                            int i = __builtin_ctzll(mask);
                            mask &= mask - 1ull;
                            auto& ps = pending_slots_[i];
                            if (pending_plane_overlaps(ps.dpsm, blt_dpsm_) &&
                                pages_overlap(ps.page_start, ps.page_count, new_p0, new_pcnt)) {
                                if (ps.consumed && new_origin_zero) {
                                    ps.active = false;
                                    pending_active_mask_ &= ~(1ull << i);
                                    ps.src_ptr = nullptr;
                                    ps.src_size = 0;
                                    release_slot_buf(ps.buf);
                                } else {
                                    flush_pending_slot(i);
                                }
                            }
                        }
                    }
                    hwreg_hash1_ = 2166136261u;
                    hwreg_hash2_ = 0x9E3779B9u;
                    hwreg_bytes_ = 0;
                    hwreg_dbp_   = blt_dbp_;
                    hwreg_dbw_   = blt_dbw_;
                    hwreg_dpsm_  = blt_dpsm_;
                    hwreg_w_     = trx_rrw_;
                    hwreg_h_     = trx_rrh_;
                    hwreg_origin_zero_ = new_origin_zero;
                }
            }
            break;
        case 0x54: // HWREG
            write_hwreg_data(reinterpret_cast<const uint8_t*>(&val), 8);
            break;
        default:
            break;
    }
}

void GsState::write_packed_reg(uint8_t reg, uint64_t lo, uint64_t hi) {
    switch (reg) {
        case 0x00: // PRIM
            write_gs_reg(0x00, lo);
            break;
        case 0x01: // RGBAQ (packed: R in [7:0], G in [39:32], B in [71:64], A in [103:96], Q unchanged)
            cur_r_ = static_cast<uint8_t>(lo & 0xFFu);
            cur_g_ = static_cast<uint8_t>((lo >> 32) & 0xFFu);
            cur_b_ = static_cast<uint8_t>(hi & 0xFFu);
            cur_a_ = static_cast<uint8_t>((hi >> 32) & 0xFFu);
            break;
        case 0x02: // ST (lo=S|T, hi[31:0]=Q)
            {
                uint32_t sb = static_cast<uint32_t>(lo & 0xFFFFFFFFu);
                uint32_t tb = static_cast<uint32_t>(lo >> 32);
                uint32_t qb = static_cast<uint32_t>(hi & 0xFFFFFFFFu);
                std::memcpy(&cur_s_, &sb, 4);
                std::memcpy(&cur_t_, &tb, 4);
                std::memcpy(&cur_q_, &qb, 4);
            }
            break;
        case 0x03: // UV (packed: U in [13:0], V in [45:32])
            cur_u_ = static_cast<float>(lo & 0x3FFFu) / 16.0f;
            cur_v_ = static_cast<float>((lo >> 32) & 0x3FFFu) / 16.0f;
            break;
        case 0x04: // XYZF2 (packed)
        case 0x0C: // XYZF3
            {
                int32_t x16 = static_cast<int32_t>(lo & 0xFFFFu);
                int32_t y16 = static_cast<int32_t>((lo >> 32) & 0xFFFFu);
                uint32_t z  = static_cast<uint32_t>((hi >> 4) & 0xFFFFFFu);
                bool adc    = ((hi >> 47) & 1u) != 0;
                kick_vertex(x16, y16, z, (reg == 0x04) && !adc);
            }
            break;
        case 0x05: // XYZ2 (packed)
        case 0x0D: // XYZ3
            {
                int32_t x16 = static_cast<int32_t>(lo & 0xFFFFu);
                int32_t y16 = static_cast<int32_t>((lo >> 32) & 0xFFFFu);
                uint32_t z  = static_cast<uint32_t>(hi & 0xFFFFFFFFu);
                bool adc    = ((hi >> 47) & 1u) != 0;
                kick_vertex(x16, y16, z, (reg == 0x05) && !adc);
            }
            break;
        case 0x06: write_gs_reg(0x06, lo); break;
        case 0x07: write_gs_reg(0x07, lo); break;
        case 0x08: write_gs_reg(0x08, lo); break;
        case 0x09: write_gs_reg(0x09, lo); break;
        case 0x0E: // A+D
            write_gs_reg(static_cast<uint8_t>(hi & 0xFFu), lo);
            break;
        case 0x0F: // NOP
            break;
        default:
            write_gs_reg(reg, lo);
            break;
    }
}

void GsState::kick_vertex(int32_t x16, int32_t y16, uint32_t z, bool draw_kick) {
    uint32_t attr = prmodecont_ ? prim_reg_ : ((prim_reg_ & 7u) | (prmode_reg_ & ~7u));
    int ctxt = (attr & (1u << 9)) ? 1 : 0;
    bool fst = (attr & (1u << 8)) != 0; // 1 = UV, 0 = STQ

    GsVertex v{};
    v.x = static_cast<float>(x16 - ofx_[ctxt]) / 16.0f;
    v.y = static_cast<float>(y16 - ofy_[ctxt]) / 16.0f;
    v.z = static_cast<float>(z) / 16777215.0f;
    if (fst) {
        v.u = cur_u_;
        v.v = cur_v_;
        v.q = 1.0f;
    } else {
        float q = (cur_q_ != 0.0f) ? cur_q_ : 1.0f;
        v.u = cur_s_ / q;
        v.v = cur_t_ / q;
        v.q = q;
    }
    v.r = cur_r_;
    v.g = cur_g_;
    v.b = cur_b_;
    v.a = cur_a_;

    uint32_t prim_type = attr & 7u;
    vqueue_.push_back(v);

    if (!draw_kick) {
        // Keep sliding window for strips/fans even on no-kick (ADC)
        if ((prim_type == 4 || prim_type == 5) && vqueue_.size() > 3) {
            vqueue_.erase(vqueue_.begin());
        } else if (prim_type == 3 && vqueue_.size() >= 3) {
            vqueue_.clear();
        } else if (prim_type == 6 && vqueue_.size() >= 2) {
            vqueue_.clear();
        }
        return;
    }

    flush_primitive();
}

void GsState::flush_primitive() {
    uint32_t attr = prmodecont_ ? prim_reg_ : ((prim_reg_ & 7u) | (prmode_reg_ & ~7u));
    uint32_t prim_type = attr & 7u;
    bool tme = (attr & (1u << 4)) != 0;
    bool abe = (attr & (1u << 6)) != 0;
    bool fst = (attr & (1u << 8)) != 0;
    int ctxt = (attr & (1u << 9)) ? 1 : 0;

    GsVertex tri[6];
    size_t n_verts = 0;

    if (prim_type == 0) { // POINT (used by H3D for Render-to-CLUT in VRAM!)
        if (vqueue_.empty()) return;
        GsVertex v = vqueue_.back();
        vqueue_.clear();
        uint32_t fbp  = static_cast<uint32_t>(frame_[ctxt] & 0x1FFu);
        uint32_t fbw  = static_cast<uint32_t>((frame_[ctxt] >> 16) & 0x3Fu);
        uint32_t fpsm = static_cast<uint32_t>((frame_[ctxt] >> 24) & 0x3Fu);
        int px = static_cast<int>(std::floor(v.x));
        int py = static_cast<int>(std::floor(v.y));
        if (px >= 0 && py >= 0 && px < 2048 && py < 2048) {
            uint32_t raw = static_cast<uint32_t>(v.r) |
                           (static_cast<uint32_t>(v.g) << 8) |
                           (static_cast<uint32_t>(v.b) << 16) |
                           (static_cast<uint32_t>(v.a) << 24);
            write_vram_pixel(fbp * 32u, fbw, fpsm, static_cast<uint32_t>(px), static_cast<uint32_t>(py), raw);
        }
        return;
    } else if (prim_type == 6) { // SPRITE (2 vertices -> 2 triangles)
        if (vqueue_.size() < 2) return;
        GsVertex v0 = vqueue_[0];
        GsVertex v1 = vqueue_[1];
        vqueue_.clear();
        // PS2 SPRITE uses v1's color & Z for flat shading
        GsVertex tl = v0, tr = v1, bl = v0, br = v1;
        tl.r = tr.r = bl.r = br.r = v1.r;
        tl.g = tr.g = bl.g = br.g = v1.g;
        tl.b = tr.b = bl.b = br.b = v1.b;
        tl.a = tr.a = bl.a = br.a = v1.a;
        tl.z = tr.z = bl.z = br.z = v1.z;
        tr.x = v1.x; tr.y = v0.y; tr.u = v1.u; tr.v = v0.v;
        bl.x = v0.x; bl.y = v1.y; bl.u = v0.u; bl.v = v1.v;
        tri[0] = tl; tri[1] = tr; tri[2] = br;
        tri[3] = tl; tri[4] = br; tri[5] = bl;
        n_verts = 6;
    } else if (prim_type == 3) { // TRIANGLE
        if (vqueue_.size() < 3) return;
        tri[0] = vqueue_[0]; tri[1] = vqueue_[1]; tri[2] = vqueue_[2];
        vqueue_.clear();
        n_verts = 3;
    } else if (prim_type == 4) { // TRIANGLE_STRIP
        if (vqueue_.size() < 3) return;
        size_t n = vqueue_.size();
        tri[0] = vqueue_[n - 3]; tri[1] = vqueue_[n - 2]; tri[2] = vqueue_[n - 1];
        if (vqueue_.size() > 3) vqueue_.erase(vqueue_.begin());
        n_verts = 3;
    } else if (prim_type == 5) { // TRIANGLE_FAN
        if (vqueue_.size() < 3) return;
        size_t n = vqueue_.size();
        tri[0] = vqueue_[0]; tri[1] = vqueue_[n - 2]; tri[2] = vqueue_[n - 1];
        if (vqueue_.size() > 3) vqueue_.erase(vqueue_.begin() + 1);
        n_verts = 3;
    } else {
        if (vqueue_.size() > 4) vqueue_.clear();
        return;
    }

    if (!renderer_ || n_verts == 0 || skip_draw_) return;

    uint32_t fbp = static_cast<uint32_t>(frame_[ctxt] & 0x1FFu);
    uint32_t tbp = static_cast<uint32_t>(tex0_[ctxt] & 0x3FFFu);
    // Skip display-copy pass (copying framebuffer tbp=0x0 into fbp=0x15E)
    if (fbp == 0x15Eu && tme && tbp == 0u) {
        return;
    }

    GsAlphaTestState at{};
    sync_renderer_state(ctxt, abe, at);

    // Upload texture & normalize UV if FST=1
    uint64_t tex_key = 0;
    bool modulate = true;
    if (tme) {
        int tw = 1, th = 1;
        tex_key = ensure_texture_uploaded(ctxt, tw, th);
        uint32_t tfx = static_cast<uint32_t>((tex0_[ctxt] >> 35) & 3u);
        modulate = (tfx == 0); // 0=MODULATE, 1=DECAL
        if (fst) {
            float inv_w = 1.0f / static_cast<float>(tw);
            float inv_h = 1.0f / static_cast<float>(th);
            for (size_t i = 0; i < n_verts; ++i) {
                tri[i].u *= inv_w;
                tri[i].v *= inv_h;
            }
        }
    }

    expand_battle_fullscreen_quad(tri, n_verts, tme, widescreen_virt_w_);
    renderer_->draw_triangles(tri, n_verts, tex_key, tme, modulate);
    ++stats_.draw_calls;
    stats_.triangles_drawn += n_verts / 3;
    if (!tme) {
        ++stats_.draws_untex;
    } else if (!at.enabled || at.atst == 1) {
        ++stats_.draws_noatest_tex;
    } else if (at.atst == 6) {
        ++stats_.draws_atest_gt;
    } else {
        ++stats_.draws_atest_other;
    }
}

void GsState::process_gif_packet(const uint8_t* data, size_t byte_len, bool stop_on_eop,
                                 bool caller_owns_buffer) {
    if (!data || byte_len < 16) return;
    ++stats_.gif_packets;

    size_t pos = 0;
    // Continue any pending GIF IMAGE transfer split across multiple VIF DIRECT / DMA kicks
    if (!stop_on_eop && gif_img_rem_bytes_ > 0) {
        size_t take = std::min(gif_img_rem_bytes_, byte_len);
        write_hwreg_data(data, take);
        pos += take;
        gif_img_rem_bytes_ -= take;
    }

    while (pos + 16 <= byte_len) {
        uint64_t tag_lo = 0, tag_hi = 0;
        std::memcpy(&tag_lo, data + pos, 8);
        std::memcpy(&tag_hi, data + pos + 8, 8);
        pos += 16;

        uint32_t nloop = static_cast<uint32_t>(tag_lo & 0x7FFFull);
        bool     eop   = ((tag_lo >> 15) & 1u) != 0;
        bool     pre   = ((tag_lo >> 46) & 1u) != 0;
        uint32_t prim  = static_cast<uint32_t>((tag_lo >> 47) & 0x7FFu);
        uint32_t flg   = static_cast<uint32_t>((tag_lo >> 58) & 3u);
        uint32_t nreg  = static_cast<uint32_t>((tag_lo >> 60) & 0xFu);
        if (nreg == 0) nreg = 16;

        if (pre && flg != 2 && flg != 3) {
            write_gs_reg(0x00, prim);
        }

        if (nloop == 0) {
            if (eop && stop_on_eop) break;
            continue;
        }

        if (flg == 0) { // PACKED
            uint32_t attr = prmodecont_ ? prim_reg_ : ((prim_reg_ & 7u) | (prmode_reg_ & ~7u));
            uint32_t prim_type = attr & 7u;
            if (prim_type == 0u && nreg == 2u &&
                ((tag_hi & 0xFFull) == 0x51ull || (tag_hi & 0xFFull) == 0x41ull) &&
                pos + static_cast<size_t>(nloop) * 32u <= byte_len) {
                // Fast batched POINT path (RGBAQ + XYZ2/XYZF2): used by H3D Render-to-CLUT
                vqueue_.clear();
                int ctxt = (attr & (1u << 9)) ? 1 : 0;
                uint32_t fbp  = static_cast<uint32_t>(frame_[ctxt] & 0x1FFu);
                uint32_t fbw  = static_cast<uint32_t>((frame_[ctxt] >> 16) & 0x3Fu);
                uint32_t fpsm = static_cast<uint32_t>((frame_[ctxt] >> 24) & 0x3Fu);
                int32_t ofx = ofx_[ctxt];
                int32_t ofy = ofy_[ctxt];
                constexpr uint32_t kMask = static_cast<uint32_t>(VRAM_SIZE - 1u);
                uint32_t base_byte = ((fbp * 32u) << 8) & kMask;
                uint32_t bw_eff = fbw ? fbw : 1u;
                uint32_t clk = vram_clock_ + 1u;
                bool any_dirty = false;
                uint8_t* vram_p = vram_.data();

                for (uint32_t l = 0; l < nloop; ++l) {
                    uint64_t lo0, hi0, lo1, hi1;
                    std::memcpy(&lo0, data + pos + 0, 8);
                    std::memcpy(&hi0, data + pos + 8, 8);
                    std::memcpy(&lo1, data + pos + 16, 8);
                    std::memcpy(&hi1, data + pos + 24, 8);
                    pos += 32;

                    cur_r_ = static_cast<uint8_t>(lo0 & 0xFFu);
                    cur_g_ = static_cast<uint8_t>((lo0 >> 32) & 0xFFu);
                    cur_b_ = static_cast<uint8_t>(hi0 & 0xFFu);
                    cur_a_ = static_cast<uint8_t>((hi0 >> 32) & 0xFFu);

                    bool adc = ((hi1 >> 47) & 1u) != 0;
                    if (adc) continue;

                    int32_t x16 = static_cast<int32_t>(lo1 & 0xFFFFu);
                    int32_t y16 = static_cast<int32_t>((lo1 >> 32) & 0xFFFFu);
                    int32_t dx = x16 - ofx;
                    int32_t dy = y16 - ofy;
                    int px = (dx >= 0) ? (dx >> 4) : -((-dx + 15) >> 4);
                    int py = (dy >= 0) ? (dy >> 4) : -((-dy + 15) >> 4);
                    if (px >= 0 && py >= 0 && px < 2048 && py < 2048) {
                        uint32_t raw = static_cast<uint32_t>(cur_r_) |
                                       (static_cast<uint32_t>(cur_g_) << 8) |
                                       (static_cast<uint32_t>(cur_b_) << 16) |
                                       (static_cast<uint32_t>(cur_a_) << 24);
                        if (fpsm == PSMCT32 || fpsm == PSMCT24) {
                            uint32_t page = (static_cast<uint32_t>(py) >> 5) * bw_eff + (static_cast<uint32_t>(px) >> 6);
                            uint32_t local = ((static_cast<uint32_t>(py) & 31u) << 6) | (static_cast<uint32_t>(px) & 63u);
                            uint32_t off = (base_byte + (page << 13) + (local << 2)) & kMask;
                            uint32_t prev = 0;
                            std::memcpy(&prev, vram_p + off, 4);
                            if (prev != raw) {
                                std::memcpy(vram_p + off, &raw, 4);
                                page_gen_lo_[off >> 13] = clk;
                                page_gen_hi_[off >> 13] = clk;
                                any_dirty = true;
                            }
                        } else {
                            write_vram_pixel(fbp * 32u, fbw, fpsm, static_cast<uint32_t>(px), static_cast<uint32_t>(py), raw);
                        }
                    }
                }
                if (any_dirty) vram_clock_ = clk;
            } else {
                for (uint32_t l = 0; l < nloop; ++l) {
                    for (uint32_t r = 0; r < nreg; ++r) {
                        if (pos + 16 > byte_len) return;
                        uint64_t lo = 0, hi = 0;
                        std::memcpy(&lo, data + pos, 8);
                        std::memcpy(&hi, data + pos + 8, 8);
                        pos += 16;
                        uint8_t reg_id = static_cast<uint8_t>((tag_hi >> (r * 4)) & 0xFu);
                        write_packed_reg(reg_id, lo, hi);
                    }
                }
            }
        } else if (flg == 1) { // REGLIST
            size_t total_regs = static_cast<size_t>(nloop) * static_cast<size_t>(nreg);
            for (size_t i = 0; i < total_regs; ++i) {
                if (pos + 8 > byte_len) return;
                uint64_t val = 0;
                std::memcpy(&val, data + pos, 8);
                pos += 8;
                uint8_t reg_id = static_cast<uint8_t>((tag_hi >> ((i % nreg) * 4)) & 0xFu);
                if (reg_id != 0x0Fu) {
                    write_gs_reg(reg_id, val);
                }
            }
            // Align back to 16-byte quadword boundary
            if (total_regs & 1u) pos += 8;
        } else { // IMAGE (flg == 2 or 3)
            size_t img_bytes = static_cast<size_t>(nloop) * 16u;
            size_t avail = (pos < byte_len) ? (byte_len - pos) : 0;
            size_t take = std::min(img_bytes, avail);
            if (take > 0) {
                write_hwreg_data(data + pos, take);
            }
            pos += take;
            gif_img_rem_bytes_ = img_bytes - take;
        }

        if (eop && stop_on_eop) break;
    }
    if (!caller_owns_buffer) {
        materialize_pending_hwreg();
    }
}

bool GsState::write_clut_points_from_vu1(uint64_t gif_tag_lo, uint64_t gif_tag_hi,
                                         float base_x, float base_y,
                                         int cols, int rows,
                                         const uint8_t* rgba_qwords) {
    if (!rgba_qwords || cols <= 0 || rows <= 0) return false;
    if ((gif_tag_lo >> 46) & 1ull) {
        write_gs_reg(0x00, (gif_tag_lo >> 47) & 0x7FFull);
    }
    uint32_t flg  = static_cast<uint32_t>((gif_tag_lo >> 58) & 3u);
    uint32_t nreg = static_cast<uint32_t>((gif_tag_lo >> 60) & 0xFu);
    if (nreg == 0) nreg = 16;

    uint32_t attr = prmodecont_ ? prim_reg_ : ((prim_reg_ & 7u) | (prmode_reg_ & ~7u));
    uint32_t prim_type = attr & 7u;
    int ctxt = (attr & (1u << 9)) ? 1 : 0;
    uint32_t fbp  = static_cast<uint32_t>(frame_[ctxt] & 0x1FFu);
    uint32_t fbw  = static_cast<uint32_t>((frame_[ctxt] >> 16) & 0x3Fu);
    uint32_t fpsm = static_cast<uint32_t>((frame_[ctxt] >> 24) & 0x3Fu);

    uint64_t reg_pair = gif_tag_hi & 0xFFull;
    if (flg != 0u || nreg != 2u || (reg_pair != 0x51ull && reg_pair != 0x41ull) ||
        prim_type != 0u || (fpsm != PSMCT32 && fpsm != PSMCT24)) {
        return false;
    }

    ++stats_.gif_packets;

    constexpr uint32_t kMask = static_cast<uint32_t>(VRAM_SIZE - 1u);
    uint32_t base_byte = ((fbp * 32u) << 8) & kMask;
    uint32_t bw_eff = fbw ? fbw : 1u;
    int32_t ofx = ofx_[ctxt];
    int32_t ofy = ofy_[ctxt];
    uint32_t clk = vram_clock_ + 1u;
    bool any_dirty = false;
    uint8_t* vram_p = vram_.data();
    const uint32_t* p32 = reinterpret_cast<const uint32_t*>(rgba_qwords);
    int32_t dx0 = static_cast<int32_t>(base_x * 16.0f) - ofx;
    int32_t dy0 = static_cast<int32_t>(base_y * 16.0f) - ofy;
    int px0 = (dx0 >= 0) ? (dx0 >> 4) : -((-dx0 + 15) >> 4);
    int py0 = (dy0 >= 0) ? (dy0 >> 4) : -((-dy0 + 15) >> 4);

    // Fast path when the entire CLUT row sits within a single 64-px VRAM page column (100% of H3D CLUTs)
    bool single_page_row = (px0 >= 0 && px0 + cols <= 2048 && ((px0 >> 6) == ((px0 + cols - 1) >> 6)));
    if (single_page_row) {
        uint32_t px_col_page = static_cast<uint32_t>(px0) >> 6;
        uint32_t px_local    = static_cast<uint32_t>(px0) & 63u;
        for (int y = 0; y < rows; ++y) {
            int py = py0 + y;
            if (py < 0 || py >= 2048) {
                p32 += static_cast<size_t>(cols) * 4u;
                continue;
            }
            uint32_t page = (static_cast<uint32_t>(py) >> 5) * bw_eff + px_col_page;
            uint32_t local = ((static_cast<uint32_t>(py) & 31u) << 6) | px_local;
            uint32_t off = (base_byte + (page << 13) + (local << 2)) & kMask;
            uint32_t* dst = reinterpret_cast<uint32_t*>(vram_p + off);
            bool row_dirty = false;
            int x = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
            const uint32x4_t mask_ff = vdupq_n_u32(0xFFu);
            uint32x4_t acc_diff = vdupq_n_u32(0u);
            for (; x + 4 <= cols; x += 4, p32 += 16) {
                uint32x4x4_t q = vld4q_u32(p32);
                uint32x4_t packed = vorrq_u32(
                    vorrq_u32(vandq_u32(q.val[0], mask_ff),
                              vshlq_n_u32(vandq_u32(q.val[1], mask_ff), 8)),
                    vorrq_u32(vshlq_n_u32(vandq_u32(q.val[2], mask_ff), 16),
                              vshlq_n_u32(vandq_u32(q.val[3], mask_ff), 24)));
                uint32x4_t cur = vld1q_u32(dst + x);
                uint32x4_t diff = veorq_u32(cur, packed);
                acc_diff = vorrq_u32(acc_diff, diff);
                vst1q_u32(dst + x, packed);
            }
            uint64x2_t d64 = vreinterpretq_u64_u32(acc_diff);
            if ((vgetq_lane_u64(d64, 0) | vgetq_lane_u64(d64, 1)) != 0ull) {
                row_dirty = true;
            }
#endif
            for (; x < cols; ++x, p32 += 4) {
                uint32_t raw = (p32[0] & 0xFFu) |
                               ((p32[1] & 0xFFu) << 8) |
                               ((p32[2] & 0xFFu) << 16) |
                               ((p32[3] & 0xFFu) << 24);
                if (dst[x] != raw) {
                    dst[x] = raw;
                    row_dirty = true;
                }
            }
            if (row_dirty) {
                uint32_t pg_idx = off >> 13;
                page_gen_lo_[pg_idx] = clk;
                page_gen_hi_[pg_idx] = clk;
                any_dirty = true;
            }
        }
        const uint32_t* last = p32 - 4;
        cur_r_ = static_cast<uint8_t>(last[0] & 0xFFu);
        cur_g_ = static_cast<uint8_t>(last[1] & 0xFFu);
        cur_b_ = static_cast<uint8_t>(last[2] & 0xFFu);
        cur_a_ = static_cast<uint8_t>(last[3] & 0xFFu);
    } else {
        for (int y = 0; y < rows; ++y) {
            int py = py0 + y;
            if (py < 0 || py >= 2048) {
                p32 += static_cast<size_t>(cols) * 4u;
                continue;
            }
            uint32_t py_base = (static_cast<uint32_t>(py) >> 5) * bw_eff;
            uint32_t ly = (static_cast<uint32_t>(py) & 31u) << 6;
            for (int x = 0; x < cols; ++x, p32 += 4) {
                int px = px0 + x;
                if (px < 0 || px >= 2048) continue;
                uint32_t raw = (p32[0] & 0xFFu) |
                               ((p32[1] & 0xFFu) << 8) |
                               ((p32[2] & 0xFFu) << 16) |
                               ((p32[3] & 0xFFu) << 24);
                uint32_t page = py_base + (static_cast<uint32_t>(px) >> 6);
                uint32_t local = ly | (static_cast<uint32_t>(px) & 63u);
                uint32_t off = (base_byte + (page << 13) + (local << 2)) & kMask;
                uint32_t* dst = reinterpret_cast<uint32_t*>(vram_p + off);
                if (*dst != raw) {
                    *dst = raw;
                    page_gen_lo_[off >> 13] = clk;
                    page_gen_hi_[off >> 13] = clk;
                    any_dirty = true;
                }
            }
        }
    }
    if (any_dirty) vram_clock_ = clk;
    return true;
}

bool GsState::submit_vu1_2d_strip(uint64_t gif_tag_lo, uint64_t gif_tag_hi,
                                  float off_x, float off_y,
                                  uint32_t n_verts, bool has_uv,
                                  const uint8_t* vu1_mem, uint32_t in_q) {
    if (skip_draw_) return true;
    if (!renderer_ || !vu1_mem || n_verts < 2u || n_verts > 64u) return false;
    uint32_t flg  = static_cast<uint32_t>((gif_tag_lo >> 58) & 3u);
    uint32_t nreg = static_cast<uint32_t>((gif_tag_lo >> 60) & 0xFu);
    if (nreg == 0) nreg = 16;
    if (flg != 0u) return false;

    bool is_xyzf = false;
    if (has_uv) {
        if (nreg != 3u) return false;
        uint64_t regs = gif_tag_hi & 0xFFFull;
        if (regs == 0x531ull) is_xyzf = false;
        else if (regs == 0x431ull) is_xyzf = true;
        else return false;
    } else {
        if (nreg != 2u) return false;
        uint64_t regs = gif_tag_hi & 0xFFull;
        if (regs == 0x51ull) is_xyzf = false;
        else if (regs == 0x41ull) is_xyzf = true;
        else return false;
    }

    if ((gif_tag_lo >> 46) & 1ull) {
        prim_reg_ = static_cast<uint32_t>((gif_tag_lo >> 47) & 0x7FFull);
    }
    uint32_t attr = prmodecont_ ? prim_reg_ : ((prim_reg_ & 7u) | (prmode_reg_ & ~7u));
    uint32_t prim_type = attr & 7u;
    if (prim_type != 4u && prim_type != 3u && prim_type != 6u) return false;

    bool tme = (attr & (1u << 4)) != 0;
    bool abe = (attr & (1u << 6)) != 0;
    bool fst = (attr & (1u << 8)) != 0;
    int ctxt = (attr & (1u << 9)) ? 1 : 0;

    ++stats_.gif_packets;

    uint32_t fbp = static_cast<uint32_t>(frame_[ctxt] & 0x1FFu);
    uint32_t tbp = static_cast<uint32_t>(tex0_[ctxt] & 0x3FFFu);
    if (fbp == 0x15Eu && tme && tbp == 0u) {
        return true;
    }

    // Set GS render states once for the entire strip/sprite batch (cached)
    GsAlphaTestState at{};
    sync_renderer_state(ctxt, abe, at);

    uint64_t tex_key = 0;
    bool modulate = true;
    int tex_w = 1, tex_h = 1;
    float inv_w = 1.0f, inv_h = 1.0f;
    if (tme) {
        tex_key = ensure_texture_uploaded(ctxt, tex_w, tex_h);
        uint32_t tfx = static_cast<uint32_t>((tex0_[ctxt] >> 35) & 3u);
        modulate = (tfx == 0);
        if (fst) {
            inv_w = 1.0f / static_cast<float>(tex_w);
            inv_h = 1.0f / static_cast<float>(tex_h);
        }
    }

    const int32_t ofx = ofx_[ctxt];
    const int32_t ofy = ofy_[ctxt];
    constexpr float kInv16 = 1.0f / 16.0f;
    constexpr float kInvZ  = 1.0f / 16777215.0f;
    const float u_scale = (tme && fst) ? (kInv16 * inv_w) : kInv16;
    const float v_scale = (tme && fst) ? (kInv16 * inv_h) : kInv16;

    // Ultra-fast dedicated path for 4-vertex TRIANGLE_STRIP quads (~99% of battle sprites/effects).
    // Avoids large 64-vertex/192-vertex stack arrays and secondary copy loops.
    if (__builtin_expect(n_verts == 4u && prim_type == 4u, 1)) {
        GsVertex qv[4];
        bool k2 = true, k3 = true;
        for (uint32_t v = 0; v < 4u; ++v) {
            const float* pos = reinterpret_cast<const float*>(vu1_mem + in_q * 16u);
            in_q = (in_q + 1u) & 0x3FFu;

            const int32_t x16 = static_cast<int32_t>((pos[0] + off_x) * 16.0f) & 0xFFFF;
            const int32_t y16 = static_cast<int32_t>((pos[1] + off_y) * 16.0f) & 0xFFFF;
            const float pz = pos[2];
            float gz;
            if (__builtin_expect(pz < 128.0f, 1)) {
                uint32_t z_raw = static_cast<uint32_t>(static_cast<int32_t>(pz * 16.0f));
                uint32_t z_val = is_xyzf ? ((z_raw >> 4) & 0xFFFFFFu) : z_raw;
                gz = static_cast<float>(z_val) * kInvZ;
            } else {
                gz = (pz >= 384.0f) ? -2.0f : -1.0f;
            }
            if (v >= 2u && pos[3] != 0.0f) {
                bool k = ((static_cast<uint32_t>(static_cast<int32_t>(pos[3] * 16.0f)) & 0x8000u) == 0u);
                if (v == 2u) k2 = k; else k3 = k;
            }

            float u_val = cur_u_;
            float v_val = cur_v_;
            if (has_uv) {
                const float* uv = reinterpret_cast<const float*>(vu1_mem + in_q * 16u);
                in_q = (in_q + 1u) & 0x3FFu;
                u_val = static_cast<float>(static_cast<uint32_t>(static_cast<int32_t>(uv[0] * 16.0f)) & 0x3FFFu) * u_scale;
                v_val = static_cast<float>(static_cast<uint32_t>(static_cast<int32_t>(uv[1] * 16.0f)) & 0x3FFFu) * v_scale;
            } else if (tme && fst) {
                u_val *= inv_w;
                v_val *= inv_h;
            }

            const uint32_t* col = reinterpret_cast<const uint32_t*>(vu1_mem + in_q * 16u);
            in_q = (in_q + 1u) & 0x3FFu;

            GsVertex& gv = qv[v];
            gv.x = static_cast<float>(x16 - ofx) * kInv16;
            gv.y = static_cast<float>(y16 - ofy) * kInv16;
            gv.z = gz;
            gv.u = u_val;
            gv.v = v_val;
            gv.q = 1.0f;
            gv.r = static_cast<uint8_t>(col[0] & 0xFFu);
            gv.g = static_cast<uint8_t>(col[1] & 0xFFu);
            gv.b = static_cast<uint8_t>(col[2] & 0xFFu);
            gv.a = static_cast<uint8_t>(col[3] & 0xFFu);
        }

        GsVertex out_tris[6];
        size_t out_n = 0;
        size_t n_draws_equiv = 0;
        if (k2) {
            out_tris[0] = qv[0]; out_tris[1] = qv[1]; out_tris[2] = qv[2];
            out_n = 3;
            n_draws_equiv = 1;
        }
        if (k3) {
            out_tris[out_n + 0] = qv[1]; out_tris[out_n + 1] = qv[2]; out_tris[out_n + 2] = qv[3];
            out_n += 3;
            ++n_draws_equiv;
        }
        if (out_n > 0) {
            if (__builtin_expect(tme && fst && out_tris[0].z < -0.5f && out_tris[0].z > -1.5f, 0)) {
                clamp_stand_fractional_uvs(out_tris, out_n, tex_w, tex_h);
            }
            if (__builtin_expect(!tme, 0)) {
                expand_battle_fullscreen_quad(out_tris, out_n, tme, widescreen_virt_w_);
            }
            renderer_->draw_triangles(out_tris, out_n, tex_key, tme, modulate);
            stats_.draw_calls += n_draws_equiv;
            stats_.triangles_drawn += out_n / 3;
            if (!tme) {
                stats_.draws_untex += n_draws_equiv;
            } else if (!at.enabled || at.atst == 1) {
                stats_.draws_noatest_tex += n_draws_equiv;
            } else if (at.atst == 6) {
                stats_.draws_atest_gt += n_draws_equiv;
            } else {
                stats_.draws_atest_other += n_draws_equiv;
            }
        }
        return true;
    }

    GsVertex verts[64];
    bool     kick[64];
    for (uint32_t v = 0; v < n_verts; ++v) {
        const float* pos = reinterpret_cast<const float*>(vu1_mem + in_q * 16u);
        in_q = (in_q + 1u) & 0x3FFu;

        int32_t x16 = static_cast<int32_t>((pos[0] + off_x) * 16.0f) & 0xFFFF;
        int32_t y16 = static_cast<int32_t>((pos[1] + off_y) * 16.0f) & 0xFFFF;
        const bool is_battle_bg_tag = (pos[2] >= 384.0f);
        const bool is_stand_tag = (!is_battle_bg_tag && pos[2] >= 128.0f);
        const float z_untagged = is_battle_bg_tag ? (pos[2] - 512.0f)
                               : (is_stand_tag ? (pos[2] - 256.0f) : pos[2]);
        uint32_t z_raw = static_cast<uint32_t>(static_cast<int32_t>(z_untagged * 16.0f));
        uint32_t z_val = is_xyzf ? ((z_raw >> 4) & 0xFFFFFFu) : z_raw;
        uint32_t adc_raw = static_cast<uint32_t>(static_cast<int32_t>(pos[3] * 16.0f));
        kick[v] = ((adc_raw & 0x8000u) == 0);

        float u_val = cur_u_;
        float v_val = cur_v_;
        if (has_uv) {
            const float* uv = reinterpret_cast<const float*>(vu1_mem + in_q * 16u);
            in_q = (in_q + 1u) & 0x3FFu;
            u_val = static_cast<float>(static_cast<uint32_t>(static_cast<int32_t>(uv[0] * 16.0f)) & 0x3FFFu) * u_scale;
            v_val = static_cast<float>(static_cast<uint32_t>(static_cast<int32_t>(uv[1] * 16.0f)) & 0x3FFFu) * v_scale;
        } else if (tme && fst) {
            u_val *= inv_w;
            v_val *= inv_h;
        }

        const uint32_t* col = reinterpret_cast<const uint32_t*>(vu1_mem + in_q * 16u);
        in_q = (in_q + 1u) & 0x3FFu;

        GsVertex& gv = verts[v];
        gv.x = static_cast<float>(x16 - ofx) * kInv16;
        gv.y = static_cast<float>(y16 - ofy) * kInv16;
        gv.z = is_battle_bg_tag ? -2.0f : (is_stand_tag ? -1.0f : (static_cast<float>(z_val) * kInvZ));
        gv.u = u_val;
        gv.v = v_val;
        gv.q = 1.0f;
        gv.r = static_cast<uint8_t>(col[0] & 0xFFu);
        gv.g = static_cast<uint8_t>(col[1] & 0xFFu);
        gv.b = static_cast<uint8_t>(col[2] & 0xFFu);
        gv.a = static_cast<uint8_t>(col[3] & 0xFFu);
    }

    GsVertex out_tris[192];
    size_t out_n = 0;
    size_t n_draws_equiv = 0;

    if (prim_type == 4u) { // TRIANGLE_STRIP
        for (uint32_t v = 2; v < n_verts; ++v) {
            if (!kick[v]) continue;
            out_tris[out_n + 0] = verts[v - 2];
            out_tris[out_n + 1] = verts[v - 1];
            out_tris[out_n + 2] = verts[v];
            out_n += 3;
            ++n_draws_equiv;
        }
    } else if (prim_type == 3u) { // TRIANGLE
        for (uint32_t v = 2; v < n_verts; v += 3) {
            if (!kick[v]) continue;
            out_tris[out_n + 0] = verts[v - 2];
            out_tris[out_n + 1] = verts[v - 1];
            out_tris[out_n + 2] = verts[v];
            out_n += 3;
            ++n_draws_equiv;
        }
    } else { // SPRITE (prim_type == 6)
        for (uint32_t v = 1; v < n_verts; v += 2) {
            if (!kick[v]) continue;
            const GsVertex& v0 = verts[v - 1];
            const GsVertex& v1 = verts[v];
            GsVertex tl = v0, tr = v1, bl = v0, br = v1;
            tl.r = tr.r = bl.r = br.r = v1.r;
            tl.g = tr.g = bl.g = br.g = v1.g;
            tl.b = tr.b = bl.b = br.b = v1.b;
            tl.a = tr.a = bl.a = br.a = v1.a;
            tl.z = tr.z = bl.z = br.z = v1.z;
            tr.x = v1.x; tr.y = v0.y; tr.u = v1.u; tr.v = v0.v;
            bl.x = v0.x; bl.y = v1.y; bl.u = v0.u; bl.v = v1.v;
            out_tris[out_n + 0] = tl; out_tris[out_n + 1] = tr; out_tris[out_n + 2] = br;
            out_tris[out_n + 3] = tl; out_tris[out_n + 4] = br; out_tris[out_n + 5] = bl;
            out_n += 6;
            ++n_draws_equiv;
        }
    }

    if (out_n > 0) {
        if (tme && fst && out_tris[0].z < -0.5f && out_tris[0].z > -1.5f) {
            clamp_stand_fractional_uvs(out_tris, out_n, tex_w, tex_h);
        }
        expand_battle_fullscreen_quad(out_tris, out_n, tme, widescreen_virt_w_);
        renderer_->draw_triangles(out_tris, out_n, tex_key, tme, modulate);
        stats_.draw_calls += n_draws_equiv;
        stats_.triangles_drawn += out_n / 3;
        if (!tme) {
            stats_.draws_untex += n_draws_equiv;
        } else if (!at.enabled || at.atst == 1) {
            stats_.draws_noatest_tex += n_draws_equiv;
        } else if (at.atst == 6) {
            stats_.draws_atest_gt += n_draws_equiv;
        } else {
            stats_.draws_atest_other += n_draws_equiv;
        }
    }
    return true;
}

bool GsState::submit_vu1_sprite(uint64_t gif_tag_lo, uint64_t gif_tag_hi,
                                float off_x, float off_y,
                                bool has_uv,
                                const uint8_t* vu1_mem, uint32_t xtop) {
    if (skip_draw_) return true;
    if (!renderer_ || !vu1_mem) return false;
    uint32_t nloop = static_cast<uint32_t>(gif_tag_lo & 0x7FFFull);
    uint32_t flg   = static_cast<uint32_t>((gif_tag_lo >> 58) & 3u);
    uint32_t nreg  = static_cast<uint32_t>((gif_tag_lo >> 60) & 0xFu);
    if (nreg == 0) nreg = 16;
    if (flg != 0u || nloop != 1u) return false;

    bool is_xyzf = false;
    if (has_uv) {
        if (nreg != 5u) return false;
        uint64_t regs = gif_tag_hi & 0xFFFFFull;
        if (regs == 0x53531ull) is_xyzf = false;
        else if (regs == 0x43431ull) is_xyzf = true;
        else return false;
    } else {
        if (nreg != 3u) return false;
        uint64_t regs = gif_tag_hi & 0xFFFull;
        if (regs == 0x551ull) is_xyzf = false;
        else if (regs == 0x441ull) is_xyzf = true;
        else return false;
    }

    if ((gif_tag_lo >> 46) & 1ull) {
        prim_reg_ = static_cast<uint32_t>((gif_tag_lo >> 47) & 0x7FFull);
    }
    uint32_t attr = prmodecont_ ? prim_reg_ : ((prim_reg_ & 7u) | (prmode_reg_ & ~7u));
    uint32_t prim_type = attr & 7u;
    if (prim_type != 6u) return false;

    bool tme = (attr & (1u << 4)) != 0;
    bool abe = (attr & (1u << 6)) != 0;
    bool fst = (attr & (1u << 8)) != 0;
    int ctxt = (attr & (1u << 9)) ? 1 : 0;

    vqueue_.clear();
    ++stats_.gif_packets;

    uint32_t fbp = static_cast<uint32_t>(frame_[ctxt] & 0x1FFu);
    uint32_t tbp = static_cast<uint32_t>(tex0_[ctxt] & 0x3FFFu);
    if (fbp == 0x15Eu && tme && tbp == 0u) {
        return true;
    }

    GsAlphaTestState at{};
    sync_renderer_state(ctxt, abe, at);

    uint64_t tex_key = 0;
    bool modulate = true;
    int tex_w = 1, tex_h = 1;
    float inv_w = 1.0f, inv_h = 1.0f;
    if (tme) {
        tex_key = ensure_texture_uploaded(ctxt, tex_w, tex_h);
        uint32_t tfx = static_cast<uint32_t>((tex0_[ctxt] >> 35) & 3u);
        modulate = (tfx == 0);
        if (fst) {
            inv_w = 1.0f / static_cast<float>(tex_w);
            inv_h = 1.0f / static_cast<float>(tex_h);
        }
    }

    const int32_t ofx = ofx_[ctxt];
    const int32_t ofy = ofy_[ctxt];
    constexpr float kInv16 = 1.0f / 16.0f;
    constexpr float kInvZ  = 1.0f / 16777215.0f;
    const float u_scale = (tme && fst) ? (kInv16 * inv_w) : kInv16;
    const float v_scale = (tme && fst) ? (kInv16 * inv_h) : kInv16;

    const float* p0 = reinterpret_cast<const float*>(vu1_mem + ((xtop + 0u) & 0x3FFu) * 16u);
    const float* p1 = reinterpret_cast<const float*>(vu1_mem + ((xtop + (has_uv ? 2u : 1u)) & 0x3FFu) * 16u);
    const uint32_t* col = reinterpret_cast<const uint32_t*>(vu1_mem + ((xtop + (has_uv ? 4u : 2u)) & 0x3FFu) * 16u);

    uint32_t adc1 = static_cast<uint32_t>(static_cast<int32_t>(p1[3] * 16.0f));
    if ((adc1 & 0x8000u) != 0) return true;

    int32_t x0_16 = static_cast<int32_t>((p0[0] + off_x) * 16.0f) & 0xFFFF;
    int32_t y0_16 = static_cast<int32_t>((p0[1] + off_y) * 16.0f) & 0xFFFF;
    int32_t x1_16 = static_cast<int32_t>((p1[0] + off_x) * 16.0f) & 0xFFFF;
    int32_t y1_16 = static_cast<int32_t>((p1[1] + off_y) * 16.0f) & 0xFFFF;
    const bool is_battle_bg_tag = (p1[2] >= 384.0f || p0[2] >= 384.0f);
    const bool is_stand_tag = (!is_battle_bg_tag && (p1[2] >= 128.0f || p0[2] >= 128.0f));
    const float z_untagged = is_battle_bg_tag ? (p1[2] - 512.0f)
                           : (is_stand_tag ? (p1[2] - 256.0f) : p1[2]);
    uint32_t z_raw = static_cast<uint32_t>(static_cast<int32_t>(z_untagged * 16.0f));
    uint32_t z_val = is_xyzf ? ((z_raw >> 4) & 0xFFFFFFu) : z_raw;

    float u0 = cur_u_, v0 = cur_v_, u1 = cur_u_, v1 = cur_v_;
    if (has_uv) {
        const float* uv0 = reinterpret_cast<const float*>(vu1_mem + ((xtop + 1u) & 0x3FFu) * 16u);
        const float* uv1 = reinterpret_cast<const float*>(vu1_mem + ((xtop + 3u) & 0x3FFu) * 16u);
        u0 = static_cast<float>(static_cast<uint32_t>(static_cast<int32_t>(uv0[0] * 16.0f)) & 0x3FFFu) * u_scale;
        v0 = static_cast<float>(static_cast<uint32_t>(static_cast<int32_t>(uv0[1] * 16.0f)) & 0x3FFFu) * v_scale;
        u1 = static_cast<float>(static_cast<uint32_t>(static_cast<int32_t>(uv1[0] * 16.0f)) & 0x3FFFu) * u_scale;
        v1 = static_cast<float>(static_cast<uint32_t>(static_cast<int32_t>(uv1[1] * 16.0f)) & 0x3FFFu) * v_scale;
    } else if (tme && fst) {
        u0 *= inv_w; v0 *= inv_h;
        u1 *= inv_w; v1 *= inv_h;
    }

    float fx0 = static_cast<float>(x0_16 - ofx) * kInv16;
    float fy0 = static_cast<float>(y0_16 - ofy) * kInv16;
    float fx1 = static_cast<float>(x1_16 - ofx) * kInv16;
    float fy1 = static_cast<float>(y1_16 - ofy) * kInv16;
    float fz  = is_battle_bg_tag ? -2.0f : (is_stand_tag ? -1.0f : (static_cast<float>(z_val) * kInvZ));
    uint8_t cr = static_cast<uint8_t>(col[0] & 0xFFu);
    uint8_t cg = static_cast<uint8_t>(col[1] & 0xFFu);
    uint8_t cb = static_cast<uint8_t>(col[2] & 0xFFu);
    uint8_t ca = static_cast<uint8_t>(col[3] & 0xFFu);

    GsVertex tl{ fx0, fy0, fz, u0, v0, 1.0f, cr, cg, cb, ca };
    GsVertex tr{ fx1, fy0, fz, u1, v0, 1.0f, cr, cg, cb, ca };
    GsVertex bl{ fx0, fy1, fz, u0, v1, 1.0f, cr, cg, cb, ca };
    GsVertex br{ fx1, fy1, fz, u1, v1, 1.0f, cr, cg, cb, ca };
    GsVertex tri[6] = { tl, tr, br, tl, br, bl };

    if (tme && fst && is_stand_tag) {
        clamp_stand_fractional_uvs(tri, 6, tex_w, tex_h);
    }
    expand_battle_fullscreen_quad(tri, 6, tme, widescreen_virt_w_);
    renderer_->draw_triangles(tri, 6, tex_key, tme, modulate);
    ++stats_.draw_calls;
    stats_.triangles_drawn += 2;
    if (!tme) {
        ++stats_.draws_untex;
    } else if (!at.enabled || at.atst == 1) {
        ++stats_.draws_noatest_tex;
    } else if (at.atst == 6) {
        ++stats_.draws_atest_gt;
    } else {
        ++stats_.draws_atest_other;
    }
    return true;
}

} // namespace bfe
