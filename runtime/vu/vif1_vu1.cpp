#include "vif1_vu1.h"
#include "hle.h"
#include "memory.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#if defined(__vita__)
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#endif
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

namespace bfe {

namespace {

inline float f_from_u32(uint32_t u) {
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

inline uint32_t u32_from_f(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}

inline float vlane(const Vec4f& v, int i) {
    return (&v.x)[i];
}

inline void vset(Vec4f& v, int i, float val) {
    (&v.x)[i] = val;
}

} // namespace

Vif1Vu1::Vif1Vu1()
    : vu1_code_(VU1_CODE_SIZE, 0),
      vu1_mem_(VU1_MEM_SIZE, 0) {
    reset();
}

Vif1Vu1::~Vif1Vu1() {
    stop_async_worker();
}

void Vif1Vu1::start_async_worker() {
    if (async_enabled_) return;
    async_stop_ = false;
    dma_in_flight_.store(false, std::memory_order_relaxed);
#if defined(__vita__)
    dma_kick_sema_ = sceKernelCreateSema("bfe_dma_kick", 0, 0, 1, nullptr);
    dma_done_sema_ = sceKernelCreateSema("bfe_dma_done", 0, 0, 1, nullptr);
    if (dma_kick_sema_ < 0 || dma_done_sema_ < 0) {
        if (dma_kick_sema_ >= 0) { sceKernelDeleteSema(dma_kick_sema_); dma_kick_sema_ = -1; }
        if (dma_done_sema_ >= 0) { sceKernelDeleteSema(dma_done_sema_); dma_done_sema_ = -1; }
        return;
    }
    dma_tid_ = sceKernelCreateThread("bfe_dma_worker", &Vif1Vu1::dma_worker_entry,
                                     0x40, 256 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2, nullptr);
    if (dma_tid_ < 0) {
        sceKernelDeleteSema(dma_kick_sema_); dma_kick_sema_ = -1;
        sceKernelDeleteSema(dma_done_sema_); dma_done_sema_ = -1;
        return;
    }
    Vif1Vu1* self = this;
    sceKernelStartThread(dma_tid_, sizeof(self), &self);
    async_enabled_ = true;
    std::printf("[VIF1] Async DMA Ch.1 worker started on Core 2\n");
#else
    dma_has_job_ = false;
    dma_thread_ = std::thread(&Vif1Vu1::dma_worker_loop, this);
    async_enabled_ = true;
#endif
}

void Vif1Vu1::stop_async_worker() {
    if (!async_enabled_) return;
    wait_dma_idle();
    async_stop_ = true;
#if defined(__vita__)
    if (dma_kick_sema_ >= 0) sceKernelSignalSema(dma_kick_sema_, 1);
    if (dma_tid_ >= 0) {
        sceKernelWaitThreadEnd(dma_tid_, nullptr, nullptr);
        sceKernelDeleteThread(dma_tid_);
        dma_tid_ = -1;
    }
    if (dma_kick_sema_ >= 0) { sceKernelDeleteSema(dma_kick_sema_); dma_kick_sema_ = -1; }
    if (dma_done_sema_ >= 0) { sceKernelDeleteSema(dma_done_sema_); dma_done_sema_ = -1; }
#else
    {
        std::lock_guard<std::mutex> lk(dma_mtx_);
        dma_has_job_ = true;
    }
    dma_cv_.notify_one();
    if (dma_thread_.joinable()) dma_thread_.join();
#endif
    async_enabled_ = false;
}

void Vif1Vu1::wait_dma_idle() const {
    if (!dma_in_flight_.load(std::memory_order_acquire)) return;
#if defined(__vita__)
    uint64_t t0 = sceKernelGetProcessTimeWide();
    sceKernelWaitSema(dma_done_sema_, 1, nullptr);
    dma_in_flight_.store(false, std::memory_order_release);
    stats_mut_->time_dma_wait_us += sceKernelGetProcessTimeWide() - t0;
#else
    std::unique_lock<std::mutex> lk(dma_mtx_);
    dma_cv_.wait(lk, [&]() { return !dma_in_flight_.load(std::memory_order_acquire); });
#endif
}

#if defined(__vita__)
int Vif1Vu1::dma_worker_entry(SceSize /*args*/, void* argp) {
    Vif1Vu1* self = *reinterpret_cast<Vif1Vu1**>(argp);
    while (true) {
        sceKernelWaitSema(self->dma_kick_sema_, 1, nullptr);
        if (self->async_stop_) break;
        self->execute_dma_channel(1, self->async_job_);
        sceKernelSignalSema(self->dma_done_sema_, 1);
    }
    return 0;
}
#else
void Vif1Vu1::dma_worker_loop() {
    while (true) {
        {
            std::unique_lock<std::mutex> lk(dma_mtx_);
            dma_cv_.wait(lk, [&]() { return dma_has_job_; });
            dma_has_job_ = false;
        }
        if (async_stop_) break;
        execute_dma_channel(1, async_job_);
        {
            std::lock_guard<std::mutex> lk(dma_mtx_);
            dma_in_flight_.store(false, std::memory_order_release);
        }
        dma_cv_.notify_all();
    }
}
#endif

void Vif1Vu1::reset() {
    wait_dma_idle();
    ch1_ = DmaChannelState{};
    ch2_ = DmaChannelState{};
    stats_ = Vif1Stats{};
    vif_cycle_cl_ = 1;
    vif_cycle_wl_ = 1;
    vif_offset_ = vif_base_ = vif_tops_ = vif_itops_ = vif_mode_ = vif_mask_ = 0;
    std::memset(vif_row_, 0, sizeof(vif_row_));
    std::memset(vif_col_, 0, sizeof(vif_col_));
    vif_direct_rem_words_ = 0;
    vif_direct_tail_len_ = 0;
    vif_mpg_rem_words_ = 0;
    vif_mpg_dst_byte_ = 0;
    vif_stmask_rem_ = 0;
    vif_strow_rem_ = 0;
    vif_stcol_rem_ = 0;
    vif_unpack_rem_words_ = 0;
    vif_unpack_buf_.clear();
    std::memset(vu1_code_.data(), 0, vu1_code_.size());
    std::memset(vu1_mem_.data(), 0, vu1_mem_.size());
    h3d_ucode_checked_ = false;
    h3d_ucode_match_   = false;
    std::memset(vf_, 0, sizeof(vf_));
    vf_[0] = { 0.0f, 0.0f, 0.0f, 1.0f };
    std::memset(vi_, 0, sizeof(vi_));
    acc_ = { 0.0f, 0.0f, 0.0f, 0.0f };
    q_ = 1.0f;
    p_ = 0.0f;
    i_reg_ = 0.0f;
    clip_flags_ = 0;
    mac_flags_ = 0;
    status_flags_ = 0;
    xtop_ = xitop_ = vu1_pc_ = 0;
}

uint32_t Vif1Vu1::read_dma_reg(int ch, uint32_t reg_off) const {
    if (ch == 1 || ch == 2) wait_dma_idle();
    const DmaChannelState& s = (ch == 1) ? ch1_ : (ch == 2) ? ch2_ : (ch == 8) ? ch8_ : ch9_;
    switch (reg_off) {
        case 0x00: return s.chcr & ~0x100u; // STR=0 (finished)
        case 0x10: return s.madr;
        case 0x20: return s.qwc;
        case 0x30: return s.tadr;
        case 0x40: return s.asr0;
        case 0x50: return s.asr1;
        case 0x80: return s.sadr;
        default:   return 0;
    }
}

void Vif1Vu1::write_dma_reg(int ch, uint32_t reg_off, uint32_t val) {
    if (ch == 1 || ch == 2) wait_dma_idle();
    DmaChannelState& s = (ch == 1) ? ch1_ : (ch == 2) ? ch2_ : (ch == 8) ? ch8_ : ch9_;
    switch (reg_off) {
        case 0x00:
            s.chcr = val;
            if (val & 0x100u) { // STR bit -> execute transfer
                if (ch == 1 || ch == 2) {
                    hle_sync_display_config_before_draw(mem_);
                }
                uint32_t mode = (val >> 2) & 3u;
                if (ch == 1 && async_enabled_ && mode == 1u && (s.tadr & 0x80000000u) == 0u) {
                    // Dispatch VIF1 chain DMA asynchronously to Core 2 worker
                    async_job_ = s;
                    s.chcr &= ~0x100u;
                    s.qwc = 0;
                    dma_in_flight_.store(true, std::memory_order_release);
#if defined(__vita__)
                    sceKernelSignalSema(dma_kick_sema_, 1);
#else
                    {
                        std::lock_guard<std::mutex> lk(dma_mtx_);
                        dma_has_job_ = true;
                    }
                    dma_cv_.notify_one();
#endif
                } else {
                    execute_dma_channel(ch, s);
                    s.chcr &= ~0x100u;
                }
            }
            break;
        case 0x10: s.madr = val; break;
        case 0x20: s.qwc  = val & 0xFFFFu; break;
        case 0x30: s.tadr = val; break;
        case 0x40: s.asr0 = val; break;
        case 0x50: s.asr1 = val; break;
        case 0x80: s.sadr = val & 0x3FF0u; break;
        default: break;
    }
}

void Vif1Vu1::feed_channel_data(int ch, uint32_t addr, uint32_t qwc) {
    if (!mem_ || qwc == 0) return;
    // Bit 31 selects Scratchpad (0x70000000) in EE DMAC addresses
    uint32_t ea = (addr & 0x80000000u) ? (EeMemory::SCRATCHPAD_BASE + (addr & 0x3FFFu)) : (addr & 0x1FFFFFFFu);
    const uint8_t* ptr = mem_->translate(ea);
    if (!ptr) return;
    size_t bytes = static_cast<size_t>(qwc) * 16u;
    if (ch == 2) {
        if (gs_) gs_->process_gif_packet(ptr, bytes, false);
    } else if (ch == 1) {
        process_vif1_words(reinterpret_cast<const uint32_t*>(ptr), static_cast<size_t>(qwc) * 4u);
    }
}

void Vif1Vu1::execute_dma_channel(int ch, DmaChannelState& s) {
    if (!mem_) return;
#if defined(__vita__)
    uint64_t t_dma0 = sceKernelGetProcessTimeWide();
    struct DmaTimerGuard {
        uint64_t t0;
        uint64_t& acc;
        ~DmaTimerGuard() { acc += sceKernelGetProcessTimeWide() - t0; }
    } dma_guard{ t_dma0, stats_.time_dma_us };
#endif

    // Handle Scratchpad DMA (Ch.8 fromSPR: SPR -> Main RAM, Ch.9 toSPR: Main RAM -> SPR)
    if (ch == 8 || ch == 9) {
        uint32_t bytes = s.qwc * 16u;
        uint32_t ram_ea = s.madr & 0x1FFFFFFFu;
        uint32_t spr_off = s.sadr & 0x3FF0u;
        uint8_t* ram_ptr = mem_->translate(ram_ea);
        if (ram_ptr && bytes > 0) {
            uint8_t* spr = mem_->scratchpad();
            for (uint32_t i = 0; i < bytes; ++i) {
                uint32_t so = (spr_off + i) & 0x3FFFu;
                if (ch == 8) ram_ptr[i] = spr[so];
                else         spr[so]    = ram_ptr[i];
            }
            s.madr += bytes;
            s.sadr = (spr_off + bytes) & 0x3FF0u;
        }
        s.qwc = 0;
        return;
    }

    if (ch == 1) ++stats_.dma_vif1_kicks;
    else         ++stats_.dma_gif_kicks;

    uint32_t mode = (s.chcr >> 2) & 3u; // 0=Normal, 1=Chain, 2=Interleave
    bool tte = (s.chcr & (1u << 6)) != 0;

    if (mode == 0) { // Normal
        feed_channel_data(ch, s.madr, s.qwc);
        s.madr += s.qwc * 16u;
        s.qwc = 0;
        return;
    }

    // Chain mode: zero-copy streaming directly from PS2 Main RAM / Scratchpad!
    // Cache ram/spr pointers outside the loop to eliminate per-tag mem_->translate() calls.
    uint8_t* const __restrict ram = mem_->main_ram();
    uint8_t* const __restrict spr = mem_->scratchpad();
    auto resolve_dma_ptr = [ram, spr](uint32_t addr) -> const uint8_t* {
        if (__builtin_expect((addr & 0x80000000u) == 0u, 1)) {
            return ram + (addr & 0x01FFFFFFu);
        }
        return spr + (addr & 0x3FFFu);
    };
    auto feed_mem = [&](uint32_t addr, uint32_t qwc) {
        if (qwc == 0) return;
        const uint8_t* ptr = resolve_dma_ptr(addr);
        size_t bytes = static_cast<size_t>(qwc) * 16u;
        if (ch == 2) {
            if (gs_) gs_->process_gif_packet(ptr, bytes, false, true);
        } else if (ch == 1) {
            process_vif1_words(reinterpret_cast<const uint32_t*>(ptr), static_cast<size_t>(qwc) * 4u);
        }
    };

    uint32_t call_stack[2] = { 0, 0 };
    int asp = 0;
    for (int iter = 0; iter < 65536; ++iter) {
        const uint8_t* tp = resolve_dma_ptr(s.tadr);

        uint32_t tag0 = 0, tag1 = 0, tag2 = 0, tag3 = 0;
        std::memcpy(&tag0, tp + 0, 4);
        std::memcpy(&tag1, tp + 4, 4);
        std::memcpy(&tag2, tp + 8, 4);
        std::memcpy(&tag3, tp + 12, 4);

        uint32_t qwc = tag0 & 0xFFFFu;
        uint32_t id  = (tag0 >> 28) & 7u;
        uint32_t addr = tag1 & 0xFFFFFFF0u;

        // If TTE is set on VIF1, upper 64 bits of DMA tag contain 2 VIF commands
        if (tte && ch == 1) {
            uint32_t tte_words[2] = { tag2, tag3 };
            process_vif1_words(tte_words, 2u);
        }

        bool end = false;
        switch (id) {
            case 0: // REFE
                feed_mem(addr, qwc);
                s.tadr += 16u;
                end = true;
                break;
            case 1: // CNT
                feed_mem(s.tadr + 16u, qwc);
                s.tadr += 16u + qwc * 16u;
                break;
            case 2: // NEXT
                feed_mem(s.tadr + 16u, qwc);
                s.tadr = addr;
                break;
            case 3: // REF
            case 4: // REFS
                feed_mem(addr, qwc);
                s.tadr += 16u;
                break;
            case 5: // CALL
                feed_mem(s.tadr + 16u, qwc);
                if (asp < 2) call_stack[asp++] = s.tadr + 16u + qwc * 16u;
                s.tadr = addr;
                break;
            case 6: // RET
                feed_mem(s.tadr + 16u, qwc);
                if (asp > 0) {
                    s.tadr = call_stack[--asp];
                } else {
                    end = true;
                }
                break;
            case 7: // END
                feed_mem(s.tadr + 16u, qwc);
                end = true;
                break;
        }
        if (end) break;
    }

    if (gs_) gs_->materialize_pending_hwreg();
    s.qwc = 0;
}

void Vif1Vu1::feed_direct_words(const uint32_t* words, size_t n_words) {
    if (!gs_ || n_words == 0) return;
    size_t pos = 0;
    if (vif_direct_tail_len_ > 0) {
        size_t need = 4u - vif_direct_tail_len_;
        size_t take = std::min(need, n_words);
        for (size_t k = 0; k < take; ++k) {
            vif_direct_tail_[vif_direct_tail_len_++] = words[pos++];
        }
        if (vif_direct_tail_len_ == 4u) {
            gs_->process_gif_packet(reinterpret_cast<const uint8_t*>(vif_direct_tail_), 16u, false, false);
            vif_direct_tail_len_ = 0;
        }
    }
    size_t rem = n_words - pos;
    size_t aligned = rem & ~size_t(3u);
    if (aligned > 0) {
        gs_->process_gif_packet(reinterpret_cast<const uint8_t*>(words + pos), aligned * 4u, false, true);
        pos += aligned;
    }
    while (pos < n_words) {
        vif_direct_tail_[vif_direct_tail_len_++] = words[pos++];
    }
}

void Vif1Vu1::finish_vif_unpack(uint32_t cmd, uint32_t num, uint32_t imm,
                                const uint32_t* words, size_t avail_words) {
    uint32_t vn = (cmd >> 2) & 3u;
    uint32_t vl = cmd & 3u;
    bool usn    = ((imm >> 14) & 1u) != 0;
    bool flg    = ((imm >> 15) & 1u) != 0;
    uint32_t dst_qw = (imm & 0x3FFu) + (flg ? vif_tops_ : 0u);
    uint32_t n_qwords = (num == 0) ? 256u : num;

    uint32_t cl = vif_cycle_cl_ ? vif_cycle_cl_ : 1u;
    uint32_t wl = vif_cycle_wl_ ? vif_cycle_wl_ : 1u;
    uint8_t* vu_mem = vu1_mem_.data();

    // Fast path 1: contiguous V4-32 (most frequent H3D UNPACK for vertices & CLUTs)
    if (vn == 3u && vl == 0u && vif_mode_ == 0u && cl == wl && avail_words >= static_cast<size_t>(n_qwords) * 4u) {
        uint32_t q0 = dst_qw & 0x3FFu;
        uint32_t first = std::min(n_qwords, 1024u - q0);
        std::memcpy(vu_mem + q0 * 16u, words, static_cast<size_t>(first) * 16u);
        if (first < n_qwords) {
            std::memcpy(vu_mem, words + static_cast<size_t>(first) * 4u,
                        static_cast<size_t>(n_qwords - first) * 16u);
        }
        return;
    }

    // Fast path 2: contiguous V4-8 (common H3D RGBA color UNPACK)
    if (vn == 3u && vl == 2u && vif_mode_ == 0u && cl == wl && avail_words >= n_qwords) {
        const uint8_t* src = reinterpret_cast<const uint8_t*>(words);
        uint32_t out_qw = dst_qw & 0x3FFu;
        if (usn) {
            uint32_t q = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
            if (out_qw + n_qwords <= 1024u) {
                for (; q + 4u <= n_qwords; q += 4u, src += 16, out_qw += 4u) {
                    uint8x16_t b = vld1q_u8(src);
                    uint16x8_t lo16 = vmovl_u8(vget_low_u8(b));
                    uint16x8_t hi16 = vmovl_u8(vget_high_u8(b));
                    uint32_t* dst = reinterpret_cast<uint32_t*>(vu_mem + out_qw * 16u);
                    vst1q_u32(dst + 0,  vmovl_u16(vget_low_u16(lo16)));
                    vst1q_u32(dst + 4,  vmovl_u16(vget_high_u16(lo16)));
                    vst1q_u32(dst + 8,  vmovl_u16(vget_low_u16(hi16)));
                    vst1q_u32(dst + 12, vmovl_u16(vget_high_u16(hi16)));
                }
            }
#endif
            for (; q < n_qwords; ++q) {
                uint32_t* dst = reinterpret_cast<uint32_t*>(vu_mem + out_qw * 16u);
                dst[0] = src[0];
                dst[1] = src[1];
                dst[2] = src[2];
                dst[3] = src[3];
                src += 4;
                out_qw = (out_qw + 1u) & 0x3FFu;
            }
        } else {
            const int8_t* ssrc = reinterpret_cast<const int8_t*>(words);
            for (uint32_t q = 0; q < n_qwords; ++q) {
                uint32_t* dst = reinterpret_cast<uint32_t*>(vu_mem + out_qw * 16u);
                dst[0] = static_cast<uint32_t>(static_cast<int32_t>(ssrc[0]));
                dst[1] = static_cast<uint32_t>(static_cast<int32_t>(ssrc[1]));
                dst[2] = static_cast<uint32_t>(static_cast<int32_t>(ssrc[2]));
                dst[3] = static_cast<uint32_t>(static_cast<int32_t>(ssrc[3]));
                ssrc += 4;
                out_qw = (out_qw + 1u) & 0x3FFu;
            }
        }
        return;
    }

    // Fast path 3: contiguous V4-16
    if (vn == 3u && vl == 1u && vif_mode_ == 0u && cl == wl && avail_words >= static_cast<size_t>(n_qwords) * 2u) {
        const uint16_t* src = reinterpret_cast<const uint16_t*>(words);
        uint32_t out_qw = dst_qw & 0x3FFu;
        if (usn) {
            for (uint32_t q = 0; q < n_qwords; ++q) {
                uint32_t* dst = reinterpret_cast<uint32_t*>(vu_mem + out_qw * 16u);
                dst[0] = src[0];
                dst[1] = src[1];
                dst[2] = src[2];
                dst[3] = src[3];
                src += 4;
                out_qw = (out_qw + 1u) & 0x3FFu;
            }
        } else {
            const int16_t* ssrc = reinterpret_cast<const int16_t*>(words);
            for (uint32_t q = 0; q < n_qwords; ++q) {
                uint32_t* dst = reinterpret_cast<uint32_t*>(vu_mem + out_qw * 16u);
                dst[0] = static_cast<uint32_t>(static_cast<int32_t>(ssrc[0]));
                dst[1] = static_cast<uint32_t>(static_cast<int32_t>(ssrc[1]));
                dst[2] = static_cast<uint32_t>(static_cast<int32_t>(ssrc[2]));
                dst[3] = static_cast<uint32_t>(static_cast<int32_t>(ssrc[3]));
                ssrc += 4;
                out_qw = (out_qw + 1u) & 0x3FFu;
            }
        }
        return;
    }

    // General path (zero hardware division: uses w_cnt counter instead of q/wl and q%wl)
    uint32_t comps = vn + 1u;
    const uint8_t* src_bytes = reinterpret_cast<const uint8_t*>(words);
    size_t avail_bytes = avail_words * 4u;
    size_t byte_pos = 0;

    uint32_t cur_qw = dst_qw;
    uint32_t w_cnt = 0;
    for (uint32_t q = 0; q < n_qwords; ++q) {
        uint32_t out_qw = cur_qw & 0x3FFu;
        if (++w_cnt == wl) {
            w_cnt = 0;
            cur_qw += cl - wl + 1u;
        } else {
            ++cur_qw;
        }
        uint32_t vals[4] = { 0, 0, 0, 0 };

        if (vn == 3 && vl == 3) { // V4-5 (16-bit RGBA5551)
            uint16_t raw = 0;
            if (byte_pos + 2 <= avail_bytes) std::memcpy(&raw, src_bytes + byte_pos, 2);
            byte_pos += 2;
            vals[0] = (raw & 0x1Fu) << 3;
            vals[1] = ((raw >> 5) & 0x1Fu) << 3;
            vals[2] = ((raw >> 10) & 0x1Fu) << 3;
            vals[3] = ((raw >> 15) & 1u) << 7;
        } else {
            for (uint32_t c = 0; c < comps; ++c) {
                if (vl == 0) { // 32-bit
                    uint32_t v = 0;
                    if (byte_pos + 4 <= avail_bytes) std::memcpy(&v, src_bytes + byte_pos, 4);
                    byte_pos += 4;
                    vals[c] = v;
                } else if (vl == 1) { // 16-bit
                    uint16_t v = 0;
                    if (byte_pos + 2 <= avail_bytes) std::memcpy(&v, src_bytes + byte_pos, 2);
                    byte_pos += 2;
                    vals[c] = usn ? static_cast<uint32_t>(v) : static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(v)));
                } else if (vl == 2) { // 8-bit
                    uint8_t v = (byte_pos < avail_bytes) ? src_bytes[byte_pos] : 0;
                    byte_pos += 1;
                    vals[c] = usn ? static_cast<uint32_t>(v) : static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(v)));
                }
            }
            if (vn == 0) {
                vals[1] = vals[2] = vals[3] = vals[0];
            }
            if (vif_mode_ == 1) { // Offset mode
                for (int c = 0; c < 4; ++c) vals[c] += vif_row_[c];
            }
        }
        std::memcpy(vu_mem + out_qw * 16u, vals, 16);
    }
}

