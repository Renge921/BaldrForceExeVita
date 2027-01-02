#include "audio_mixer.h"
#include "disc_fs.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

#if defined(BFE_ENABLE_GL) && BFE_ENABLE_GL
#include <SDL2/SDL.h>
#endif
#if defined(__vita__)
#include <psp2/audioout.h>
#include <psp2/kernel/threadmgr.h>
#endif

namespace bfe {

namespace {

inline uint16_t rd_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline uint32_t rd_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

inline int16_t clamp16(int32_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return static_cast<int16_t>(v);
}

#if defined(BFE_ENABLE_GL) && BFE_ENABLE_GL
void sdl_audio_callback(void* userdata, Uint8* stream, int len) {
    auto* mixer = static_cast<AudioMixer*>(userdata);
    size_t frames = static_cast<size_t>(len) / (2u * sizeof(int16_t));
    mixer->mix_frames(reinterpret_cast<int16_t*>(stream), frames);
}
#endif

} // namespace

// ============================================================================
// CRI ADX (v3/v4) Software Decoder
// ============================================================================

void AdxStream::release_buffers() {
    std::vector<uint8_t>().swap(data);
    std::vector<int16_t>().swap(decoded_pcm);
    pcm_pos = 0;
    cur_block = 0;
    cur_sample_in_block = 32;
    samples_decoded = 0;
}

bool AdxStream::init_from_pcm(std::vector<int16_t>&& pcm, int sr, int ch) {
    if (pcm.empty() || sr <= 0 || ch < 1 || ch > 2) return false;
    is_pcm = true;
    channels = ch;
    sample_rate = sr;
    total_samples = static_cast<uint32_t>(pcm.size() / static_cast<size_t>(ch));
    loop_enabled = false;
    loop_start = 0;
    loop_end = total_samples;
    decoded_pcm = std::move(pcm);
    std::vector<uint8_t>().swap(data);
    pcm_pos = 0;
    samples_decoded = 0;
    resample_pos = 0.0;
    prev_l = prev_r = curr_l = curr_r = 0;
    paused = false;
    active = true;
    return true;
}

bool AdxStream::init_from_memory(std::vector<uint8_t>&& raw) {
    if (raw.size() < 32 || rd_be16(raw.data()) != 0x8000u) {
        return false;
    }
    uint16_t copyright_off = rd_be16(raw.data() + 2);
    data_offset = static_cast<uint32_t>(copyright_off) + 4u;
    if (data_offset >= raw.size()) return false;

    uint8_t encoding   = raw[4];
    uint8_t block_size = raw[5];
    uint8_t bitdepth   = raw[6];
    channels           = raw[7];
    sample_rate        = static_cast<int>(rd_be32(raw.data() + 8));
    total_samples      = rd_be32(raw.data() + 12);
    uint16_t hp_freq   = rd_be16(raw.data() + 16);
    uint8_t  version   = raw[18];

    if (encoding == 0x10) {
        std::vector<int16_t> pcm;
        int sr = 0;
        int ch = 0;
        if (!AudioMixer::decode_ahx(raw.data(), raw.size(), pcm, sr, ch) || pcm.empty()) {
            return false;
        }
        return init_from_pcm(std::move(pcm), sr, ch);
    }

    if (encoding != 3 || block_size != 18 || bitdepth != 4 || (channels != 1 && channels != 2) || sample_rate <= 0) {
        return false;
    }
    is_pcm = false;
    std::vector<int16_t>().swap(decoded_pcm);
    pcm_pos = 0;

    // Compute 2nd-order IIR filter coefficients from highpass cutoff frequency
    constexpr double kPi = 3.14159265358979323846;
    double a = std::sqrt(2.0) - std::cos(2.0 * kPi * static_cast<double>(hp_freq) / static_cast<double>(sample_rate));
    double b = std::sqrt(2.0) - 1.0;
    double c = (a - std::sqrt(std::max(0.0, (a + b) * (a - b)))) / b;
    coef1 = static_cast<int32_t>(std::floor(2.0 * c * 4096.0));
    coef2 = static_cast<int32_t>(std::floor(-(c * c) * 4096.0));

    // Loop metadata
    loop_enabled = false;
    loop_start = 0;
    loop_end = total_samples;
    if (version == 3 && data_offset >= 40 && raw.size() >= 40) {
        if (rd_be32(raw.data() + 24) != 0) {
            loop_enabled = true;
            loop_start = rd_be32(raw.data() + 28);
            loop_end   = rd_be32(raw.data() + 36);
        }
    } else if (version == 4 && data_offset >= 52 && raw.size() >= 52) {
        if (rd_be32(raw.data() + 36) != 0) {
            loop_enabled = true;
            loop_start = rd_be32(raw.data() + 40);
            loop_end   = rd_be32(raw.data() + 48);
        }
    }
    if (loop_end == 0 || loop_end > total_samples) loop_end = total_samples;

    data = std::move(raw);
    cur_block = 0;
    cur_sample_in_block = 32;
    samples_decoded = 0;
    hist1[0] = hist1[1] = 0;
    hist2[0] = hist2[1] = 0;
    resample_pos = 0.0;
    prev_l = prev_r = curr_l = curr_r = 0;
    paused = false;
    active = true;
    return true;
}

void AdxStream::decode_next_block() {
    size_t frame_bytes = static_cast<size_t>(channels) * 18u;
    size_t off = static_cast<size_t>(data_offset) + static_cast<size_t>(cur_block) * frame_bytes;
    if (off + frame_bytes > data.size() || samples_decoded >= total_samples) {
        if (loop_enabled && loop_start < loop_end) {
            cur_block = loop_start / 32u;
            samples_decoded = cur_block * 32u;
            hist1[0] = hist1[1] = 0;
            hist2[0] = hist2[1] = 0;
            off = static_cast<size_t>(data_offset) + static_cast<size_t>(cur_block) * frame_bytes;
            if (off + frame_bytes > data.size()) {
                active = false;
                return;
            }
        } else {
            active = false;
            return;
        }
    }

    for (int ch = 0; ch < channels; ++ch) {
        const uint8_t* blk = data.data() + off + static_cast<size_t>(ch) * 18u;
        int32_t scale = static_cast<int32_t>(rd_be16(blk)) + 1;
        int32_t s1 = hist1[ch];
        int32_t s2 = hist2[ch];
        for (int i = 0; i < 16; ++i) {
            uint8_t byte = blk[2 + i];
            int32_t n0 = (byte >> 4) & 0x0F;
            int32_t n1 = byte & 0x0F;
            if (n0 >= 8) n0 -= 16;
            if (n1 >= 8) n1 -= 16;

            int32_t pred0 = (coef1 * s1 + coef2 * s2) >> 12;
            int32_t d0 = clamp16(n0 * scale + pred0);
            s2 = s1; s1 = d0;
            block_pcm[ch][i * 2] = static_cast<int16_t>(d0);

            int32_t pred1 = (coef1 * s1 + coef2 * s2) >> 12;
            int32_t d1 = clamp16(n1 * scale + pred1);
            s2 = s1; s1 = d1;
            block_pcm[ch][i * 2 + 1] = static_cast<int16_t>(d1);
        }
        hist1[ch] = s1;
        hist2[ch] = s2;
    }

    ++cur_block;
    cur_sample_in_block = 0;
}

bool AdxStream::decode_next_sample(int16_t& out_l, int16_t& out_r) {
    if (!active || paused) return false;
    if (is_pcm) {
        if (pcm_pos + static_cast<size_t>(channels) > decoded_pcm.size()) {
            active = false;
            return false;
        }
        out_l = decoded_pcm[pcm_pos];
        out_r = (channels == 2) ? decoded_pcm[pcm_pos + 1] : out_l;
        pcm_pos += static_cast<size_t>(channels);
        ++samples_decoded;
        return true;
    }
    if (loop_enabled && samples_decoded >= loop_end) {
        cur_block = loop_start / 32u;
        samples_decoded = cur_block * 32u;
        cur_sample_in_block = 32;
        hist1[0] = hist1[1] = 0;
        hist2[0] = hist2[1] = 0;
    }
    if (cur_sample_in_block >= 32) {
        decode_next_block();
        if (!active) return false;
    }
    out_l = block_pcm[0][cur_sample_in_block];
    out_r = (channels == 2) ? block_pcm[1][cur_sample_in_block] : out_l;
    ++cur_sample_in_block;
    ++samples_decoded;
    return true;
}

// ============================================================================
// PS2 SPU2 VAG ADPCM Decoder (16 bytes -> 28 samples)
// ============================================================================

void AudioMixer::decode_vag_adpcm(const uint8_t* src, size_t src_bytes, std::vector<int16_t>& out_pcm) {
    static constexpr float kCoef[5][2] = {
        {  0.0f,           0.0f         },
        {  60.0f / 64.0f,  0.0f         },
        { 115.0f / 64.0f, -52.0f / 64.0f },
        {  98.0f / 64.0f, -55.0f / 64.0f },
        { 122.0f / 64.0f, -60.0f / 64.0f },
    };

    size_t n_blocks = src_bytes / 16u;
    out_pcm.clear();
    out_pcm.reserve(n_blocks * 28u);

    float s1 = 0.0f, s2 = 0.0f;
    for (size_t b = 0; b < n_blocks; ++b) {
        const uint8_t* blk = src + b * 16u;
        uint8_t shift_pred = blk[0];
        uint8_t flags      = blk[1];
        if (flags == 7) break; // End-of-stream marker

        int shift = shift_pred & 0x0F;
        if (shift > 12) shift = 9;
        int pred = (shift_pred >> 4) & 0x0F;
        if (pred > 4) pred = 0;
        const float c0 = kCoef[pred][0];
        const float c1 = kCoef[pred][1];
        const float inv_shift = 1.0f / static_cast<float>(1 << shift);

        for (int i = 0; i < 14; ++i) {
            uint8_t byte = blk[2 + i];
            int nibs[2] = { byte & 0x0F, (byte >> 4) & 0x0F };
            for (int k = 0; k < 2; ++k) {
                int32_t d = nibs[k];
                if (d >= 8) d -= 16;
                float sample = static_cast<float>(d << 12) * inv_shift + s1 * c0 + s2 * c1;
                s2 = s1;
                s1 = sample;
                out_pcm.push_back(clamp16(static_cast<int32_t>(std::lrintf(sample))));
            }
        }
        if (flags == 1) break; // Loop end / one-shot end
    }
}

// ============================================================================
// AudioMixer Core + SDL2 Audio Output
// ============================================================================

AudioMixer::~AudioMixer() {
    shutdown();
}

bool AudioMixer::init(bool enable_sdl_audio, const std::string& dump_wav_path) {
    dump_wav_path_ = dump_wav_path;
    wav_capture_.clear();
    stats_ = AudioStats{};
    voices_.resize(48);

#if defined(__vita__)
    if (enable_sdl_audio) {
        vita_audio_stop_.store(false);
        vita_audio_running_.store(true);
        vita_audio_thread_ = std::thread([this]() {
            constexpr uint32_t kVitaAudioFrames = 1024;
            int port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, kVitaAudioFrames,
                                           OUTPUT_RATE, SCE_AUDIO_OUT_MODE_STEREO);
            if (port < 0) {
                std::fprintf(stderr, "[AUDIO] sceAudioOutOpenPort failed: 0x%08X\n", unsigned(port));
                vita_audio_running_.store(false);
                return;
            }
            int vols[2] = { SCE_AUDIO_VOLUME_0DB, SCE_AUDIO_VOLUME_0DB };
            sceAudioOutSetVolume(port,
                                 static_cast<SceAudioOutChannelFlag>(SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH),
                                 vols);
            alignas(64) int16_t bufs[2][kVitaAudioFrames * 2];
            int side = 0;
            while (!vita_audio_stop_.load(std::memory_order_relaxed)) {
                mix_frames(bufs[side], kVitaAudioFrames);
                if (sceAudioOutOutput(port, bufs[side]) < 0) break;
                side ^= 1;
            }
            sceAudioOutOutput(port, nullptr);
            sceAudioOutReleasePort(port);
            vita_audio_running_.store(false);
        });
        std::printf("[AUDIO] PS Vita sceAudioOut started (%d Hz stereo, 1024-frame buffers)\n", OUTPUT_RATE);
    }
#elif defined(BFE_ENABLE_GL) && BFE_ENABLE_GL
    if (enable_sdl_audio) {
        if ((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) == 0) {
            SDL_InitSubSystem(SDL_INIT_AUDIO);
        }
        SDL_AudioSpec want{}, have{};
        want.freq = OUTPUT_RATE;
        want.format = AUDIO_S16LSB;
        want.channels = 2;
        want.samples = 1024;
        want.callback = sdl_audio_callback;
        want.userdata = this;
        sdl_dev_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
        if (sdl_dev_ != 0) {
            SDL_PauseAudioDevice(sdl_dev_, 0);
            std::printf("[AUDIO] SDL2 Audio opened (%d Hz, %d ch)\n", have.freq, have.channels);
        } else {
            std::printf("[AUDIO] SDL2 Audio device unavailable (%s); using headless software mixer.\n",
                        SDL_GetError());
        }
    }
#else
    (void)enable_sdl_audio;
#endif
    return true;
}

