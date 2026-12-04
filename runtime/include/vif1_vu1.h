#pragma once

#include "cpu_context.h"
#include "gs_state.h"
#include <atomic>
#include <cstdint>
#include <vector>
#if defined(__vita__)
#include <psp2/types.h>
#else
#include <condition_variable>
#include <mutex>
#include <thread>
#endif

namespace bfe {

class EeMemory;

struct DmaChannelState {
    uint32_t chcr = 0;
    uint32_t madr = 0;
    uint32_t qwc  = 0;
    uint32_t tadr = 0;
    uint32_t asr0 = 0;
    uint32_t asr1 = 0;
    uint32_t sadr = 0;
};

struct Vif1Stats {
    uint64_t dma_vif1_kicks = 0;
    uint64_t dma_gif_kicks = 0;
    uint64_t dma_copy_bytes = 0;
    uint64_t vif_direct_calls = 0;
    uint64_t vif_unpack_calls = 0;
    uint64_t vu1_mscal_calls = 0;
    uint64_t vu1_xgkick_calls = 0;
    uint64_t vu1_fast_clut = 0;
    uint64_t vu1_fast_2d = 0;
    uint64_t vu1_fast_col_merged = 0;
    uint64_t vu1_interp_calls = 0;
    uint64_t vu1_interp_steps = 0;
    uint64_t time_dma_us = 0;
    uint64_t time_dma_wait_us = 0;
};

// DMA Ch.1 (VIF1) & Ch.2 (GIF) engine, VIF1 command parser, and VU1 microcode executor.
class Vif1Vu1 {
public:
    static constexpr size_t VU1_CODE_SIZE = 16u * 1024u; // 16 KB (2048 x 64-bit insns)
    static constexpr size_t VU1_MEM_SIZE  = 16u * 1024u; // 16 KB (1024 x 128-bit qwords)

    Vif1Vu1();
    ~Vif1Vu1();
    void reset();

    void attach(EeMemory* mem, GsState* gs) { mem_ = mem; gs_ = gs; }

    // Async DMA Ch.1 worker (Core 2 on PS Vita, std::thread on Linux) so EE (Core 0)
    // overlaps next-frame logic with current-frame VIF1/VU1/GS DMA chain execution.
    void start_async_worker();
    void stop_async_worker();
    void wait_dma_idle() const;

    // Called by EeMemory::write_mmio32 for 0x10009000 (Ch.1 VIF1) and 0x1000A000 (Ch.2 GIF)
    void write_dma_reg(int ch, uint32_t reg_off, uint32_t val);
    uint32_t read_dma_reg(int ch, uint32_t reg_off) const;

    // Direct entry for feeding a VIF1 packet stream (in 32-bit words)
    void process_vif1_words(const uint32_t* words, size_t count);

    const Vif1Stats& stats() const { return stats_; }
    void set_widescreen_width(float w) { widescreen_virt_w_ = (w > 640.0f) ? w : 640.0f; }

private:
    EeMemory* mem_ = nullptr;
    GsState*  gs_  = nullptr;
    float     widescreen_virt_w_ = 640.0f;

    DmaChannelState ch1_{}; // VIF1 (0x10009000)
    DmaChannelState ch2_{}; // GIF  (0x1000A000)
    DmaChannelState ch8_{}; // fromSPR (0x1000D000)
    DmaChannelState ch9_{}; // toSPR   (0x1000D400)
    Vif1Stats stats_{};

    // VIF1 registers
    uint32_t vif_cycle_cl_ = 1;
    uint32_t vif_cycle_wl_ = 1;
    uint32_t vif_offset_   = 0;
    uint32_t vif_base_     = 0;
    uint32_t vif_tops_     = 0;
    uint32_t vif_itops_    = 0;
    uint32_t vif_mode_     = 0;
    uint32_t vif_mask_     = 0;
    uint32_t vif_row_[4]   = { 0, 0, 0, 0 };
    uint32_t vif_col_[4]   = { 0, 0, 0, 0 };

    // VIF1 streaming state (allows zero-copy DMA chain execution without merging into dma_stream_)
    uint32_t vif_direct_rem_words_ = 0;
    uint32_t vif_direct_tail_len_  = 0;
    uint32_t vif_direct_tail_[4]   = { 0, 0, 0, 0 };
    uint32_t vif_mpg_rem_words_    = 0;
    uint32_t vif_mpg_dst_byte_     = 0;
    uint32_t vif_stmask_rem_       = 0;
    uint32_t vif_strow_rem_        = 0;
    uint32_t vif_stcol_rem_        = 0;
    uint32_t vif_unpack_rem_words_ = 0;
    uint32_t vif_unpack_cmd_       = 0;
    uint32_t vif_unpack_num_       = 0;
    uint32_t vif_unpack_imm_       = 0;
    std::vector<uint32_t> vif_unpack_buf_;

    // VU1 memory & register file
    std::vector<uint8_t> vu1_code_;
    std::vector<uint8_t> vu1_mem_;
    bool h3d_ucode_checked_ = false;
    bool h3d_ucode_match_   = false;

    Vec4f    vf_[32]{};
    uint16_t vi_[16]{};
    Vec4f    acc_{};
    float    q_ = 1.0f;
    float    p_ = 0.0f;
    float    i_reg_ = 0.0f;
    uint32_t clip_flags_ = 0;
    uint16_t mac_flags_ = 0;
    uint16_t status_flags_ = 0;
    uint16_t xtop_ = 0;
    uint16_t xitop_ = 0;
    uint16_t vu1_pc_ = 0;

    void execute_dma_channel(int ch, DmaChannelState& state);
    void feed_channel_data(int ch, uint32_t addr, uint32_t qwc);
    void feed_direct_words(const uint32_t* words, size_t n_words);
    void finish_vif_unpack(uint32_t cmd, uint32_t num, uint32_t imm,
                           const uint32_t* words, size_t avail_words);
    void execute_vu1(uint16_t start_pc);
    void vu1_xgkick(uint16_t qword_addr);

    // Async DMA Ch.1 worker state
    bool async_enabled_ = false;
    bool async_stop_ = false;
    mutable std::atomic<bool> dma_in_flight_{false};
    DmaChannelState async_job_{};
    mutable Vif1Stats* stats_mut_ = &stats_;
#if defined(__vita__)
    SceUID dma_tid_ = -1;
    SceUID dma_kick_sema_ = -1;
    SceUID dma_done_sema_ = -1;
    static int dma_worker_entry(SceSize args, void* argp);
#else
    std::thread dma_thread_;
    mutable std::mutex dma_mtx_;
    mutable std::condition_variable dma_cv_;
    bool dma_has_job_ = false;
    void dma_worker_loop();
#endif
};

} // namespace bfe