void Vif1Vu1::process_vif1_words(const uint32_t* words, size_t count) {
    size_t i = 0;
    while (i < count) {
        if (__builtin_expect((vif_direct_rem_words_ | vif_unpack_rem_words_ | vif_mpg_rem_words_ |
                              vif_stmask_rem_ | vif_strow_rem_ | vif_stcol_rem_) != 0u, 0)) {
            if (vif_direct_rem_words_ > 0) {
                size_t take = std::min(static_cast<size_t>(vif_direct_rem_words_), count - i);
                feed_direct_words(words + i, take);
                i += take;
                vif_direct_rem_words_ -= static_cast<uint32_t>(take);
                continue;
            }
            if (vif_unpack_rem_words_ > 0) {
                size_t take = std::min(static_cast<size_t>(vif_unpack_rem_words_), count - i);
                size_t old_sz = vif_unpack_buf_.size();
                vif_unpack_buf_.resize(old_sz + take);
                std::memcpy(vif_unpack_buf_.data() + old_sz, words + i, take * sizeof(uint32_t));
                i += take;
                vif_unpack_rem_words_ -= static_cast<uint32_t>(take);
                if (vif_unpack_rem_words_ == 0) {
                    finish_vif_unpack(vif_unpack_cmd_, vif_unpack_num_, vif_unpack_imm_,
                                      vif_unpack_buf_.data(), vif_unpack_buf_.size());
                    vif_unpack_buf_.clear();
                }
                continue;
            }
            if (vif_mpg_rem_words_ > 0) {
                size_t take = std::min(static_cast<size_t>(vif_mpg_rem_words_), count - i);
                for (size_t w = 0; w < take; ++w) {
                    uint32_t v = words[i++];
                    std::memcpy(vu1_code_.data() + vif_mpg_dst_byte_, &v, 4);
                    vif_mpg_dst_byte_ = (vif_mpg_dst_byte_ + 4u) % VU1_CODE_SIZE;
                }
                vif_mpg_rem_words_ -= static_cast<uint32_t>(take);
                continue;
            }
            if (vif_stmask_rem_ > 0) {
                vif_mask_ = words[i++];
                vif_stmask_rem_ = 0;
                continue;
            }
            if (vif_strow_rem_ > 0) {
                while (vif_strow_rem_ > 0 && i < count) {
                    vif_row_[4u - vif_strow_rem_] = words[i++];
                    --vif_strow_rem_;
                }
                continue;
            }
            if (vif_stcol_rem_ > 0) {
                while (vif_stcol_rem_ > 0 && i < count) {
                    vif_col_[4u - vif_stcol_rem_] = words[i++];
                    --vif_stcol_rem_;
                }
                continue;
            }
        }

        uint32_t code = words[i++];
        uint32_t cmd  = (code >> 24) & 0x7Fu;
        uint32_t num  = (code >> 16) & 0xFFu;
        uint32_t imm  = code & 0xFFFFu;

        if (cmd == 0x00 || cmd == 0x06 || cmd == 0x07 || cmd == 0x10 || cmd == 0x11 || cmd == 0x13) {
            // NOP, MSKPATH3, MARK, FLUSHE, FLUSH, FLUSHA
            continue;
        }
        if (cmd == 0x01) { // STCYCL
            vif_cycle_cl_ = imm & 0xFFu;
            vif_cycle_wl_ = (imm >> 8) & 0xFFu;
            if (vif_cycle_wl_ == 0) vif_cycle_wl_ = 1;
            continue;
        }
        if (cmd == 0x02) { vif_offset_ = imm & 0x3FFu; continue; }
        if (cmd == 0x03) { vif_base_ = imm & 0x3FFu; vif_tops_ = vif_base_; continue; }
        if (cmd == 0x04) { vif_itops_ = imm & 0x3FFu; continue; }
        if (cmd == 0x05) { vif_mode_ = imm & 3u; continue; }
        if (cmd == 0x20) {
            if (i < count) vif_mask_ = words[i++];
            else vif_stmask_rem_ = 1;
            continue;
        }
        if (cmd == 0x30) { // STROW
            vif_strow_rem_ = 4;
            while (vif_strow_rem_ > 0 && i < count) {
                vif_row_[4u - vif_strow_rem_] = words[i++];
                --vif_strow_rem_;
            }
            continue;
        }
        if (cmd == 0x31) { // STCOL
            vif_stcol_rem_ = 4;
            while (vif_stcol_rem_ > 0 && i < count) {
                vif_col_[4u - vif_stcol_rem_] = words[i++];
                --vif_stcol_rem_;
            }
            continue;
        }
        if (cmd == 0x4A) { // MPG (load VU1 microprogram)
            uint32_t n_insns = (num == 0) ? 256u : num;
            vif_mpg_dst_byte_ = (imm * 8u) % VU1_CODE_SIZE;
            vif_mpg_rem_words_ = n_insns * 2u;
            h3d_ucode_checked_ = false;
            h3d_ucode_match_   = false;
            continue;
        }
        if (cmd == 0x50 || cmd == 0x51) { // DIRECT / DIRECTHL
            ++stats_.vif_direct_calls;
            uint32_t qwc = (imm == 0) ? 65536u : imm;
            vif_direct_rem_words_ = qwc * 4u;
            continue;
        }
        if (cmd == 0x14 || cmd == 0x15 || cmd == 0x17) { // MSCAL / MSCALF / MSCNT
            ++stats_.vu1_mscal_calls;
            xtop_ = static_cast<uint16_t>(vif_tops_);
            xitop_ = static_cast<uint16_t>(vif_itops_);
            // Double-buffer swap on MSCAL
            vif_tops_ = (vif_tops_ == vif_base_) ? ((vif_base_ + vif_offset_) & 0x3FFu) : vif_base_;
            uint16_t entry = (cmd == 0x17) ? vu1_pc_ : static_cast<uint16_t>(imm);
            execute_vu1(entry);
            continue;
        }
        if ((cmd & 0x60u) == 0x60u) { // UNPACK
            ++stats_.vif_unpack_calls;
            uint32_t vn = (cmd >> 2) & 3u;
            uint32_t vl = cmd & 3u;
            uint32_t n_qwords = (num == 0) ? 256u : num;
            uint32_t comps = vn + 1u;
            uint32_t bits_per_comp = (vl == 0) ? 32u : (vl == 1) ? 16u : (vl == 2) ? 8u : 16u;
            if (vn == 3 && vl == 3) { comps = 1; bits_per_comp = 16; } // V4-5
            size_t total_bits = static_cast<size_t>(n_qwords) * comps * bits_per_comp;
            size_t total_words = (total_bits + 31u) / 32u;

            if (i + total_words <= count) {
                // Zero-copy fast path: entire UNPACK payload fits in current DMA chunk
                finish_vif_unpack(cmd, num, imm, words + i, total_words);
                i += total_words;
            } else {
                // Split across DMA tags: buffer only the remaining words of this UNPACK
                size_t avail = count - i;
                vif_unpack_buf_.assign(words + i, words + i + avail);
                vif_unpack_cmd_ = cmd;
                vif_unpack_num_ = num;
                vif_unpack_imm_ = imm;
                vif_unpack_rem_words_ = static_cast<uint32_t>(total_words - avail);
                i = count;
            }
            continue;
        }
    }
}