void AudioMixer::shutdown() {
#if defined(__vita__)
    if (vita_audio_thread_.joinable()) {
        vita_audio_stop_.store(true);
        vita_audio_thread_.join();
    }
    vita_audio_running_.store(false);
#elif defined(BFE_ENABLE_GL) && BFE_ENABLE_GL
    if (sdl_dev_ != 0) {
        SDL_CloseAudioDevice(sdl_dev_);
        sdl_dev_ = 0;
    }
#endif
    write_wav_file();
}

void AudioMixer::write_wav_file() {
    if (dump_wav_path_.empty() || wav_capture_.empty()) return;
    std::ofstream ofs(dump_wav_path_, std::ios::binary);
    if (!ofs) return;

    uint32_t data_bytes = static_cast<uint32_t>(wav_capture_.size() * sizeof(int16_t));
    uint32_t riff_size  = 36u + data_bytes;
    uint16_t audio_fmt  = 1; // PCM
    uint16_t channels   = 2;
    uint32_t rate       = OUTPUT_RATE;
    uint32_t byte_rate  = rate * channels * 2u;
    uint16_t block_aln  = channels * 2u;
    uint16_t bps        = 16;

    ofs.write("RIFF", 4);
    ofs.write(reinterpret_cast<const char*>(&riff_size), 4);
    ofs.write("WAVEfmt ", 8);
    uint32_t fmt_sz = 16;
    ofs.write(reinterpret_cast<const char*>(&fmt_sz), 4);
    ofs.write(reinterpret_cast<const char*>(&audio_fmt), 2);
    ofs.write(reinterpret_cast<const char*>(&channels), 2);
    ofs.write(reinterpret_cast<const char*>(&rate), 4);
    ofs.write(reinterpret_cast<const char*>(&byte_rate), 4);
    ofs.write(reinterpret_cast<const char*>(&block_aln), 2);
    ofs.write(reinterpret_cast<const char*>(&bps), 2);
    ofs.write("data", 4);
    ofs.write(reinterpret_cast<const char*>(&data_bytes), 4);
    ofs.write(reinterpret_cast<const char*>(wav_capture_.data()), static_cast<std::streamsize>(data_bytes));
    std::printf("[AUDIO] Saved WAV capture: %s (%lu stereo frames, %.2f sec)\n",
                dump_wav_path_.c_str(), static_cast<unsigned long>(wav_capture_.size() / 2u),
                static_cast<double>(wav_capture_.size() / 2u) / static_cast<double>(OUTPUT_RATE));
    dump_wav_path_.clear();
}

