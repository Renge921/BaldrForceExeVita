#include "pss_player.h"
#include "mpeg2_decoder.h"
#include "disc_fs.h"
#include "renderer.h"
#include "input.h"
#include "audio_mixer.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#if defined(__vita__)
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#endif

namespace bfe {

namespace {

inline uint16_t rd_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline uint32_t rd_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

// PS2 SShd/SSbd 48kHz stereo 16-bit LE PCM stream parser (interleaved L/R blocks)
class PssAudioDemux {
public:
    void feed(const uint8_t* data, size_t size, AudioMixer* audio, uint64_t& total_audio_frames) {
        if (!data || size == 0) return;
        buf_.insert(buf_.end(), data, data + size);

        auto avail = [&]() -> size_t { return buf_.size() - pos_; };
        auto cur   = [&]() -> const uint8_t* { return buf_.data() + pos_; };

        while (!in_body_) {
            if (avail() < 8) break;
            if (std::memcmp(cur(), "SShd", 4) == 0) {
                uint32_t hdr_sz = rd_le32(cur() + 4);
                if (avail() < 8u + hdr_sz) break;
                if (hdr_sz >= 20u) {
                    type_       = rd_le32(cur() + 8);
                    sample_rate_= rd_le32(cur() + 12);
                    channels_   = rd_le32(cur() + 16);
                    interleave_ = rd_le32(cur() + 20);
                    if (interleave_ == 0 || interleave_ > 65536u) interleave_ = 512u;
                }
                pos_ += 8u + hdr_sz;
            } else if (std::memcmp(cur(), "SSbd", 4) == 0) {
                body_rem_ = rd_le32(cur() + 4);
                pos_ += 8u;
                in_body_ = true;
            } else {
                size_t rem = avail();
                size_t found = rem;
                for (size_t i = 1; i + 4 <= rem; ++i) {
                    if (std::memcmp(cur() + i, "SShd", 4) == 0 ||
                        std::memcmp(cur() + i, "SSbd", 4) == 0) {
                        found = i;
                        break;
                    }
                }
                pos_ += found;
                if (found == rem) break;
            }
        }

        if (in_body_ && type_ == 1 && channels_ == 2) {
            size_t block_bytes = static_cast<size_t>(interleave_) * 2u;
            size_t samples_per_block = interleave_ / 2u;
            interleaved_tmp_.resize(samples_per_block * 2u);
            while (avail() >= block_bytes && body_rem_ > 0) {
                const uint8_t* l_ptr = cur();
                const uint8_t* r_ptr = l_ptr + interleave_;
                for (size_t i = 0; i < samples_per_block; ++i) {
                    int16_t l = static_cast<int16_t>(l_ptr[i * 2] | (l_ptr[i * 2 + 1] << 8));
                    int16_t r = static_cast<int16_t>(r_ptr[i * 2] | (r_ptr[i * 2 + 1] << 8));
                    interleaved_tmp_[i * 2 + 0] = l;
                    interleaved_tmp_[i * 2 + 1] = r;
                }
                if (audio) {
                    audio->push_movie_pcm(interleaved_tmp_.data(), samples_per_block);
                }
                total_audio_frames += samples_per_block;
                pos_ += block_bytes;
                body_rem_ = (body_rem_ > block_bytes) ? (body_rem_ - block_bytes) : 0;
            }
        } else if (in_body_) {
            buf_.clear();
            pos_ = 0;
        }

        // Compact buffer periodically instead of erasing on every packet
        if (pos_ > 0 && (pos_ >= 32768u || pos_ == buf_.size())) {
            size_t rem = buf_.size() - pos_;
            if (rem > 0) {
                std::memmove(buf_.data(), buf_.data() + pos_, rem);
            }
            buf_.resize(rem);
            pos_ = 0;
        }
    }

private:
    std::vector<uint8_t> buf_;
    size_t pos_ = 0;
    std::vector<int16_t> interleaved_tmp_;
    bool in_body_ = false;
    uint32_t type_ = 1;
    uint32_t sample_rate_ = 48000;
    uint32_t channels_ = 2;
    uint32_t interleave_ = 512;
    uint32_t body_rem_ = 0;
};

} // namespace

PssPlayResult play_pss_movie(DiscFs* disc_fs,
                             const std::string& movie_name,
                             IRenderer* renderer,
                             IInput* input,
                             AudioMixer* audio,
                             uint32_t max_frames,
                             bool realtime_pacing) {
    PssPlayResult res{};
    if (!disc_fs || movie_name.empty()) return res;

    std::string key = DiscFs::normalize_path(movie_name);
    const DiscFileEntry* ent = disc_fs->find(key);
    if (!ent) {
        std::printf("[PSS] Movie not found: '%s'\n", key.c_str());
        return res;
    }

    HostFile64 file;
    if (!ent->from_iso) {
        if (!file.open(ent->backing_path)) {
            std::printf("[PSS] Failed to open movie file: '%s'\n", ent->backing_path.c_str());
            return res;
        }
    }

    std::printf("[PSS] Playing '%s' (%llu bytes, iso=%d)\n",
                key.c_str(), static_cast<unsigned long long>(ent->size), ent->from_iso ? 1 : 0);

    if (audio) {
        audio->clear_movie_pcm();
    }

    Mpeg2Decoder decoder;
    PssAudioDemux audio_demux;

    res.played = true;
    bool stop = false;
    auto t_start = std::chrono::steady_clock::now();

    auto after_frame_presented = [&]() {
        if (renderer && !renderer->pump_events()) {
            stop = true;
            return;
        }

        // Allow skipping after 0.5s (15 frames) via START / CIRCLE / CROSS
        if (input && res.video_frames > 15u) {
            input->poll();
            PadState ps = input->get_pad(0);
            constexpr uint16_t kSkipMask = PS2_BTN_START | PS2_BTN_CIRCLE | PS2_BTN_CROSS;
            if ((ps.buttons & kSkipMask) != 0) {
                res.skipped = true;
                stop = true;
                return;
            }
        }

        if (max_frames > 0 && res.video_frames >= max_frames) {
            stop = true;
            return;
        }

        if (realtime_pacing) {
            double fps = (decoder.fps() > 1.0) ? decoder.fps() : 29.97;
            auto target_us = static_cast<int64_t>((static_cast<double>(res.video_frames) * 1000000.0) / fps);
            auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                  std::chrono::steady_clock::now() - t_start).count();
            int64_t wait_us = target_us - elapsed_us;
            if (wait_us > 1000 && wait_us < 100000) {
#if defined(__vita__)
                sceKernelDelayThread(static_cast<SceUInt>(wait_us));
#else
                std::this_thread::sleep_for(std::chrono::microseconds(wait_us));
#endif
            }
            if (res.video_frames == 1u || (res.video_frames % 60u) == 0u) {
                double sec = static_cast<double>(std::max<int64_t>(1, elapsed_us)) / 1000000.0;
                std::printf("[PSS] frame=%u (%.1f fps, audio_frames=%llu)\n",
                            res.video_frames, static_cast<double>(res.video_frames) / sec,
                            static_cast<unsigned long long>(res.audio_frames));
            }
        }
    };