void Vif1Vu1::vu1_xgkick(uint16_t qword_addr) {
    ++stats_.vu1_xgkick_calls;
    if (!gs_) return;
    uint32_t byte_off = (qword_addr & 0x3FFu) * 16u;
    if (byte_off < VU1_MEM_SIZE) {
        gs_->process_gif_packet(vu1_mem_.data() + byte_off, VU1_MEM_SIZE - byte_off);
    }
}

void Vif1Vu1::execute_vu1(uint16_t start_pc) {
    vu1_pc_ = start_pc & 0x7FFu;

    // Verify H3D microcode signature once per MPG upload instead of every MSCAL
    if (!h3d_ucode_checked_) {
        auto code_eq = [&](uint16_t pc, uint32_t exp_lo, uint32_t exp_hi) {
            uint32_t c_lo = 0, c_hi = 0;
            std::memcpy(&c_lo, vu1_code_.data() + pc * 8u, 4);
            std::memcpy(&c_hi, vu1_code_.data() + pc * 8u + 4, 4);
            return c_lo == exp_lo && c_hi == exp_hi;
        };
        h3d_ucode_match_ =
            code_eq(0x002u, 0x400000C9u, 0x000002FFu) &&
            code_eq(0x016u, 0x4000010Bu, 0x000002FFu) &&
            code_eq(0x01Au, 0x4000010Du, 0x000002FFu) &&
            code_eq(0x026u, 0x40000026u, 0x000002FFu) &&
            code_eq(0x028u, 0x40000034u, 0x000002FFu) &&
            code_eq(0x06Bu, 0x800306BCu, 0x000002FFu);
        h3d_ucode_checked_ = true;
    }

    if (gs_ && h3d_ucode_match_) {
        // Entry 0x000 / 0x030: empty NOP [E]
        if (vu1_pc_ == 0x000u || vu1_pc_ == 0x030u) {
            return;
        }

        // Entry 0x002: Copy 64px column scissor table (10 entries) into vu1_mem[50] or [71]
        if (vu1_pc_ == 0x002u) {
            const uint32_t xtop = xtop_ & 0x3FFu;
            const uint32_t dst_base = (xtop > 252u) ? 71u : 50u;
            uint8_t* vm = vu1_mem_.data();
            // Copy vi4 (x) and vi5 (y) lower 16 bits into dst_base
            std::memcpy(vm + dst_base * 16u + 0u, vm + xtop * 16u + 0u, 2);
            std::memcpy(vm + dst_base * 16u + 4u, vm + xtop * 16u + 4u, 2);
            // Copy 10 quadwords to odd slots dst_base + 2 + 2*k
            for (uint32_t k = 0; k < 10u; ++k) {
                uint32_t src_q = (xtop + 1u + k) & 0x3FFu;
                uint32_t dst_q = (dst_base + 2u + k * 2u) & 0x3FFu;
                std::memcpy(vm + dst_q * 16u, vm + src_q * 16u, 16);
            }
            ++stats_.vu1_fast_2d;
            return;
        }

        // Fast path 1: H3D Render-to-CLUT microcode (0x024: 16 colors, 0x026/0x028: 128 colors)
        if (vu1_pc_ == 0x024u || vu1_pc_ == 0x026u || vu1_pc_ == 0x028u) {
            int cols = (vu1_pc_ == 0x024u) ? 8 : 16;
            int rows = (vu1_pc_ == 0x024u) ? 2 : 8;
            float base_y_off = (vu1_pc_ == 0x028u) ? 8.0f : 0.0f;

            float vf20_xy[2] = { 0.0f, 0.0f };
            std::memcpy(vf20_xy, vu1_mem_.data(), 8);
            uint64_t gif_tag_lo = 0, gif_tag_hi = 0;
            std::memcpy(&gif_tag_lo, vu1_mem_.data() + 40u * 16u, 8);
            std::memcpy(&gif_tag_hi, vu1_mem_.data() + 40u * 16u + 8, 8);
            gif_tag_lo |= static_cast<uint64_t>(cols * rows);

            uint32_t src_off = (xtop_ & 0x3FFu) * 16u;
            if (src_off + static_cast<uint32_t>(cols * rows) * 16u <= VU1_MEM_SIZE &&
                gs_->write_clut_points_from_vu1(gif_tag_lo, gif_tag_hi,
                                                vf20_xy[0], vf20_xy[1] + base_y_off,
                                                cols, rows,
                                                vu1_mem_.data() + src_off)) {
                ++stats_.vu1_fast_clut;
                ++stats_.vu1_xgkick_calls;
                if (vu1_pc_ == 0x024u || vu1_pc_ == 0x028u) {
                    vu1_xgkick(45);
                }
                return;
            }
        }

        // Helper for H3D common tail (0x1D3..0x20A):
        //   vi5==0 -> XGKICK(2) + single draw
        //   vi5==1 -> 64px vertical column-strip scissor loop (merged into 1 scissor + 1 draw when safe!)
        auto dispatch_with_columns = [&](bool use_columns, uint32_t xtop,
                                         uint32_t v_start_q, uint32_t n_check, uint32_t v_stride,
                                         auto&& draw_fn) -> bool {
            if (!use_columns) {
                vu1_xgkick(2);
                if (!draw_fn()) return false;
                ++stats_.vu1_xgkick_calls;
                return true;
            }

            // Battle 16:9 expanded viewport: bypass H3D's 64px x 10-column (640px) scissor culling
            // so map tiles & sprites across [0..784) render in a single expanded scissor pass.
            if (widescreen_virt_w_ > 640.0f) {
                uint32_t max_x1 = static_cast<uint32_t>(widescreen_virt_w_) - 1u;
                uint64_t wide_sc = (static_cast<uint64_t>(max_x1) << 16) | (447ull << 48);
                gs_->set_scissor_reg(0x40u, wide_sc);
                gs_->set_scissor_reg(0x41u, wide_sc);
                if (!draw_fn()) return false;
                ++stats_.vu1_xgkick_calls;
                return true;
            }

            const uint8_t* vm = vu1_mem_.data();
            float min_x = 640.0f;
            float max_x = 0.0f;
            uint32_t q = v_start_q & 0x3FFu;
            for (uint32_t k = 0; k < n_check; ++k) {
                float px = 0.0f;
                std::memcpy(&px, vm + q * 16u, 4);
                if (px < min_x) min_x = px;
                if (px > max_x) max_x = px;
                q = (q + v_stride) & 0x3FFu;
            }
            if (min_x < 0.0f) min_x = 0.0f;
            if (max_x > 640.0f) max_x = 640.0f;
            int32_t c0 = static_cast<int32_t>(min_x * 0.015625f);
            int32_t c1 = static_cast<int32_t>((max_x + 63.9f) * 0.015625f);

            const uint32_t tbl = (xtop > 252u) ? 71u : 50u;
            uint16_t vi9 = 0, vi10 = 0;
            std::memcpy(&vi9,  vm + tbl * 16u + 0u, 2);
            std::memcpy(&vi10, vm + tbl * 16u + 4u, 2);
            const int32_t base   = static_cast<int32_t>(tbl + 1u);
            const int32_t lim_lo = base + static_cast<int32_t>(vi9);
            const int32_t lim_hi = base + static_cast<int32_t>(vi10);
            int32_t col_lo = base + c0 * 2;
            int32_t col_hi = base + c1 * 2;

            if (lim_hi <= col_lo || lim_lo >= col_hi) {
                return true; // Completely culled outside active column range
            }
            if (col_lo < lim_lo) col_lo = lim_lo;
            if (col_hi > lim_hi) col_hi = lim_hi;
            if (col_lo >= col_hi) return true;

            int32_t n_cols = (col_hi - col_lo) / 2;
            if (n_cols == 1) {
                vu1_xgkick(static_cast<uint16_t>(col_lo));
                if (!draw_fn()) return false;
                ++stats_.vu1_xgkick_calls;
                return true;
            }

            // Check if all active column packets are pure contiguous SCISSOR_1/SCISSOR_2 A+D packets
            bool can_merge = true;
            uint8_t sc_reg = 0;
            uint32_t min_sx0 = 0xFFFFFFFFu, max_sx1 = 0;
            uint32_t common_sy0 = 0, common_sy1 = 0;
            uint32_t prev_sx1 = 0;
            for (int32_t cq = col_lo; cq < col_hi; cq += 2) {
                const uint8_t* p = vm + (static_cast<uint32_t>(cq) & 0x3FFu) * 16u;
                uint64_t t_lo = 0, t_hi = 0, d_lo = 0, d_hi = 0;
                std::memcpy(&t_lo, p + 0, 8);
                std::memcpy(&t_hi, p + 8, 8);
                std::memcpy(&d_lo, p + 16, 8);
                std::memcpy(&d_hi, p + 24, 8);
                uint32_t nloop = static_cast<uint32_t>(t_lo & 0x7FFFull);
                bool pre = ((t_lo >> 46) & 1u) != 0;
                uint32_t flg = static_cast<uint32_t>((t_lo >> 58) & 3u);
                uint32_t nreg = static_cast<uint32_t>((t_lo >> 60) & 0xFu);
                uint8_t ad_reg = static_cast<uint8_t>(d_hi & 0xFFu);
                if (nloop != 1u || pre || flg != 0u || nreg != 1u || (t_hi & 0xFu) != 0xEu ||
                    (ad_reg != 0x40u && ad_reg != 0x41u)) {
                    can_merge = false;
                    break;
                }
                uint32_t sx0 = static_cast<uint32_t>(d_lo & 0x7FFu);
                uint32_t sx1 = static_cast<uint32_t>((d_lo >> 16) & 0x7FFu);
                uint32_t sy0 = static_cast<uint32_t>((d_lo >> 32) & 0x7FFu);
                uint32_t sy1 = static_cast<uint32_t>((d_lo >> 48) & 0x7FFu);
                if (cq == col_lo) {
                    sc_reg = ad_reg;
                    min_sx0 = sx0;
                    max_sx1 = sx1;
                    common_sy0 = sy0;
                    common_sy1 = sy1;
                    prev_sx1 = sx1;
                } else {
                    if (ad_reg != sc_reg || sy0 != common_sy0 || sy1 != common_sy1 || sx0 > prev_sx1 + 1u) {
                        can_merge = false;
                        break;
                    }
                    if (sx0 < min_sx0) min_sx0 = sx0;
                    if (sx1 > max_sx1) max_sx1 = sx1;
                    if (sx1 > prev_sx1) prev_sx1 = sx1;
                }
            }

            if (can_merge) {
                uint64_t merged_sc = static_cast<uint64_t>(min_sx0) |
                                     (static_cast<uint64_t>(max_sx1) << 16) |
                                     (static_cast<uint64_t>(common_sy0) << 32) |
                                     (static_cast<uint64_t>(common_sy1) << 48);
                gs_->set_scissor_reg(sc_reg, merged_sc);
                if (!draw_fn()) return false;
                stats_.vu1_fast_col_merged += static_cast<uint64_t>(n_cols - 1);
                ++stats_.vu1_xgkick_calls;
                return true;
            }

            for (int32_t cq = col_lo; cq < col_hi; cq += 2) {
                vu1_xgkick(static_cast<uint16_t>(cq));
                if (!draw_fn()) return false;
                ++stats_.vu1_xgkick_calls;
            }
            return true;
        };

        // Fast path 2: H3D 2D strip microcode (0x00C/0x00E/0x014/0x016 tex, 0x010/0x012/0x018/0x01A untex)
        // Covers BOTH vi5==0 and vi5==1 (64px column-strip) variants!
        if (vu1_pc_ >= 0x00Cu && vu1_pc_ <= 0x01Au && (vu1_pc_ & 1u) == 0u) {
            const bool use_cols = (vu1_pc_ == 0x00Cu || vu1_pc_ == 0x010u || vu1_pc_ == 0x014u || vu1_pc_ == 0x018u);
            const bool has_uv   = (vu1_pc_ == 0x00Cu || vu1_pc_ == 0x00Eu || vu1_pc_ == 0x014u || vu1_pc_ == 0x016u);
            const uint32_t tmpl_qw = (vu1_pc_ == 0x014u || vu1_pc_ == 0x016u) ? 36u :
                                     (vu1_pc_ == 0x00Cu || vu1_pc_ == 0x00Eu) ? 34u :
                                     (vu1_pc_ == 0x018u || vu1_pc_ == 0x01Au) ? 37u : 35u;
            const uint32_t xtop = xtop_ & 0x3FFu;
            uint32_t n_verts = 0;
            std::memcpy(&n_verts, vu1_mem_.data() + xtop * 16u, 4);
            n_verts &= 0xFFFFu;

            if (n_verts > 0u && n_verts <= 64u) {
                float off_x = 0.0f, off_y = 0.0f;
                std::memcpy(&off_x, vu1_mem_.data() + 0u, 4);
                std::memcpy(&off_y, vu1_mem_.data() + 4u, 4);

                uint64_t gif_tag_lo = 0, gif_tag_hi = 0;
                std::memcpy(&gif_tag_lo, vu1_mem_.data() + tmpl_qw * 16u, 8);
                std::memcpy(&gif_tag_hi, vu1_mem_.data() + tmpl_qw * 16u + 8u, 8);
                gif_tag_lo |= static_cast<uint64_t>(n_verts);

                const uint32_t in_q = (xtop + 1u) & 0x3FFu;
                const uint32_t stride = has_uv ? 3u : 2u;
                if (dispatch_with_columns(use_cols, xtop, in_q, n_verts, stride, [&]() {
                        return gs_->submit_vu1_2d_strip(gif_tag_lo, gif_tag_hi, off_x, off_y,
                                                        n_verts, has_uv, vu1_mem_.data(), in_q);
                    })) {
                    ++stats_.vu1_fast_2d;
                    return;
                }
            }
        }

        // Fast path 3: H3D 2-vertex SPRITE microcode (0x01C/0x01E textured, 0x020/0x022 untextured)
        if (vu1_pc_ == 0x01Cu || vu1_pc_ == 0x01Eu || vu1_pc_ == 0x020u || vu1_pc_ == 0x022u) {
            const bool use_cols = (vu1_pc_ == 0x01Cu || vu1_pc_ == 0x020u);
            const bool has_uv   = (vu1_pc_ == 0x01Cu || vu1_pc_ == 0x01Eu);
            const uint32_t tmpl_qw = has_uv ? 38u : 39u;
            const uint32_t xtop = xtop_ & 0x3FFu;

            float off_x = 0.0f, off_y = 0.0f;
            std::memcpy(&off_x, vu1_mem_.data() + 0u, 4);
            std::memcpy(&off_y, vu1_mem_.data() + 4u, 4);

            uint64_t gif_tag_lo = 0, gif_tag_hi = 0;
            std::memcpy(&gif_tag_lo, vu1_mem_.data() + tmpl_qw * 16u, 8);
            std::memcpy(&gif_tag_hi, vu1_mem_.data() + tmpl_qw * 16u + 8u, 8);

            const uint32_t stride = has_uv ? 2u : 1u;
            if (dispatch_with_columns(use_cols, xtop, xtop, 2u, stride, [&]() {
                    return gs_->submit_vu1_sprite(gif_tag_lo, gif_tag_hi, off_x, off_y,
                                                  has_uv, vu1_mem_.data(), xtop);
                })) {
                ++stats_.vu1_fast_2d;
                return;
            }
        }

        // Fast path 4: H3D 4-vertex quad + edge microcode (0x004/0x006 textured, 0x008/0x00A untextured)
        if (vu1_pc_ == 0x004u || vu1_pc_ == 0x006u || vu1_pc_ == 0x008u || vu1_pc_ == 0x00Au) {
            const bool use_cols = (vu1_pc_ == 0x004u || vu1_pc_ == 0x008u);
            const bool has_uv   = (vu1_pc_ == 0x004u || vu1_pc_ == 0x006u);
            const uint32_t tmpl_main = has_uv ? 30u : 32u;
            const uint32_t tmpl_edge = has_uv ? 31u : 33u;
            const uint32_t xtop = xtop_ & 0x3FFu;

            uint64_t edge_lo = 0;
            std::memcpy(&edge_lo, vu1_mem_.data() + tmpl_edge * 16u, 8);
            uint32_t edge_prim = static_cast<uint32_t>((edge_lo >> 47) & 7u);
            bool edge_pre = ((edge_lo >> 46) & 1u) != 0;
            // Edge pass is typically LINE/LINESTRIP (prim 1 or 2, ignored by GsState); only fast-path when safe
            if (edge_pre && (edge_prim == 1u || edge_prim == 2u)) {
                float off_x = 0.0f, off_y = 0.0f;
                std::memcpy(&off_x, vu1_mem_.data() + 0u, 4);
                std::memcpy(&off_y, vu1_mem_.data() + 4u, 4);

                uint64_t gif_tag_lo = 0, gif_tag_hi = 0;
                std::memcpy(&gif_tag_lo, vu1_mem_.data() + tmpl_main * 16u, 8);
                std::memcpy(&gif_tag_hi, vu1_mem_.data() + tmpl_main * 16u + 8u, 8);
                const uint32_t stride = has_uv ? 3u : 2u;
                if (dispatch_with_columns(use_cols, xtop, xtop, 4u, stride, [&]() {
                        return gs_->submit_vu1_2d_strip(gif_tag_lo, gif_tag_hi, off_x, off_y,
                                                        4u, has_uv, vu1_mem_.data(), xtop);
                    })) {
                    ++stats_.vu1_fast_2d;
                    return;
                }
            }
        }
    }

    ++stats_.vu1_interp_calls;
    bool end_pending = false;
    bool branch_pending = false;
    uint16_t branch_target = 0;

    for (int step = 0; step < 65536; ++step) {
        ++stats_.vu1_interp_steps;
        uint32_t lo = 0, hi = 0;
        uint32_t code_off = (vu1_pc_ & 0x7FFu) * 8u;
        std::memcpy(&lo, vu1_code_.data() + code_off, 4);
        std::memcpy(&hi, vu1_code_.data() + code_off + 4, 4);

        bool e_bit = (hi & 0x40000000u) != 0;
        bool i_bit = (hi & 0x80000000u) != 0;

        // Defer Upper VF write & snapshot clip_flags instead of 544-byte memcpy per VU1 cycle
        uint32_t u_dst = 0;
        uint32_t u_mask = 0;
        Vec4f u_val{};
        uint32_t old_clip = clip_flags_;

        // --- Upper instruction (FMAC) ---
        {
            uint32_t dest = (hi >> 21) & 0xFu;
            uint32_t ft_i = (hi >> 16) & 0x1Fu;
            uint32_t fs_i = (hi >> 11) & 0x1Fu;
            uint32_t fd_i = (hi >> 6)  & 0x1Fu;
            uint32_t fn   = hi & 0x3Fu;
            auto mask_en = [&](int k) { return (dest & (8u >> k)) != 0; };
            const Vec4f& fs = vf_[fs_i];
            const Vec4f& ft = vf_[ft_i];
            auto write_fd = [&](const Vec4f& r) {
                if (fd_i != 0) { u_dst = fd_i; u_mask = dest; u_val = r; }
            };
            auto write_acc = [&](const Vec4f& r) {
                for (int k = 0; k < 4; ++k) if (mask_en(k)) vset(acc_, k, vlane(r, k));
            };

            Vec4f out{};
            if (fn < 0x3Cu) {
                if (fn <= 0x03) {
                    float b = vlane(ft, static_cast<int>(fn & 3));
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) + b);
                    write_fd(out);
                } else if (fn <= 0x07) {
                    float b = vlane(ft, static_cast<int>(fn & 3));
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) - b);
                    write_fd(out);
                } else if (fn <= 0x0B) {
                    float b = vlane(ft, static_cast<int>(fn & 3));
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(acc_, k) + vlane(fs, k) * b);
                    write_fd(out);
                } else if (fn <= 0x0F) {
                    float b = vlane(ft, static_cast<int>(fn & 3));
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(acc_, k) - vlane(fs, k) * b);
                    write_fd(out);
                } else if (fn <= 0x13) {
                    float b = vlane(ft, static_cast<int>(fn & 3));
                    for (int k = 0; k < 4; ++k) vset(out, k, std::fmax(vlane(fs, k), b));
                    write_fd(out);
                } else if (fn <= 0x17) {
                    float b = vlane(ft, static_cast<int>(fn & 3));
                    for (int k = 0; k < 4; ++k) vset(out, k, std::fmin(vlane(fs, k), b));
                    write_fd(out);
                } else if (fn <= 0x1B) {
                    float b = vlane(ft, static_cast<int>(fn & 3));
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) * b);
                    write_fd(out);
                } else if (fn == 0x1C) { // MULq
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) * q_);
                    write_fd(out);
                } else if (fn == 0x1E) { // MULi
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) * i_reg_);
                    write_fd(out);
                } else if (fn == 0x1F) { // MINIi
                    for (int k = 0; k < 4; ++k) vset(out, k, std::fmin(vlane(fs, k), i_reg_));
                    write_fd(out);
                } else if (fn == 0x20) { // ADDq
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) + q_);
                    write_fd(out);
                } else if (fn == 0x22) { // ADDi
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) + i_reg_);
                    write_fd(out);
                } else if (fn == 0x24) { // SUBq
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) - q_);
                    write_fd(out);
                } else if (fn == 0x26) { // SUBi
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) - i_reg_);
                    write_fd(out);
                } else if (fn == 0x28) { // ADD
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) + vlane(ft, k));
                    write_fd(out);
                } else if (fn == 0x29) { // MADD
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(acc_, k) + vlane(fs, k) * vlane(ft, k));
                    write_fd(out);
                } else if (fn == 0x2A) { // MUL
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) * vlane(ft, k));
                    write_fd(out);
                } else if (fn == 0x2B) { // MAX
                    for (int k = 0; k < 4; ++k) vset(out, k, std::fmax(vlane(fs, k), vlane(ft, k)));
                    write_fd(out);
                } else if (fn == 0x2C) { // SUB
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) - vlane(ft, k));
                    write_fd(out);
                } else if (fn == 0x2D) { // MSUB
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(acc_, k) - vlane(fs, k) * vlane(ft, k));
                    write_fd(out);
                } else if (fn == 0x2E) { // OPMSUB
                    out = { acc_.x - fs.y * ft.z, acc_.y - fs.z * ft.x, acc_.z - fs.x * ft.y, vf_[fd_i].w };
                    if (fd_i != 0) { u_dst = fd_i; u_mask = 0xFu; u_val = out; }
                } else if (fn == 0x2F) { // MINI
                    for (int k = 0; k < 4; ++k) vset(out, k, std::fmin(vlane(fs, k), vlane(ft, k)));
                    write_fd(out);
                }
            } else {
                uint32_t op2 = ((hi >> 6) & 0x1Fu) << 2 | (fn & 3u);
                uint32_t bc = fn & 3u;
                if (op2 <= 0x03) { // ADDAx/y/z/w
                    float b = vlane(ft, static_cast<int>(bc));
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) + b);
                    write_acc(out);
                } else if (op2 <= 0x07) { // SUBAx/y/z/w
                    float b = vlane(ft, static_cast<int>(bc));
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) - b);
                    write_acc(out);
                } else if (op2 <= 0x0B) { // MADDAx/y/z/w
                    float b = vlane(ft, static_cast<int>(bc));
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(acc_, k) + vlane(fs, k) * b);
                    write_acc(out);
                } else if (op2 <= 0x0F) { // MSUBAx/y/z/w
                    float b = vlane(ft, static_cast<int>(bc));
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(acc_, k) - vlane(fs, k) * b);
                    write_acc(out);
                } else if (op2 >= 0x10 && op2 <= 0x13) { // ITOF0/4/12/15
                    static const float kScales[4] = { 1.0f, 1.0f/16.0f, 1.0f/4096.0f, 1.0f/32768.0f };
                    if (ft_i != 0) {
                        for (int k = 0; k < 4; ++k) if (mask_en(k)) {
                            int32_t iv = static_cast<int32_t>(u32_from_f(vlane(fs, k)));
                            vset(out, k, static_cast<float>(iv) * kScales[bc]);
                        }
                        u_dst = ft_i; u_mask = dest; u_val = out;
                    }
                } else if (op2 >= 0x14 && op2 <= 0x17) { // FTOI0/4/12/15
                    static const float kScales[4] = { 1.0f, 16.0f, 4096.0f, 32768.0f };
                    if (ft_i != 0) {
                        for (int k = 0; k < 4; ++k) if (mask_en(k)) {
                            int32_t iv = static_cast<int32_t>(vlane(fs, k) * kScales[bc]);
                            vset(out, k, f_from_u32(static_cast<uint32_t>(iv)));
                        }
                        u_dst = ft_i; u_mask = dest; u_val = out;
                    }
                } else if (op2 >= 0x18 && op2 <= 0x1B) { // MULAx/y/z/w
                    float b = vlane(ft, static_cast<int>(bc));
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) * b);
                    write_acc(out);
                } else if (op2 == 0x1C) { // MULAq
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) * q_);
                    write_acc(out);
                } else if (op2 == 0x1D) { // ABS
                    if (ft_i != 0) {
                        for (int k = 0; k < 4; ++k) if (mask_en(k)) vset(out, k, std::fabs(vlane(fs, k)));
                        u_dst = ft_i; u_mask = dest; u_val = out;
                    }
                } else if (op2 == 0x1E) { // MULAi
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) * i_reg_);
                    write_acc(out);
                } else if (op2 == 0x1F) { // CLIP
                    float w_abs = std::fabs(ft.w);
                    uint32_t cf = 0;
                    if (fs.x >  w_abs) cf |= 0x01;
                    if (fs.x < -w_abs) cf |= 0x02;
                    if (fs.y >  w_abs) cf |= 0x04;
                    if (fs.y < -w_abs) cf |= 0x08;
                    if (fs.z >  w_abs) cf |= 0x10;
                    if (fs.z < -w_abs) cf |= 0x20;
                    clip_flags_ = ((clip_flags_ << 6) | cf) & 0xFFFFFFu;
                } else if (op2 == 0x28) { // ADDA
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) + vlane(ft, k));
                    write_acc(out);
                } else if (op2 == 0x29) { // MADDA
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(acc_, k) + vlane(fs, k) * vlane(ft, k));
                    write_acc(out);
                } else if (op2 == 0x2A) { // MULA
                    for (int k = 0; k < 4; ++k) vset(out, k, vlane(fs, k) * vlane(ft, k));
                    write_acc(out);
                } else if (op2 == 0x2E) { // OPMULA
                    acc_.x = fs.y * ft.z;
                    acc_.y = fs.z * ft.x;
                    acc_.z = fs.x * ft.y;
                }
            }
        }

        // --- Lower instruction (IALU / Load / Store / Branch / XGKICK) ---
        bool next_branch = false;
        uint16_t next_target = 0;

        if (i_bit) {
            i_reg_ = f_from_u32(lo);
        } else {
            uint32_t lop = (lo >> 25) & 0x7Fu;
            uint32_t dest = (lo >> 21) & 0xFu;
            uint32_t it = (lo >> 16) & 0x1Fu;
            uint32_t is = (lo >> 11) & 0x1Fu;
            uint32_t id = (lo >> 6)  & 0x1Fu;
            int32_t imm11 = static_cast<int32_t>(lo & 0x7FFu);
            if (imm11 & 0x400) imm11 -= 0x800;
            auto mask_en = [&](int k) { return (dest & (8u >> k)) != 0; };

            auto load_qw = [&](uint32_t qw_idx, uint32_t ft_reg) {
                if (ft_reg == 0) return;
                uint32_t off = (qw_idx & 0x3FFu) * 16u;
                uint32_t w4[4];
                std::memcpy(w4, vu1_mem_.data() + off, 16);
                for (int k = 0; k < 4; ++k) if (mask_en(k)) vset(vf_[ft_reg], k, f_from_u32(w4[k]));
            };
            auto store_qw = [&](uint32_t qw_idx, uint32_t fs_reg) {
                uint32_t off = (qw_idx & 0x3FFu) * 16u;
                uint32_t w4[4];
                std::memcpy(w4, vu1_mem_.data() + off, 16);
                for (int k = 0; k < 4; ++k) if (mask_en(k)) w4[k] = u32_from_f(vlane(vf_[fs_reg], k));
                std::memcpy(vu1_mem_.data() + off, w4, 16);
            };

            if (lop == 0x00) { // LQ ft, imm11(is)
                load_qw(static_cast<uint32_t>(vi_[is & 15] + imm11), it);
            } else if (lop == 0x01) { // SQ fs, imm11(it)
                store_qw(static_cast<uint32_t>(vi_[it & 15] + imm11), is);
            } else if (lop == 0x04) { // ILW it, imm11(is)
                uint32_t off = ((vi_[is & 15] + imm11) & 0x3FFu) * 16u;
                uint32_t w4[4];
                std::memcpy(w4, vu1_mem_.data() + off, 16);
                if ((it & 15) != 0) {
                    for (int k = 0; k < 4; ++k) if (mask_en(k)) { vi_[it & 15] = static_cast<uint16_t>(w4[k]); break; }
                }
            } else if (lop == 0x05) { // ISW it, imm11(is)
                uint32_t off = ((vi_[is & 15] + imm11) & 0x3FFu) * 16u;
                uint32_t w4[4];
                std::memcpy(w4, vu1_mem_.data() + off, 16);
                uint16_t val_t = vi_[it & 15];
                for (int k = 0; k < 4; ++k) if (mask_en(k)) w4[k] = (w4[k] & 0xFFFF0000u) | val_t;
                std::memcpy(vu1_mem_.data() + off, w4, 16);
            } else if (lop == 0x08) { // IADDIU
                uint32_t imm15 = (lo & 0x7FFu) | (((lo >> 21) & 0xFu) << 11);
                if ((it & 15) != 0) vi_[it & 15] = static_cast<uint16_t>(vi_[is & 15] + imm15);
            } else if (lop == 0x09) { // ISUBIU
                uint32_t imm15 = (lo & 0x7FFu) | (((lo >> 21) & 0xFu) << 11);
                if ((it & 15) != 0) vi_[it & 15] = static_cast<uint16_t>(vi_[is & 15] - imm15);
            } else if (lop == 0x10) { // FCEQ
                uint32_t imm24 = lo & 0xFFFFFFu;
                vi_[1] = (old_clip == imm24) ? 1 : 0;
            } else if (lop == 0x11) { // FCSET
                clip_flags_ = lo & 0xFFFFFFu;
            } else if (lop == 0x12) { // FCAND
                vi_[1] = ((old_clip & (lo & 0xFFFFFFu)) != 0) ? 1 : 0;
            } else if (lop == 0x13) { // FCOR
                vi_[1] = (((old_clip | (lo & 0xFFFFFFu)) & 0xFFFFFFu) == 0xFFFFFFu) ? 1 : 0;
            } else if (lop == 0x1C) { // FCGET
                if ((it & 15) != 0) vi_[it & 15] = static_cast<uint16_t>(old_clip & 0xFFFu);
            } else if (lop == 0x20) { // B
                next_branch = true;
                next_target = static_cast<uint16_t>(vu1_pc_ + 1 + imm11);
            } else if (lop == 0x21) { // BAL
                if ((it & 15) != 0) vi_[it & 15] = static_cast<uint16_t>(vu1_pc_ + 2);
                next_branch = true;
                next_target = static_cast<uint16_t>(vu1_pc_ + 1 + imm11);
            } else if (lop == 0x24) { // JR
                next_branch = true;
                next_target = vi_[is & 15];
            } else if (lop == 0x25) { // JALR
                uint16_t tgt = vi_[is & 15];
                if ((it & 15) != 0) vi_[it & 15] = static_cast<uint16_t>(vu1_pc_ + 2);
                next_branch = true;
                next_target = tgt;
            } else if (lop == 0x28) { // IBEQ
                if (vi_[it & 15] == vi_[is & 15]) { next_branch = true; next_target = static_cast<uint16_t>(vu1_pc_ + 1 + imm11); }
            } else if (lop == 0x29) { // IBNE
                if (vi_[it & 15] != vi_[is & 15]) { next_branch = true; next_target = static_cast<uint16_t>(vu1_pc_ + 1 + imm11); }
            } else if (lop == 0x2C) { // IBLTZ
                if (static_cast<int16_t>(vi_[is & 15]) < 0) { next_branch = true; next_target = static_cast<uint16_t>(vu1_pc_ + 1 + imm11); }
            } else if (lop == 0x2D) { // IBGTZ
                if (static_cast<int16_t>(vi_[is & 15]) > 0) { next_branch = true; next_target = static_cast<uint16_t>(vu1_pc_ + 1 + imm11); }
            } else if (lop == 0x2E) { // IBLEZ
                if (static_cast<int16_t>(vi_[is & 15]) <= 0) { next_branch = true; next_target = static_cast<uint16_t>(vu1_pc_ + 1 + imm11); }
            } else if (lop == 0x2F) { // IBGEZ
                if (static_cast<int16_t>(vi_[is & 15]) >= 0) { next_branch = true; next_target = static_cast<uint16_t>(vu1_pc_ + 1 + imm11); }
            } else if (lop == 0x40) { // Lower Special
                uint32_t fn = lo & 0x3Fu;
                if (fn == 0x30) { // IADD
                    if ((id & 15) != 0) vi_[id & 15] = static_cast<uint16_t>(vi_[is & 15] + vi_[it & 15]);
                } else if (fn == 0x31) { // ISUB
                    if ((id & 15) != 0) vi_[id & 15] = static_cast<uint16_t>(vi_[is & 15] - vi_[it & 15]);
                } else if (fn == 0x32) { // IADDI
                    int32_t imm5 = static_cast<int32_t>(id & 0x1Fu);
                    if (imm5 & 0x10) imm5 -= 0x20;
                    if ((it & 15) != 0) vi_[it & 15] = static_cast<uint16_t>(vi_[is & 15] + imm5);
                } else if (fn == 0x34) { // IAND
                    if ((id & 15) != 0) vi_[id & 15] = vi_[is & 15] & vi_[it & 15];
                } else if (fn == 0x35) { // IOR
                    if ((id & 15) != 0) vi_[id & 15] = vi_[is & 15] | vi_[it & 15];
                } else if (fn >= 0x3Cu) {
                    uint32_t op2 = (((lo >> 6) & 0x1Fu) << 2) | (fn & 3u);
                    if (op2 == 0x30) { // MOVE
                        if (it != 0) {
                            Vec4f r = vf_[is];
                            for (int k = 0; k < 4; ++k) if (mask_en(k)) vset(vf_[it], k, vlane(r, k));
                        }
                    } else if (op2 == 0x31) { // MR32
                        if (it != 0) {
                            Vec4f r{ vf_[is].y, vf_[is].z, vf_[is].w, vf_[is].x };
                            for (int k = 0; k < 4; ++k) if (mask_en(k)) vset(vf_[it], k, vlane(r, k));
                        }
                    } else if (op2 == 0x34) { // LQI
                        uint16_t addr = vi_[is & 15];
                        load_qw(addr, it);
                        if ((is & 15) != 0) vi_[is & 15] = static_cast<uint16_t>(addr + 1);
                    } else if (op2 == 0x35) { // SQI
                        uint16_t addr = vi_[it & 15];
                        store_qw(addr, is);
                        if ((it & 15) != 0) vi_[it & 15] = static_cast<uint16_t>(addr + 1);
                    } else if (op2 == 0x36) { // LQD
                        uint16_t na = static_cast<uint16_t>(vi_[is & 15] - 1);
                        if ((is & 15) != 0) vi_[is & 15] = na;
                        load_qw(na, it);
                    } else if (op2 == 0x37) { // SQD
                        uint16_t na = static_cast<uint16_t>(vi_[it & 15] - 1);
                        if ((it & 15) != 0) vi_[it & 15] = na;
                        store_qw(na, is);
                    } else if (op2 == 0x38) { // DIV
                        int fsf = static_cast<int>((lo >> 21) & 3u);
                        int ftf = static_cast<int>((lo >> 23) & 3u);
                        float d = vlane(vf_[it], ftf);
                        q_ = (d != 0.0f) ? (vlane(vf_[is], fsf) / d) : 0.0f;
                    } else if (op2 == 0x39) { // SQRT
                        int ftf = static_cast<int>((lo >> 23) & 3u);
                        q_ = std::sqrt(std::fabs(vlane(vf_[it], ftf)));
                    } else if (op2 == 0x3A) { // RSQRT
                        int fsf = static_cast<int>((lo >> 21) & 3u);
                        int ftf = static_cast<int>((lo >> 23) & 3u);
                        float d = std::sqrt(std::fabs(vlane(vf_[it], ftf)));
                        q_ = (d != 0.0f) ? (vlane(vf_[is], fsf) / d) : 0.0f;
                    } else if (op2 == 0x3C) { // MTIR
                        int fsf = static_cast<int>((lo >> 21) & 3u);
                        if ((it & 15) != 0) vi_[it & 15] = static_cast<uint16_t>(u32_from_f(vlane(vf_[is], fsf)));
                    } else if (op2 == 0x3D) { // MFIR
                        if (it != 0) {
                            float v = f_from_u32(static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(vi_[is & 15]))));
                            for (int k = 0; k < 4; ++k) if (mask_en(k)) vset(vf_[it], k, v);
                        }
                    } else if (op2 == 0x3E) { // ILWR it, (is)
                        uint32_t off = (vi_[is & 15] & 0x3FFu) * 16u;
                        uint32_t w4[4];
                        std::memcpy(w4, vu1_mem_.data() + off, 16);
                        if ((it & 15) != 0) {
                            for (int k = 0; k < 4; ++k) if (mask_en(k)) { vi_[it & 15] = static_cast<uint16_t>(w4[k]); break; }
                        }
                    } else if (op2 == 0x3F) { // ISWR it, (is)
                        uint32_t off = (vi_[is & 15] & 0x3FFu) * 16u;
                        uint32_t w4[4];
                        std::memcpy(w4, vu1_mem_.data() + off, 16);
                        uint16_t val_t = vi_[it & 15];
                        for (int k = 0; k < 4; ++k) if (mask_en(k)) w4[k] = (w4[k] & 0xFFFF0000u) | val_t;
                        std::memcpy(vu1_mem_.data() + off, w4, 16);
                    } else if (op2 == 0x64) { // MFP ft, P
                        if (it != 0) {
                            for (int k = 0; k < 4; ++k) if (mask_en(k)) vset(vf_[it], k, p_);
                        }
                    } else if (op2 == 0x68) { // XTOP
                        if ((it & 15) != 0) vi_[it & 15] = xtop_;
                    } else if (op2 == 0x69) { // XITOP
                        if ((it & 15) != 0) vi_[it & 15] = xitop_;
                    } else if (op2 == 0x6C) { // XGKICK
                        vu1_xgkick(vi_[is & 15]);
                    } else if (op2 == 0x76) { // ERCPR P, fs.fsf
                        int fsf = static_cast<int>((lo >> 21) & 3u);
                        float d = vlane(vf_[is], fsf);
                        p_ = (d != 0.0f) ? (1.0f / d) : 0.0f;
                    } else if (op2 == 0x7B) { // WAITP
                        // Synchronous EFU execution
                    }
                }
            }
        }

        // Commit deferred Upper VF write
        if (u_dst != 0) {
            for (int k = 0; k < 4; ++k) {
                if (u_mask & (8u >> k)) vset(vf_[u_dst], k, vlane(u_val, k));
            }
        }

        // Advance PC (applying delayed branch or E-bit stop)
        if (end_pending) {
            vu1_pc_ = static_cast<uint16_t>((vu1_pc_ + 1) & 0x7FFu);
            break;
        }
        if (branch_pending) {
            vu1_pc_ = branch_target & 0x7FFu;
            branch_pending = false;
        } else {
            vu1_pc_ = static_cast<uint16_t>((vu1_pc_ + 1) & 0x7FFu);
        }

        if (next_branch) {
            branch_pending = true;
            branch_target = next_target;
        }
        if (e_bit) {
            end_pending = true;
        }
    }
}

} // namespace bfe