void AudioMixer::mix_frames(int16_t* out_interleaved, size_t num_frames) {
    std::lock_guard<std::mutex> lock(mtx_);
    std::memset(out_interleaved, 0, num_frames * 2u * sizeof(int16_t));

    std::vector<int32_t> acc(num_frames * 2u, 0);

    // 1. Mix active CRI ADX streams (BGM + VSE)
    for (auto& kv : adx_streams_) {
        AdxStream& s = kv.second;
        if (!s.active || s.paused) continue;
        double step = static_cast<double>(s.sample_rate) / static_cast<double>(OUTPUT_RATE);
        float gl = s.volume * std::clamp(1.0f - std::max(0.0f, s.pan), 0.0f, 1.0f);
        float gr = s.volume * std::clamp(1.0f + std::min(0.0f, s.pan), 0.0f, 1.0f);

        for (size_t i = 0; i < num_frames; ++i) {
            while (s.resample_pos >= 1.0) {
                s.prev_l = s.curr_l;
                s.prev_r = s.curr_r;
                if (!s.decode_next_sample(s.curr_l, s.curr_r)) break;
                s.resample_pos -= 1.0;
            }
            if (!s.active) break;
            float frac = static_cast<float>(s.resample_pos);
            float sl = s.prev_l + (s.curr_l - s.prev_l) * frac;
            float sr = s.prev_r + (s.curr_r - s.prev_r) * frac;
            acc[i * 2 + 0] += static_cast<int32_t>(sl * gl);
            acc[i * 2 + 1] += static_cast<int32_t>(sr * gr);
            s.resample_pos += step;
        }
    }

    // 2. Mix active SE / Voice PCM channels
    for (auto& v : voices_) {
        if (!v.active) continue;
        const int16_t* pcm_data = v.pcm_ptr ? v.pcm_ptr : v.pcm.data();
        const size_t   pcm_size = v.pcm_ptr ? v.pcm_len : v.pcm.size();
        if (!pcm_data || pcm_size == 0) continue;
        double step = static_cast<double>(v.sample_rate) / static_cast<double>(OUTPUT_RATE);
        float gl = v.volume * std::clamp(1.0f - std::max(0.0f, v.pan), 0.0f, 1.0f);
        float gr = v.volume * std::clamp(1.0f + std::min(0.0f, v.pan), 0.0f, 1.0f);
        size_t total_frames = pcm_size / static_cast<size_t>(v.channels);

        for (size_t i = 0; i < num_frames; ++i) {
            size_t idx = static_cast<size_t>(v.pos);
            if (idx >= total_frames) {
                v.active = false;
                break;
            }
            int16_t sl = (v.channels == 2) ? pcm_data[idx * 2] : pcm_data[idx];
            int16_t sr = (v.channels == 2) ? pcm_data[idx * 2 + 1] : sl;
            acc[i * 2 + 0] += static_cast<int32_t>(static_cast<float>(sl) * gl);
            acc[i * 2 + 1] += static_cast<int32_t>(static_cast<float>(sr) * gr);
            v.pos += step;
        }
    }

    // 3. Mix streaming movie PCM (48 kHz stereo interleaved)
    if (movie_ring_count_ > 0 && !movie_ring_.empty()) {
        size_t take = std::min(num_frames, movie_ring_count_);
        for (size_t i = 0; i < take; ++i) {
            acc[i * 2 + 0] += static_cast<int32_t>(movie_ring_[movie_ring_r_ * 2u + 0u]);
            acc[i * 2 + 1] += static_cast<int32_t>(movie_ring_[movie_ring_r_ * 2u + 1u]);
            movie_ring_r_ = (movie_ring_r_ + 1u) % kMovieRingFrames;
        }
        movie_ring_count_ -= take;
    }

    uint64_t nz = 0;
    for (size_t i = 0; i < num_frames * 2u; ++i) {
        int16_t s = clamp16(acc[i]);
        out_interleaved[i] = s;
        if (s != 0) ++nz;
    }
    stats_.frames_mixed += num_frames;
    stats_.nonzero_samples += nz;

    if (!dump_wav_path_.empty() && wav_capture_.size() < static_cast<size_t>(OUTPUT_RATE) * 2u * 30u) {
        wav_capture_.insert(wav_capture_.end(), out_interleaved, out_interleaved + num_frames * 2u);
    }
}