    const bool use_yuv_present = (renderer && renderer->supports_yuv420_present());

    auto on_video_frame = [&](const uint32_t* rgba8, int w, int h) {
        if (stop) return;
        ++res.video_frames;
        if (renderer) {
            renderer->present_rgba_frame(rgba8, w, h);
        }
        after_frame_presented();
    };

    auto on_yuv_frame = [&](const uint8_t* y, const uint8_t* cb, const uint8_t* cr,
                            int w, int h, bool interlaced, bool top_field_first) {
        if (stop) return;
        ++res.video_frames;
        if (renderer) {
            renderer->present_yuv420_frame(y, cb, cr, w, h, interlaced, top_field_first);
        }
        after_frame_presented();
    };

    constexpr size_t kChunkSize = 256u * 1024u;
    std::vector<uint8_t> ps_buf;
    ps_buf.reserve(kChunkSize * 2u);
    std::vector<uint8_t> read_tmp(kChunkSize);
    uint64_t file_pos = 0;

    while (!stop && file_pos < ent->size) {
        size_t to_read = static_cast<size_t>(std::min<uint64_t>(kChunkSize, ent->size - file_pos));
        uint64_t got = 0;
        if (ent->from_iso) {
            size_t got_sz = 0;
            if (!disc_fs->read_at(*ent, file_pos, read_tmp.data(), to_read, &got_sz)) {
                break;
            }
            got = got_sz;
        } else {
            got = file.read_at(ent->backing_offset + file_pos, read_tmp.data(), to_read);
        }
        if (got == 0) break;
        file_pos += got;
        ps_buf.insert(ps_buf.end(), read_tmp.data(), read_tmp.data() + static_cast<size_t>(got));

        // Demux MPEG-2 Program Stream packs & PES packets
        size_t pos = 0;
        while (!stop && pos + 6 <= ps_buf.size()) {
            // Find 00 00 01 start code
            size_t sc = pos;
            while (sc + 3 < ps_buf.size() &&
                   !(ps_buf[sc] == 0 && ps_buf[sc + 1] == 0 && ps_buf[sc + 2] == 1)) {
                ++sc;
            }
            if (sc + 4 > ps_buf.size()) {
                pos = (ps_buf.size() > 3) ? (ps_buf.size() - 3) : 0;
                break;
            }
            pos = sc;
            uint8_t code = ps_buf[pos + 3];

            if (code == 0xBAu) { // Pack header (MPEG-2: 14 bytes + stuffing)
                if (pos + 14 > ps_buf.size()) break;
                size_t stuff = ps_buf[pos + 13] & 7u;
                if (pos + 14 + stuff > ps_buf.size()) break;
                pos += 14 + stuff;
            } else if (code == 0xB9u) { // Program end code
                stop = true;
                pos += 4;
                break;
            } else if (code == 0xBBu || code == 0xBEu || code == 0xBFu ||
                       (code >= 0xC0u && code <= 0xEFu) || code == 0xBDu) {
                if (pos + 6 > ps_buf.size()) break;
                uint16_t pes_len = rd_be16(ps_buf.data() + pos + 4);
                size_t total = 6u + static_cast<size_t>(pes_len);
                if (pos + total > ps_buf.size()) break;

                if (code == 0xE0u && pes_len >= 3u) {
                    uint8_t hdr_len = ps_buf[pos + 8];
                    size_t es_off = 9u + static_cast<size_t>(hdr_len);
                    if (es_off < total) {
                        if (use_yuv_present) {
                            decoder.decode_es_yuv(ps_buf.data() + pos + es_off, total - es_off, on_yuv_frame);
                        } else {
                            decoder.decode_es(ps_buf.data() + pos + es_off, total - es_off, on_video_frame);
                        }
                    }
                } else if (code == 0xBDu && pes_len >= 7u) {
                    uint8_t hdr_len = ps_buf[pos + 8];
                    size_t sub_off = 9u + static_cast<size_t>(hdr_len);
                    // PS2 PSS private audio stream starts with 4-byte sub-header (e.g. FF A0 00 00)
                    if (sub_off + 4u < total) {
                        audio_demux.feed(ps_buf.data() + pos + sub_off + 4u,
                                         total - (sub_off + 4u), audio, res.audio_frames);
                    }
                }
                pos += total;
            } else {
                pos += 4;
            }
        }

        if (pos > 0) {
            ps_buf.erase(ps_buf.begin(), ps_buf.begin() + static_cast<std::ptrdiff_t>(pos));
        }
    }

    if (!stop) {
        if (use_yuv_present) {
            decoder.flush_yuv(on_yuv_frame);
        } else {
            decoder.flush(on_video_frame);
        }
    }

    if (audio) {
        audio->clear_movie_pcm();
    }

    std::printf("[PSS] Finished '%s': video_frames=%u audio_frames=%llu skipped=%d\n",
                key.c_str(), res.video_frames,
                static_cast<unsigned long long>(res.audio_frames), res.skipped ? 1 : 0);
    return res;
}

} // namespace bfe
