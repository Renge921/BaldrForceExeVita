#include "audio_mixer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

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

inline int16_t float_to_s16(float v) {
    long q = std::lrint(static_cast<double>(v) * 32767.0);
    if (q > 32767) return 32767;
    if (q < -32768) return -32768;
    return static_cast<int16_t>(q);
}

class BitReader {
public:
    BitReader(const uint8_t* data, size_t size_bytes, size_t start_byte)
        : data_(data), total_bits_(size_bytes * 8u), bitpos_(start_byte * 8u) {}

    bool ok() const { return !overflow_; }
    size_t bit_pos() const { return bitpos_; }

    uint32_t read(int n) {
        if (n <= 0) return 0;
        if (bitpos_ + static_cast<size_t>(n) > total_bits_) {
            overflow_ = true;
            return 0;
        }
        uint32_t v = 0;
        for (int i = 0; i < n; ++i) {
            uint32_t b = (data_[bitpos_ >> 3] >> (7u - (bitpos_ & 7u))) & 1u;
            v = (v << 1) | b;
            ++bitpos_;
        }
        return v;
    }

    size_t align_byte() {
        size_t rem = (8u - (bitpos_ & 7u)) & 7u;
        bitpos_ = std::min(total_bits_, bitpos_ + rem);
        return bitpos_ >> 3;
    }

private:
    const uint8_t* data_;
    size_t total_bits_;
    size_t bitpos_;
    bool overflow_ = false;
};

struct Mp2Tables {
    float d_win[512];
    float syn_cos[64][32];
    float sf_table[64];
};

const Mp2Tables& get_mp2_tables() {
    static const Mp2Tables tbl = []() {
        Mp2Tables t{};
        constexpr double kPi = 3.14159265358979323846;

        auto bessel_i0 = [](double x) {
            double s = 1.0, term = 1.0;
            int k = 1;
            while (term > 1e-12 * s) {
                double f = (x * 0.5) / static_cast<double>(k);
                term *= f * f;
                s += term;
                ++k;
            }
            return s;
        };

        // 512-tap Kaiser-windowed PQMF synthesis prototype matching ISO/IEC 11172-3 scaling
        constexpr double kBeta = 8.5;
        const double i0_b = bessel_i0(kBeta);
        t.d_win[0] = 0.0f;
        for (int i = 1; i < 512; ++i) {
            double n = static_cast<double>(i) - 256.0;
            double r = n / 256.0;
            double w = bessel_i0(kBeta * std::sqrt(std::max(0.0, 1.0 - r * r))) / i0_b;
            double lp = (std::fabs(n) < 1e-9)
                            ? (1.0 / 64.0)
                            : (std::sin(n * (kPi / 64.0)) / (kPi * n));
            double sgn = (((i / 64) & 1) != 0) ? -1.0 : 1.0;
            t.d_win[i] = static_cast<float>(64.0 * lp * w * sgn);
        }

        for (int i = 0; i < 64; ++i) {
            for (int k = 0; k < 32; ++k) {
                t.syn_cos[i][k] = static_cast<float>(
                    std::cos(static_cast<double>(16 + i) * static_cast<double>(2 * k + 1) * (kPi / 64.0)));
            }
        }

        for (int i = 0; i < 63; ++i) {
            t.sf_table[i] = static_cast<float>(2.0 * std::pow(2.0, -static_cast<double>(i) / 3.0));
        }
        t.sf_table[63] = 0.0f;
        return t;
    }();
    return tbl;
}

// ISO/IEC 13818-3 Table B.1 (MPEG-2 LSF Layer II, sblimit=30)
inline int lookup_lsf_levels(int sb, uint32_t idx) {
    static constexpr int kTbl0_3[16] = {
        0, 3, 5, 7, 9, 15, 31, 63, 127, 255, 511, 1023, 2047, 4095, 8191, 16383
    };
    static constexpr int kTbl4_10[8] = {
        0, 3, 5, 9, 15, 31, 63, 65535
    };
    static constexpr int kTbl11_29[4] = {
        0, 3, 5, 9
    };
    if (sb <= 3) return (idx < 16u) ? kTbl0_3[idx] : 0;
    if (sb <= 10) return (idx < 8u) ? kTbl4_10[idx] : 0;
    if (sb < 30) return (idx < 4u) ? kTbl11_29[idx] : 0;
    return 0;
}