void AudioMixer::step_headless_frame() {
    if (sdl_dev_ != 0 || vita_audio_running_.load()) return; // Audio output thread handles mixing
    constexpr size_t kFrameSamples = static_cast<size_t>(OUTPUT_RATE) / 60u;
    int16_t buf[kFrameSamples * 2u];
    mix_frames(buf, kFrameSamples);
}

// ============================================================================
// System 1: CRI AFS / ADX
// ============================================================================

bool AudioMixer::load_afs_partition(int ptid, const std::string& afs_path, uint64_t base_offset) {
    HostFile64 f;
    if (!f.open(afs_path)) return false;
    uint8_t hdr[8] = {};
    if (f.read_at(base_offset, hdr, 8) != 8) return false;
    uint32_t count = 0;
    std::memcpy(&count, hdr + 4, 4);
    if (std::memcmp(hdr, "AFS\0", 4) != 0 || count == 0 || count > 65536) return false;

    std::vector<uint8_t> tbl(static_cast<size_t>(count) * 8u);
    if (f.read_at(base_offset + 8ull, tbl.data(), tbl.size()) != tbl.size()) return false;

    AfsArchive arc;
    arc.path = afs_path;
    arc.base_offset = base_offset;
    arc.entries.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t off = 0, sz = 0;
        std::memcpy(&off, tbl.data() + static_cast<size_t>(i) * 8u, 4);
        std::memcpy(&sz,  tbl.data() + static_cast<size_t>(i) * 8u + 4u, 4);
        arc.entries[i] = { off, sz };
    }
    std::lock_guard<std::mutex> lock(mtx_);
    afs_partitions_[ptid] = std::move(arc);
    std::printf("[AUDIO] Loaded AFS partition ptid=%d: %s (offset=%llu, %u entries)\n",
                ptid, afs_path.c_str(), static_cast<unsigned long long>(base_offset), count);
    return true;
}

