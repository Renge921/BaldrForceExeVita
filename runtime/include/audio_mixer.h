#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace bfe {

struct AudioStats {
    uint64_t adx_starts = 0;
    uint64_t se_plays = 0;
    uint64_t voice_plays = 0;
    uint64_t frames_mixed = 0;
    uint64_t nonzero_samples = 0;
};

// CRI ADX (v3/v4) & AHX (encoding 0x10) streaming software decoder
struct AdxStream {
    bool active = false;
    bool paused = false;
    bool loop_enabled = false;
    bool is_pcm = false;
    int  channels = 1;
    int  sample_rate = 24000;
    uint32_t data_offset = 0;
    uint32_t total_samples = 0;
    uint32_t loop_start = 0;
    uint32_t loop_end = 0;
    int32_t  coef1 = 0;
    int32_t  coef2 = 0;
    float    volume = 1.0f;
    float    pan = 0.0f; // -1.0 (L) .. +1.0 (R)

    std::vector<uint8_t> data;
    std::vector<int16_t> decoded_pcm;
    size_t   pcm_pos = 0;
    uint32_t cur_block = 0;
    int      cur_sample_in_block = 32;
    uint32_t samples_decoded = 0;
    int16_t  block_pcm[2][32] = {};
    int32_t  hist1[2] = { 0, 0 };
    int32_t  hist2[2] = { 0, 0 };
    double   resample_pos = 0.0;
    int16_t  prev_l = 0, prev_r = 0;
    int16_t  curr_l = 0, curr_r = 0;

    bool init_from_memory(std::vector<uint8_t>&& raw);
    bool init_from_pcm(std::vector<int16_t>&& pcm, int sr, int ch);
    void release_buffers();
    bool decode_next_sample(int16_t& out_l, int16_t& out_r);
    void decode_next_block();
};

// One-shot PCM / VAG voice channel
struct PcmVoice {
    bool active = false;
    bool is_voice_stream = false;
    int  voice_id = -1; // PS2 SPU2 voice channel (0..47) when triggered via CStream
    int  channels = 1;
    int  sample_rate = 22050;
    float volume = 1.0f;
    float pan = 0.0f;
    double pos = 0.0;
    const int16_t* pcm_ptr = nullptr;
    size_t pcm_len = 0;
    std::vector<int16_t> pcm;
};

struct SeEntry {
    uint32_t offset = 0;
    uint32_t size = 0;
    uint32_t sample_rate = 22050;
    uint32_t flags = 0;
};

// Platform-independent 48 kHz stereo 16-bit software mixer with SDL2/Vita Audio output
// (and optional headless WAV capture for automated verification).
class AudioMixer {
public:
    static constexpr int OUTPUT_RATE = 48000;

    AudioMixer() = default;
    ~AudioMixer();

    bool init(bool enable_sdl_audio, const std::string& dump_wav_path = "");
    void shutdown();

    // Mix N stereo frames (called by SDL2 audio callback or on VSync in headless mode)
    void mix_frames(int16_t* out_interleaved, size_t num_frames);
    void step_headless_frame(); // Mix 1/60s (735 frames) when SDL audio device is not open

    // --- System 1 & 3: CRI AFS / ADX (BGM, VSE, and decompressed VOICE ADX in memory) ---
    bool load_afs_partition(int ptid, const std::string& afs_path, uint64_t base_offset = 0);
    bool adxt_start_afs(uint32_t handle, int ptid, int fid);
    bool adxt_start_file(uint32_t handle, const std::string& path,
                         uint64_t base_offset = 0, uint64_t max_size = 0);
    bool adxt_start_mem(uint32_t handle, const uint8_t* adx_data, size_t max_bytes);
    void adxt_stop(uint32_t handle);
    void adxt_destroy(uint32_t handle);
    void adxt_pause(uint32_t handle, bool paused);
    void adxt_set_vol(uint32_t handle, int vol_db10);
    void adxt_set_pan(uint32_t handle, int pan);
    int  adxt_get_stat(uint32_t handle) const;
    size_t adxt_stream_count() const;
    size_t adxt_allocated_bytes() const;

    // --- System 2: PS2 VAG ADPCM (SE.MSH / SE.MSB) ---
    bool load_se_bank(const std::string& msh_path, const std::string& msb_path);
    bool load_se_bank_memory(const std::vector<uint8_t>& msh, std::vector<uint8_t>&& msb);
    void play_se(int se_id, float volume = 1.0f, float pan = 0.0f,
                 int voice_id = -1, int sample_rate_override = 0);
    void play_vag_buffer(const uint8_t* vag_data, size_t vag_size, int sample_rate,
                         float volume = 1.0f, float pan = 0.0f, bool is_voice = false,
                         int voice_id = -1);
    void stop_se_voice(int voice_id);
    void stop_all_se();

    // --- System 3: Character Voice PCM / VAG ---
    void play_voice_pcm(std::vector<int16_t>&& pcm, int channels, int sample_rate, float volume = 1.0f);
    void stop_voice();
    bool is_voice_playing() const;

    // --- System 4: Streaming Movie PCM (48 kHz stereo interleaved, for .PSS movies) ---
    void push_movie_pcm(const int16_t* interleaved_stereo, size_t num_frames);
    void clear_movie_pcm();
    size_t movie_pcm_queued_frames() const;

    // Static utility: decode PS2 SPU2 VAG ADPCM (16-byte blocks -> 28 samples/block)
    static void decode_vag_adpcm(const uint8_t* src, size_t src_bytes, std::vector<int16_t>& out_pcm);
    // Static utility: decode CRI AHX (encoding=0x10, MPEG-2 Audio Layer II mono)
    static bool decode_ahx(const uint8_t* data, size_t size,
                           std::vector<int16_t>& out_pcm,
                           int& out_sample_rate, int& out_channels);

    AudioStats stats() const;
    bool sdl_audio_active() const { return sdl_dev_ != 0 || vita_audio_running_.load(); }

private:
    struct AfsArchive {
        std::string path;
        uint64_t base_offset = 0;
        std::vector<std::pair<uint32_t, uint32_t>> entries; // (offset, size)
    };

    mutable std::mutex mtx_;
    uint32_t sdl_dev_ = 0;
    std::atomic<bool> vita_audio_running_{false};
    std::atomic<bool> vita_audio_stop_{false};
    std::thread vita_audio_thread_;
    std::string dump_wav_path_;
    std::vector<int16_t> wav_capture_;
    AudioStats stats_{};

    std::unordered_map<int, AfsArchive> afs_partitions_;
    std::unordered_map<uint32_t, AdxStream> adx_streams_;
    std::vector<SeEntry> se_entries_;
    std::vector<uint8_t> se_msb_;
    std::vector<std::vector<int16_t>> se_pcm_cache_;
    std::vector<uint8_t> se_pcm_decoded_;
    std::vector<PcmVoice> voices_;

    // Ring buffer for streaming 48kHz stereo movie PCM (capacity: ~2 seconds = 96,000 stereo frames)
    static constexpr size_t kMovieRingFrames = 96000;
    std::vector<int16_t> movie_ring_;
    size_t movie_ring_r_ = 0;
    size_t movie_ring_w_ = 0;
    size_t movie_ring_count_ = 0;

    void write_wav_file();
};

} // namespace bfe
