#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#if defined(__vita__)
#include <psp2/kernel/threadmgr.h>
#else
#include <condition_variable>
#include <mutex>
#include <thread>
#endif

namespace bfe {

// Self-contained MPEG-2 Video (ISO/IEC 13818-2 Main Profile, YUV 4:2:0, Frame Picture, I/P/B)
// software decoder with 2-core parallel slice decoding, integer IDCT with DC-only fast path,
// and NEON-accelerated parallel YUV420->RGBA8 conversion.
class Mpeg2Decoder {
public:
    using FrameCallback = std::function<void(const uint32_t* rgba8, int width, int height)>;
    using YuvFrameCallback = std::function<void(const uint8_t* y, const uint8_t* cb, const uint8_t* cr,
                                                int width, int height, bool interlaced, bool top_field_first)>;

    Mpeg2Decoder();
    ~Mpeg2Decoder();
    Mpeg2Decoder(const Mpeg2Decoder&) = delete;
    Mpeg2Decoder& operator=(const Mpeg2Decoder&) = delete;

    void reset();

    // Feed Elementary Stream (0xE0) bytes; invokes cb for each decoded frame in display order.
    // Returns number of frames output during this call.
    int decode_es(const uint8_t* data, size_t size, const FrameCallback& cb);

    // Zero-RGBA-copy variant: outputs YUV 4:2:0 planes directly so a render thread (e.g. Vita Core 1)
    // can perform YUV->RGBA conversion directly into GPU texture memory in parallel with decoding.
    int decode_es_yuv(const uint8_t* data, size_t size, const YuvFrameCallback& cb);

    // Flush the last buffered reference (I/P) frame at end of stream.
    void flush(const FrameCallback& cb);
    void flush_yuv(const YuvFrameCallback& cb);

    // NEON-accelerated BT.601 YUV 4:2:0 -> RGBA8 (ABGR little-endian) conversion for a row range.
    static void yuv420_to_rgba8_rows(const uint8_t* y_plane, const uint8_t* cb_plane, const uint8_t* cr_plane,
                                     int w, int y_begin, int y_end, uint32_t* out_rgba);

    // NEON-accelerated BT.601 YUV 4:2:0 -> separated Top (even rows) & Bottom (odd rows) field RGBA8 buffers
    // (each w x (h/2)) for 60 fields/sec Bob deinterlacing without combing artifacts.
    static void yuv420_to_rgba8_fields(const uint8_t* y_plane, const uint8_t* cb_plane, const uint8_t* cr_plane,
                                       int w, int h, uint32_t* out_top_rgba, uint32_t* out_bot_rgba);

    int width() const { return width_; }
    int height() const { return height_; }
    double fps() const { return fps_; }

private:
    struct PlaneBuf {
        std::vector<uint8_t> y;
        std::vector<uint8_t> cb;
        std::vector<uint8_t> cr;
        bool valid = false;
        bool interlaced = false;
        bool top_field_first = true;
    };

    struct SliceJob {
        uint8_t code = 0;
        size_t  offset = 0;
        size_t  length = 0;
    };

    enum class WorkerTask : int {
        NONE = 0,
        SLICES = 1,
        YUV_TO_RGBA = 2
    };

    // Sequence parameters
    int width_ = 0;
    int height_ = 0;
    int mb_w_ = 0;
    int mb_h_ = 0;
    double fps_ = 29.97;
    bool is_mpeg2_ = false;
    bool progressive_seq_ = false;
    uint8_t intra_qmat_[64] = {};
    uint8_t non_intra_qmat_[64] = {};

    // Picture parameters
    int pic_type_ = 0; // 1=I, 2=P, 3=B
    int f_code_[2][2] = {{1, 1}, {1, 1}};
    int intra_dc_prec_ = 0;
    int pic_struct_ = 3;
    int top_field_first_ = 1;
    int frame_pred_frame_dct_ = 1;
    int concealment_mv_ = 0;
    int q_scale_type_ = 0;
    int intra_vlc_format_ = 0;
    int alternate_scan_ = 0;
    int progressive_frame_ = 1;
    bool in_picture_ = false;
    bool pic_has_slices_ = false;

    // Reference & current YUV 4:2:0 frame buffers
    PlaneBuf ref_fwd_;
    PlaneBuf ref_bwd_;
    PlaneBuf cur_frame_;
    std::vector<uint32_t> rgba_buf_;

    // Elementary stream accumulation buffer with read cursor (avoids per-unit memmove)
    std::vector<uint8_t> es_buf_;
    size_t es_pos_ = 0;

    // Per-picture slice batching for 2-core parallel decode
    std::vector<uint8_t>  slice_pool_;
    std::vector<SliceJob> pending_slices_;

    // Dedicated worker thread (Vita Core 2 / host thread)
    bool worker_started_ = false;
    std::atomic<bool> worker_quit_{false};
    WorkerTask worker_task_ = WorkerTask::NONE;
    size_t worker_slice_begin_ = 0;
    size_t worker_slice_end_ = 0;
    const PlaneBuf* worker_yuv_src_ = nullptr;
    int worker_yuv_y0_ = 0;
    int worker_yuv_y1_ = 0;

#if defined(__vita__)
    SceUID worker_tid_ = -1;
    SceUID work_sema_ = -1;
    SceUID done_sema_ = -1;
    static int vita_worker_entry(SceSize args, void* argp);
#else
    std::thread worker_thread_;
    std::mutex worker_mtx_;
    std::condition_variable worker_cv_;
    bool worker_has_job_ = false;
    bool worker_job_done_ = false;
#endif

    void start_worker();
    void stop_worker();
    void run_worker_job();
    void dispatch_worker(WorkerTask task);
    void wait_worker();

    void alloc_frames(int w, int h);
    void emit_frame(const PlaneBuf& fb, const FrameCallback& cb, const YuvFrameCallback& yuv_cb);
    void finish_current_picture(const FrameCallback& cb, const YuvFrameCallback& yuv_cb);
    int  decode_es_impl(const uint8_t* data, size_t size, const FrameCallback& cb, const YuvFrameCallback& yuv_cb);

    void parse_sequence_header(const uint8_t* p, size_t len);
    void parse_extension(const uint8_t* p, size_t len);
    void parse_picture_header(const uint8_t* p, size_t len, const FrameCallback& cb, const YuvFrameCallback& yuv_cb);
    void decode_slice(const uint8_t* p, size_t len, uint8_t slice_code);
};

} // namespace bfe