bool AudioMixer::adxt_start_afs(uint32_t handle, int ptid, int fid) {
    std::string path;
    uint64_t base_off = 0;
    uint32_t off = 0, sz = 0;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = afs_partitions_.find(ptid);
        if (it == afs_partitions_.end() || fid < 0 || static_cast<size_t>(fid) >= it->second.entries.size()) {
            return false;
        }
        path     = it->second.path;
        base_off = it->second.base_offset;
        off      = it->second.entries[static_cast<size_t>(fid)].first;
        sz       = it->second.entries[static_cast<size_t>(fid)].second;
        // Release previous track buffers on this handle BEFORE allocating the new track
        // to halve peak heap usage (up to ~10.3 MiB per BGM) and avoid OOM fragmentation.
        auto old = adx_streams_.find(handle);
        if (old != adx_streams_.end()) {
            old->second.active = false;
            old->second.release_buffers();
        }
    }

    constexpr uint32_t kMaxAdxBytes = 32u * 1024u * 1024u;
    if (sz == 0 || sz > kMaxAdxBytes) return false;
    std::vector<uint8_t> raw(sz);
    size_t got = 0;
    if (!HostFile64::read_file_at(path, base_off + off, raw.data(), sz, &got) || got == 0) {
        return false;
    }
    raw.resize(got);

    AdxStream s;
    if (!s.init_from_memory(std::move(raw))) return false;

    std::lock_guard<std::mutex> lock(mtx_);
    auto old = adx_streams_.find(handle);
    if (old != adx_streams_.end()) {
        s.volume = old->second.volume;
        s.pan    = old->second.pan;
    }
    adx_streams_[handle] = std::move(s);
    ++stats_.adx_starts;
    std::printf("[AUDIO] ADXT_StartAfs(h=0x%08X, ptid=%d, fid=%d) -> %dHz %dch (%u samples)\n",
                handle, ptid, fid, adx_streams_[handle].sample_rate,
                adx_streams_[handle].channels, adx_streams_[handle].total_samples);
    return true;
}

bool AudioMixer::adxt_start_file(uint32_t handle, const std::string& path,
                                 uint64_t base_offset, uint64_t max_size) {
    HostFile64 f;
    if (!f.open(path)) return false;
    uint64_t fsz = f.file_size();
    if (base_offset >= fsz) return false;
    uint64_t sz = (max_size > 0) ? std::min<uint64_t>(max_size, fsz - base_offset) : (fsz - base_offset);
    constexpr uint64_t kMaxAdxBytes = 32ull * 1024ull * 1024ull;
    if (sz == 0 || sz > kMaxAdxBytes) return false;

    {
        std::lock_guard<std::mutex> lock(mtx_);
        auto old = adx_streams_.find(handle);
        if (old != adx_streams_.end()) {
            old->second.active = false;
            old->second.release_buffers();
        }
    }

    std::vector<uint8_t> raw(static_cast<size_t>(sz));
    size_t got = f.read_at(base_offset, raw.data(), raw.size());
    if (got == 0) return false;
    raw.resize(got);

    AdxStream s;
    if (!s.init_from_memory(std::move(raw))) return false;

    std::lock_guard<std::mutex> lock(mtx_);
    auto old = adx_streams_.find(handle);
    if (old != adx_streams_.end()) {
        s.volume = old->second.volume;
        s.pan    = old->second.pan;
    }
    adx_streams_[handle] = std::move(s);
    ++stats_.adx_starts;
    return true;
}