inline int bits_for_ungrouped(int levels) {
    int b = 0;
    int v = levels;
    while (v > 0) {
        ++b;
        v >>= 1;
    }
    return b;
}

inline bool is_mp2_sync(const uint8_t* p) {
    // 11-bit frame sync (0x7FF), Layer II ((b1>>1)&3 == 2 -> bits [2:1] == 10b)
    return p[0] == 0xFFu && (p[1] & 0xE6u) == 0xE4u;
}

} // namespace

bool AudioMixer::decode_ahx(const uint8_t* data, size_t size,
                            std::vector<int16_t>& out_pcm,
                            int& out_sample_rate, int& out_channels) {
    out_pcm.clear();
    if (!data || size < 36 || rd_be16(data) != 0x8000u || data[4] != 0x10u) {
        return false;
    }

    const size_t data_off = static_cast<size_t>(rd_be16(data + 2)) + 4u;
    const int hdr_channels = static_cast<int>(data[7]);
    const int sample_rate = static_cast<int>(rd_be32(data + 8));
    const uint32_t total_samples = rd_be32(data + 12);
    if (data_off + 4u > size || hdr_channels < 1 || hdr_channels > 2 || sample_rate <= 0) {
        return false;
    }

    // Locate initial MPEG-2 Layer II frame sync (normally at data_off)
    size_t pos = data_off;
    while (pos + 4u <= size && !is_mp2_sync(data + pos)) {
        ++pos;
    }
    if (pos + 4u > size) {
        return false;
    }

    const Mp2Tables& tbl = get_mp2_tables();
    float v_ring[2][1024] = {};
    size_t v_head[2] = { 0, 0 };

    out_sample_rate = sample_rate;
    out_channels = hdr_channels;
    // Cap pre-reservation to avoid huge allocations from malformed headers
    // (2,400,000 samples @ 24 kHz = 100 sec; ~4.8 MiB mono).
    constexpr uint32_t kMaxReserveSamples = 2400000u;
    if (total_samples > 0 && total_samples <= kMaxReserveSamples) {
        out_pcm.reserve(static_cast<size_t>(total_samples) * static_cast<size_t>(hdr_channels));
    }

    const size_t target_pcm_samples =
        (total_samples > 0) ? (static_cast<size_t>(total_samples) * static_cast<size_t>(hdr_channels)) : SIZE_MAX;

    while (pos + 4u <= size && out_pcm.size() < target_pcm_samples) {
        if (!is_mp2_sync(data + pos)) {
            break;
        }
        const uint32_t hdr = rd_be32(data + pos);
        const bool has_crc = ((hdr >> 16) & 1u) == 0u;
        const int mode = static_cast<int>((hdr >> 6) & 3u);
        const int frame_ch = (mode == 3) ? 1 : std::min(2, hdr_channels);
        const size_t payload_off = pos + 4u + (has_crc ? 2u : 0u);
        if (payload_off >= size) {
            break;
        }

        BitReader br(data, size, payload_off);

        int steps[2][30] = {};
        uint8_t scfsi[2][30] = {};
        uint8_t sfs[2][30][3] = {};

        for (int sb = 0; sb < 30; ++sb) {
            int nbal = (sb <= 3) ? 4 : ((sb <= 10) ? 3 : 2);
            for (int ch = 0; ch < frame_ch; ++ch) {
                uint32_t idx = br.read(nbal);
                steps[ch][sb] = lookup_lsf_levels(sb, idx);
            }
        }
        for (int sb = 0; sb < 30; ++sb) {
            for (int ch = 0; ch < frame_ch; ++ch) {
                if (steps[ch][sb] != 0) {
                    scfsi[ch][sb] = static_cast<uint8_t>(br.read(2));
                }
            }
        }
        for (int sb = 0; sb < 30; ++sb) {
            for (int ch = 0; ch < frame_ch; ++ch) {
                if (steps[ch][sb] == 0) continue;
                const uint8_t sc = scfsi[ch][sb];
                if (sc == 0) {
                    sfs[ch][sb][0] = static_cast<uint8_t>(br.read(6));
                    sfs[ch][sb][1] = static_cast<uint8_t>(br.read(6));
                    sfs[ch][sb][2] = static_cast<uint8_t>(br.read(6));
                } else if (sc == 1) {
                    uint8_t a = static_cast<uint8_t>(br.read(6));
                    uint8_t b = static_cast<uint8_t>(br.read(6));
                    sfs[ch][sb][0] = a;
                    sfs[ch][sb][1] = a;
                    sfs[ch][sb][2] = b;
                } else if (sc == 2) {
                    uint8_t a = static_cast<uint8_t>(br.read(6));
                    sfs[ch][sb][0] = a;
                    sfs[ch][sb][1] = a;
                    sfs[ch][sb][2] = a;
                } else {
                    uint8_t a = static_cast<uint8_t>(br.read(6));
                    uint8_t b = static_cast<uint8_t>(br.read(6));
                    sfs[ch][sb][0] = a;
                    sfs[ch][sb][1] = b;
                    sfs[ch][sb][2] = b;
                }
            }
        }
        if (!br.ok()) break;

        for (int gr = 0; gr < 12; ++gr) {
            const int pidx = gr >> 2;
            float subband[2][3][32] = {};

            for (int sb = 0; sb < 30; ++sb) {
                for (int ch = 0; ch < frame_ch; ++ch) {
                    const int lv = steps[ch][sb];
                    if (lv == 0) continue;
                    int cs[3] = { 0, 0, 0 };
                    if (lv == 3 || lv == 5 || lv == 9) {
                        const int gbits = (lv == 3) ? 5 : ((lv == 5) ? 7 : 10);
                        uint32_t code = br.read(gbits);
                        cs[0] = static_cast<int>(code % static_cast<uint32_t>(lv));
                        code /= static_cast<uint32_t>(lv);
                        cs[1] = static_cast<int>(code % static_cast<uint32_t>(lv));
                        cs[2] = static_cast<int>((code / static_cast<uint32_t>(lv)) % static_cast<uint32_t>(lv));
                    } else {
                        const int b = bits_for_ungrouped(lv);
                        cs[0] = static_cast<int>(br.read(b));
                        cs[1] = static_cast<int>(br.read(b));
                        cs[2] = static_cast<int>(br.read(b));
                    }
                    const float inv_half = 2.0f / static_cast<float>(lv);
                    const float center = static_cast<float>(lv - 1) * 0.5f;
                    const float sf = tbl.sf_table[sfs[ch][sb][pidx]];
                    for (int t = 0; t < 3; ++t) {
                        subband[ch][t][sb] = (static_cast<float>(cs[t]) - center) * inv_half * sf;
                    }
                }
            }
            if (!br.ok()) break;

            for (int t = 0; t < 3; ++t) {
                int16_t synth_out[2][32] = {};
                for (int ch = 0; ch < frame_ch; ++ch) {
                    v_head[ch] = (v_head[ch] + 1024u - 64u) & 1023u;
                    const size_t vh = v_head[ch];
                    const float* S = subband[ch][t];
                    for (int i = 0; i < 64; ++i) {
                        float acc = 0.0f;
                        const float* crow = tbl.syn_cos[i];
                        for (int k = 0; k < 30; ++k) {
                            acc += crow[k] * S[k];
                        }
                        v_ring[ch][(vh + static_cast<size_t>(i)) & 1023u] = acc;
                    }
                    float U[512];
                    for (int m = 0; m < 8; ++m) {
                        const size_t base = static_cast<size_t>(m) * 128u;
                        for (int j = 0; j < 32; ++j) {
                            U[m * 64 + j]      = v_ring[ch][(vh + base + static_cast<size_t>(j)) & 1023u];
                            U[m * 64 + 32 + j] = v_ring[ch][(vh + base + 96u + static_cast<size_t>(j)) & 1023u];
                        }
                    }
                    for (int j = 0; j < 32; ++j) {
                        float sum = 0.0f;
                        for (int m = 0; m < 16; ++m) {
                            const int idx = j + 32 * m;
                            sum += U[idx] * tbl.d_win[idx];
                        }
                        synth_out[ch][j] = float_to_s16(sum);
                    }
                }
                for (int j = 0; j < 32; ++j) {
                    if (hdr_channels == 1) {
                        out_pcm.push_back(synth_out[0][j]);
                    } else {
                        out_pcm.push_back(synth_out[0][j]);
                        out_pcm.push_back((frame_ch == 2) ? synth_out[1][j] : synth_out[0][j]);
                    }
                }
            }
        }
        if (!br.ok()) break;

        pos = br.align_byte();
    }

    if (target_pcm_samples != SIZE_MAX && out_pcm.size() > target_pcm_samples) {
        out_pcm.resize(target_pcm_samples);
    }
    return !out_pcm.empty();
}

} // namespace bfe