bool AudioMixer::adxt_start_mem(uint32_t handle, const uint8_t* adx_data, size_t max_bytes) {
    if (!adx_data || max_bytes < 32 || rd_be16(adx_data) != 0x8000u) return false;
    uint32_t data_off = static_cast<uint32_t>(rd_be16(adx_data + 2)) + 4u;
    uint8_t  encoding = adx_data[4];
    uint8_t  channels = adx_data[7];
    uint32_t total_samples = rd_be32(adx_data + 12);
    if (channels < 1 || channels > 2) return false;

    {
        std::lock_guard<std::mutex> lock(mtx_);
        auto old = adx_streams_.find(handle);
        if (old != adx_streams_.end()) {
            old->second.active = false;
            old->second.release_buffers();
        }
    }

    AdxStream s;
    if (encoding == 0x10) {
        // Decode CRI AHX directly from guest memory without copying raw bytes first
        size_t mp2_frames = (static_cast<size_t>(total_samples) + 1151u) / 1152u;
        size_t est_bytes = std::min(max_bytes, static_cast<size_t>(data_off) + mp2_frames * 1024u + 1024u);
        std::vector<int16_t> pcm;
        int sr = 0;
        int ch = 0;
        if (!decode_ahx(adx_data, est_bytes, pcm, sr, ch) || !s.init_from_pcm(std::move(pcm), sr, ch)) {
            return false;
        }
    } else {
        size_t blocks = (static_cast<size_t>(total_samples) + 31u) / 32u;
        size_t est_bytes = std::min(max_bytes, static_cast<size_t>(data_off) + blocks * 18u * channels + 64u);
        constexpr size_t kMaxMemAdxBytes = 16u * 1024u * 1024u;
        if (est_bytes > kMaxMemAdxBytes) est_bytes = kMaxMemAdxBytes;
        std::vector<uint8_t> raw(adx_data, adx_data + est_bytes);
        if (!s.init_from_memory(std::move(raw))) return false;
    }

    std::lock_guard<std::mutex> lock(mtx_);
    auto old = adx_streams_.find(handle);
    if (old != adx_streams_.end()) {
        s.volume = old->second.volume;
        s.pan    = old->second.pan;
    }
    adx_streams_[handle] = std::move(s);
    ++stats_.voice_plays;
    std::printf("[AUDIO] ADXT_StartMem(h=0x%08X) -> %dHz %dch (%u samples, VOICE)\n",
                handle, adx_streams_[handle].sample_rate,
                adx_streams_[handle].channels, adx_streams_[handle].total_samples);
    return true;
}

void AudioMixer::adxt_stop(uint32_t handle) {
    std::lock_guard<std::mutex> lock(mtx_);
    auto it = adx_streams_.find(handle);
    if (it != adx_streams_.end()) {
        it->second.active = false;
        it->second.release_buffers();
    }
}

void AudioMixer::adxt_destroy(uint32_t handle) {
    std::lock_guard<std::mutex> lock(mtx_);
    adx_streams_.erase(handle);
}

size_t AudioMixer::adxt_stream_count() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return adx_streams_.size();
}

size_t AudioMixer::adxt_allocated_bytes() const {
    std::lock_guard<std::mutex> lock(mtx_);
    size_t total = 0;
    for (const auto& kv : adx_streams_) {
        total += kv.second.data.capacity();
        total += kv.second.decoded_pcm.capacity() * sizeof(int16_t);
    }
    return total;
}

void AudioMixer::adxt_pause(uint32_t handle, bool paused) {
    std::lock_guard<std::mutex> lock(mtx_);
    auto it = adx_streams_.find(handle);
    if (it != adx_streams_.end()) it->second.paused = paused;
}

void AudioMixer::adxt_set_vol(uint32_t handle, int vol_db10) {
    // CRI ADX volume: 0 = 0 dB (1.0), -960 = -96 dB (mute)
    float lin = (vol_db10 <= -960) ? 0.0f : std::pow(10.0f, static_cast<float>(vol_db10) / 200.0f);
    lin = std::clamp(lin, 0.0f, 1.0f);
    std::lock_guard<std::mutex> lock(mtx_);
    adx_streams_[handle].volume = lin;
}

void AudioMixer::adxt_set_pan(uint32_t handle, int pan) {
    // CRI ADX pan: -15 (left) .. 0 (center) .. +15 (right)
    std::lock_guard<std::mutex> lock(mtx_);
    adx_streams_[handle].pan = std::clamp(static_cast<float>(pan) / 15.0f, -1.0f, 1.0f);
}

int AudioMixer::adxt_get_stat(uint32_t handle) const {
    std::lock_guard<std::mutex> lock(mtx_);
    auto it = adx_streams_.find(handle);
    if (it == adx_streams_.end()) return 0; // ADXT_STAT_STOP
    return it->second.active ? 3 : 5;       // 3=PLAYING, 5=PLAYEND
}

// ============================================================================
// System 2: PS2 VAG ADPCM (SE.MSH / SE.MSB)
// ============================================================================

bool AudioMixer::load_se_bank(const std::string& msh_path, const std::string& msb_path) {
    std::ifstream fmsh(msh_path, std::ios::binary);
    std::ifstream fmsb(msb_path, std::ios::binary | std::ios::ate);
    if (!fmsh || !fmsb) return false;

    std::vector<uint8_t> msh((std::istreambuf_iterator<char>(fmsh)), std::istreambuf_iterator<char>());
    auto msb_sz = fmsb.tellg();
    if (msh.size() < 0x1C || msb_sz <= 0) return false;

    std::vector<uint8_t> msb(static_cast<size_t>(msb_sz));
    fmsb.seekg(0, std::ios::beg);
    fmsb.read(reinterpret_cast<char*>(msb.data()), msb_sz);
    return load_se_bank_memory(msh, std::move(msb));
}

bool AudioMixer::load_se_bank_memory(const std::vector<uint8_t>& msh, std::vector<uint8_t>&& msb) {
    if (msh.size() < 0x1C || msb.empty()) return false;

    uint32_t count = 0;
    std::memcpy(&count, msh.data() + 8, 4);
    std::vector<SeEntry> entries;
    entries.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        size_t off = 0x0Cu + static_cast<size_t>(i) * 16u;
        if (off + 16u > msh.size()) break;
        SeEntry e{};
        std::memcpy(&e.size,        msh.data() + off + 0, 4);
        std::memcpy(&e.flags,       msh.data() + off + 4, 4);
        std::memcpy(&e.offset,      msh.data() + off + 8, 4);
        std::memcpy(&e.sample_rate, msh.data() + off + 12, 4);
        if (e.sample_rate == 0) e.sample_rate = 22050;
        entries.push_back(e);
    }

    std::lock_guard<std::mutex> lock(mtx_);
    for (auto& v : voices_) {
        v.active = false;
        v.pcm_ptr = nullptr;
        v.pcm_len = 0;
    }
    se_entries_ = std::move(entries);
    se_msb_ = std::move(msb);
    se_pcm_cache_.clear();
    se_pcm_cache_.resize(se_entries_.size());
    se_pcm_decoded_.assign(se_entries_.size(), 0u);
    std::printf("[AUDIO] Loaded SE bank: %lu VAG entries (%lu bytes MSB)\n",
                static_cast<unsigned long>(se_entries_.size()),
                static_cast<unsigned long>(se_msb_.size()));
    return true;
}

void AudioMixer::play_se(int se_id, float volume, float pan, int voice_id, int sample_rate_override) {
    uint32_t off = 0, sz = 0, rate = 22050;
    bool need_decode = false;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (se_id < 0 || static_cast<size_t>(se_id) >= se_entries_.size()) return;
        const auto& e = se_entries_[static_cast<size_t>(se_id)];
        if (e.offset + e.size > se_msb_.size() || e.size < 16) return;
        off = e.offset; sz = e.size; rate = e.sample_rate;
        need_decode = (se_pcm_decoded_[static_cast<size_t>(se_id)] == 0u);
    }

    std::vector<int16_t> decoded;
    if (need_decode) {
        decode_vag_adpcm(se_msb_.data() + off, sz, decoded);
    }

    int use_rate = (sample_rate_override > 0) ? sample_rate_override : static_cast<int>(rate);
    std::lock_guard<std::mutex> lock(mtx_);
    if (se_id < 0 || static_cast<size_t>(se_id) >= se_pcm_cache_.size()) return;
    if (need_decode && se_pcm_decoded_[static_cast<size_t>(se_id)] == 0u) {
        se_pcm_cache_[static_cast<size_t>(se_id)] = std::move(decoded);
        se_pcm_decoded_[static_cast<size_t>(se_id)] = 1u;
    }
    const auto& cached = se_pcm_cache_[static_cast<size_t>(se_id)];
    if (cached.empty()) return;

    PcmVoice* slot = nullptr;
    if (voice_id >= 0) {
        for (auto& v : voices_) {
            if (!v.is_voice_stream && v.voice_id == voice_id) {
                slot = &v;
                break;
            }
        }
    }
    if (!slot) {
        for (auto& v : voices_) {
            if (!v.active) { slot = &v; break; }
        }
    }
    if (!slot) slot = &voices_[0];
    slot->active = true;
    slot->is_voice_stream = false;
    slot->voice_id = voice_id;
    slot->channels = 1;
    slot->sample_rate = (use_rate > 0) ? use_rate : 22050;
    slot->volume = std::clamp(volume, 0.0f, 1.0f);
    slot->pan = std::clamp(pan, -1.0f, 1.0f);
    slot->pos = 0.0;
    slot->pcm_ptr = cached.data();
    slot->pcm_len = cached.size();
    slot->pcm.clear();
    ++stats_.se_plays;
}

void AudioMixer::play_vag_buffer(const uint8_t* vag_data, size_t vag_size, int sample_rate,
                                 float volume, float pan, bool is_voice, int voice_id) {
    std::vector<int16_t> pcm;
    decode_vag_adpcm(vag_data, vag_size, pcm);
    if (pcm.empty()) return;

    std::lock_guard<std::mutex> lock(mtx_);
    PcmVoice* slot = nullptr;
    if (!is_voice && voice_id >= 0) {
        for (auto& v : voices_) {
            if (!v.is_voice_stream && v.voice_id == voice_id) {
                slot = &v;
                break;
            }
        }
    }
    if (!slot) {
        for (auto& v : voices_) {
            if (is_voice && v.is_voice_stream) { slot = &v; break; }
            if (!v.active && !slot) slot = &v;
        }
    }
    if (!slot) slot = &voices_[0];
    slot->active = true;
    slot->is_voice_stream = is_voice;
    slot->voice_id = is_voice ? -1 : voice_id;
    slot->channels = 1;
    slot->sample_rate = (sample_rate > 0) ? sample_rate : 22050;
    slot->volume = std::clamp(volume, 0.0f, 1.0f);
    slot->pan = std::clamp(pan, -1.0f, 1.0f);
    slot->pos = 0.0;
    slot->pcm_ptr = nullptr;
    slot->pcm_len = 0;
    slot->pcm = std::move(pcm);

    if (is_voice) ++stats_.voice_plays;
    else          ++stats_.se_plays;
}

void AudioMixer::stop_se_voice(int voice_id) {
    if (voice_id < 0) return;
    std::lock_guard<std::mutex> lock(mtx_);
    for (auto& v : voices_) {
        if (!v.is_voice_stream && v.voice_id == voice_id) {
            v.active = false;
        }
    }
}

void AudioMixer::stop_all_se() {
    std::lock_guard<std::mutex> lock(mtx_);
    for (auto& v : voices_) {
        if (!v.is_voice_stream) v.active = false;
    }
}

void AudioMixer::play_voice_pcm(std::vector<int16_t>&& pcm, int channels, int sample_rate, float volume) {
    if (pcm.empty()) return;
    std::lock_guard<std::mutex> lock(mtx_);
    PcmVoice* slot = nullptr;
    for (auto& v : voices_) {
        if (v.is_voice_stream) { slot = &v; break; }
    }
    if (!slot) {
        for (auto& v : voices_) if (!v.active) { slot = &v; break; }
    }
    if (!slot) slot = &voices_.back();
    slot->active = true;
    slot->is_voice_stream = true;
    slot->channels = channels;
    slot->sample_rate = (sample_rate > 0) ? sample_rate : 22050;
    slot->volume = std::clamp(volume, 0.0f, 1.0f);
    slot->pan = 0.0f;
    slot->pos = 0.0;
    slot->pcm_ptr = nullptr;
    slot->pcm_len = 0;
    slot->pcm = std::move(pcm);
    ++stats_.voice_plays;
}

void AudioMixer::stop_voice() {
    std::lock_guard<std::mutex> lock(mtx_);
    for (auto& v : voices_) {
        if (v.is_voice_stream) v.active = false;
    }
}

bool AudioMixer::is_voice_playing() const {
    std::lock_guard<std::mutex> lock(mtx_);
    for (const auto& v : voices_) {
        if (v.is_voice_stream && v.active) return true;
    }
    return false;
}

AudioStats AudioMixer::stats() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return stats_;
}

void AudioMixer::push_movie_pcm(const int16_t* interleaved_stereo, size_t num_frames) {
    if (!interleaved_stereo || num_frames == 0) return;
    std::lock_guard<std::mutex> lock(mtx_);
    if (movie_ring_.empty()) {
        movie_ring_.assign(kMovieRingFrames * 2u, 0);
        movie_ring_r_ = movie_ring_w_ = movie_ring_count_ = 0;
    }
    size_t space = kMovieRingFrames - movie_ring_count_;
    size_t push_n = std::min(num_frames, space);
    for (size_t i = 0; i < push_n; ++i) {
        movie_ring_[movie_ring_w_ * 2u + 0u] = interleaved_stereo[i * 2u + 0u];
        movie_ring_[movie_ring_w_ * 2u + 1u] = interleaved_stereo[i * 2u + 1u];
        movie_ring_w_ = (movie_ring_w_ + 1u) % kMovieRingFrames;
    }
    movie_ring_count_ += push_n;
}

void AudioMixer::clear_movie_pcm() {
    std::lock_guard<std::mutex> lock(mtx_);
    movie_ring_r_ = movie_ring_w_ = movie_ring_count_ = 0;
}

size_t AudioMixer::movie_pcm_queued_frames() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return movie_ring_count_;
}

} // namespace bfe
