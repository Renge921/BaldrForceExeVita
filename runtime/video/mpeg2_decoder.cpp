#include "mpeg2_decoder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

namespace bfe {

namespace {

// ---------------------------------------------------------------------------
// Fast bit reader for MPEG-2 Video Elementary Stream
// ---------------------------------------------------------------------------
struct BitReader {
    const uint8_t* data = nullptr;
    size_t         size = 0;
    size_t         byte_pos = 0;
    uint64_t       cache = 0;
    int            bits_left = 0;

    BitReader(const uint8_t* p, size_t n) : data(p), size(n) { refill(); }

    inline void refill() {
        while (bits_left <= 56 && byte_pos < size) {
            cache = (cache << 8) | data[byte_pos++];
            bits_left += 8;
        }
    }

    inline uint32_t peek(int n) {
        if (bits_left < n) refill();
        if (bits_left >= n) {
            uint64_t mask = (n >= 64) ? ~0ull : ((1ull << n) - 1ull);
            return static_cast<uint32_t>((cache >> (bits_left - n)) & mask);
        }
        uint64_t mask = (n >= 64) ? ~0ull : ((1ull << n) - 1ull);
        return static_cast<uint32_t>((cache << (n - bits_left)) & mask);
    }

    inline void skip(int n) {
        if (bits_left < n) refill();
        bits_left = std::max(0, bits_left - n);
    }

    inline uint32_t read(int n) {
        uint32_t v = peek(n);
        skip(n);
        return v;
    }

    inline bool eof() const { return byte_pos >= size && bits_left <= 0; }
};

// ---------------------------------------------------------------------------
// ISO/IEC 13818-2 Standard Tables
// ---------------------------------------------------------------------------
constexpr uint8_t kDefaultIntraQMat[64] = {
     8, 16, 19, 22, 26, 27, 29, 34,
    16, 16, 22, 24, 27, 29, 34, 37,
    19, 22, 26, 27, 29, 34, 34, 38,
    22, 22, 26, 27, 29, 34, 37, 40,
    22, 26, 27, 29, 32, 35, 40, 48,
    26, 27, 29, 32, 35, 40, 48, 58,
    26, 27, 29, 34, 38, 46, 56, 69,
    27, 29, 35, 38, 46, 56, 69, 83
};

// Scan orders: [0]=zig-zag (Figure 7-2), [1]=alternate (Figure 7-3)
constexpr uint8_t kScanOrder[2][64] = {
    {
         0,  1,  8, 16,  9,  2,  3, 10,
        17, 24, 32, 25, 18, 11,  4,  5,
        12, 19, 26, 33, 40, 48, 41, 34,
        27, 20, 13,  6,  7, 14, 21, 28,
        35, 42, 49, 56, 57, 50, 43, 36,
        29, 22, 15, 23, 30, 37, 44, 51,
        58, 59, 52, 45, 38, 31, 39, 46,
        53, 60, 61, 54, 47, 55, 62, 63
    },
    {
         0,  8, 16, 24,  1,  9,  2, 10,
        17, 25, 32, 40, 48, 56, 57, 49,
        41, 33, 26, 18,  3, 11,  4, 12,
        19, 27, 34, 42, 50, 58, 35, 43,
        51, 59, 20, 28,  5, 13,  6, 14,
        21, 29, 36, 44, 52, 60, 37, 45,
        53, 61, 22, 30,  7, 15, 23, 31,
        38, 46, 54, 62, 39, 47, 55, 63
    }
};

// Quantizer scale (Table 7-6): [0]=linear, [1]=non-linear
constexpr int kQuantScale[2][32] = {
    {
         0,  2,  4,  6,  8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30,
        32, 34, 36, 38, 40, 42, 44, 46, 48, 50, 52, 54, 56, 58, 60, 62
    },
    {
         0,  1,  2,  3,  4,  5,  6,  7,  8, 10, 12, 14, 16, 18, 20, 22,
        24, 28, 32, 36, 40, 44, 48, 52, 56, 64, 72, 80, 88, 96, 104, 112
    }
};

constexpr double kFrameRates[16] = {
    29.97, 23.976, 24.0, 25.0, 29.97, 30.0, 50.0, 59.94, 60.0,
    29.97, 29.97,  29.97, 29.97, 29.97, 29.97, 29.97
};

// Generic VLC entry + flat lookup table builder
struct VlcDef {
    uint32_t code;
    uint8_t  bits;
    int16_t  val;
};

template <int Bits>
struct VlcLut {
    static constexpr int kSize = 1 << Bits;
    int16_t val[kSize];
    uint8_t len[kSize];

    void build(const VlcDef* defs, size_t count, int16_t invalid = -1) {
        for (int i = 0; i < kSize; ++i) {
            val[i] = invalid;
            len[i] = 0;
        }
        for (size_t i = 0; i < count; ++i) {
            int b = defs[i].bits;
            if (b <= 0 || b > Bits) continue;
            uint32_t base = defs[i].code << (Bits - b);
            uint32_t span = 1u << (Bits - b);
            for (uint32_t k = 0; k < span; ++k) {
                val[base + k] = defs[i].val;
                len[base + k] = static_cast<uint8_t>(b);
            }
        }
    }

    inline int16_t decode(BitReader& br) const {
        uint32_t idx = br.peek(Bits);
        uint8_t l = len[idx];
        if (l == 0) return -1;
        br.skip(l);
        return val[idx];
    }
};

// Table B.1: Macroblock Address Increment (1..33, 34=escape)
constexpr VlcDef kMbaiDefs[] = {
    { 0x1, 1, 1 }, { 0x3, 3, 2 }, { 0x2, 3, 3 }, { 0x3, 4, 4 }, { 0x2, 4, 5 },
    { 0x3, 5, 6 }, { 0x2, 5, 7 }, { 0x7, 7, 8 }, { 0x6, 7, 9 }, { 0xb, 8, 10 },
    { 0xa, 8, 11 }, { 0x9, 8, 12 }, { 0x8, 8, 13 }, { 0x7, 8, 14 }, { 0x6, 8, 15 },
    { 0x17, 10, 16 }, { 0x16, 10, 17 }, { 0x15, 10, 18 }, { 0x14, 10, 19 },
    { 0x13, 10, 20 }, { 0x12, 10, 21 }, { 0x23, 11, 22 }, { 0x22, 11, 23 },
    { 0x21, 11, 24 }, { 0x20, 11, 25 }, { 0x1f, 11, 26 }, { 0x1e, 11, 27 },
    { 0x1d, 11, 28 }, { 0x1c, 11, 29 }, { 0x1b, 11, 30 }, { 0x1a, 11, 31 },
    { 0x19, 11, 32 }, { 0x18, 11, 33 }, { 0x08, 11, 34 }, { 0x0f, 11, 35 } // 34=escape(+33), 35=stuffing
};

// MB type bitflags: bit0=intra, bit1=pattern(CBP), bit2=bwd, bit3=fwd, bit4=quant
enum MbFlags : int {
    MB_INTRA   = 0x01,
    MB_PATTERN = 0x02,
    MB_BWD     = 0x04,
    MB_FWD     = 0x08,
    MB_QUANT   = 0x10
};

// Table B.2 (I), B.3 (P), B.4 (B)
constexpr VlcDef kMbTypeI[] = {
    { 0x1, 1, MB_INTRA },
    { 0x1, 2, MB_INTRA | MB_QUANT }
};
constexpr VlcDef kMbTypeP[] = {
    { 0x1, 1, MB_FWD | MB_PATTERN },
    { 0x1, 2, MB_PATTERN },
    { 0x1, 3, MB_FWD },
    { 0x3, 5, MB_INTRA },
    { 0x2, 5, MB_FWD | MB_PATTERN | MB_QUANT },
    { 0x1, 5, MB_PATTERN | MB_QUANT },
    { 0x1, 6, MB_INTRA | MB_QUANT }
};
constexpr VlcDef kMbTypeB[] = {
    { 0x2, 2, MB_FWD | MB_BWD },
    { 0x3, 2, MB_FWD | MB_BWD | MB_PATTERN },
    { 0x2, 3, MB_BWD },
    { 0x3, 3, MB_BWD | MB_PATTERN },
    { 0x2, 4, MB_FWD },
    { 0x3, 4, MB_FWD | MB_PATTERN },
    { 0x3, 5, MB_INTRA },
    { 0x2, 5, MB_FWD | MB_BWD | MB_PATTERN | MB_QUANT },
    { 0x3, 6, MB_FWD | MB_PATTERN | MB_QUANT },
    { 0x2, 6, MB_BWD | MB_PATTERN | MB_QUANT },
    { 0x1, 6, MB_INTRA | MB_QUANT }
};

// Table B.9: Coded Block Pattern (CBP) 0..63 (ISO/IEC 13818-2 Annex B)
constexpr VlcDef kCbpDefs[] = {
    { 0x01, 9,  0 }, { 0x0b, 5,  1 }, { 0x09, 5,  2 }, { 0x0d, 6,  3 },
    { 0x0d, 4,  4 }, { 0x17, 7,  5 }, { 0x13, 7,  6 }, { 0x1f, 8,  7 },
    { 0x0c, 4,  8 }, { 0x16, 7,  9 }, { 0x12, 7, 10 }, { 0x1e, 8, 11 },
    { 0x13, 5, 12 }, { 0x1b, 8, 13 }, { 0x17, 8, 14 }, { 0x13, 8, 15 },
    { 0x0b, 4, 16 }, { 0x15, 7, 17 }, { 0x11, 7, 18 }, { 0x1d, 8, 19 },
    { 0x11, 5, 20 }, { 0x19, 8, 21 }, { 0x15, 8, 22 }, { 0x11, 8, 23 },
    { 0x0f, 6, 24 }, { 0x0f, 8, 25 }, { 0x0d, 8, 26 }, { 0x03, 9, 27 },
    { 0x0f, 5, 28 }, { 0x0b, 8, 29 }, { 0x07, 8, 30 }, { 0x07, 9, 31 },
    { 0x0a, 4, 32 }, { 0x14, 7, 33 }, { 0x10, 7, 34 }, { 0x1c, 8, 35 },
    { 0x0e, 6, 36 }, { 0x0e, 8, 37 }, { 0x0c, 8, 38 }, { 0x02, 9, 39 },
    { 0x10, 5, 40 }, { 0x18, 8, 41 }, { 0x14, 8, 42 }, { 0x10, 8, 43 },
    { 0x0e, 5, 44 }, { 0x0a, 8, 45 }, { 0x06, 8, 46 }, { 0x06, 9, 47 },
    { 0x12, 5, 48 }, { 0x1a, 8, 49 }, { 0x16, 8, 50 }, { 0x12, 8, 51 },
    { 0x0d, 5, 52 }, { 0x09, 8, 53 }, { 0x05, 8, 54 }, { 0x05, 9, 55 },
    { 0x0c, 5, 56 }, { 0x08, 8, 57 }, { 0x04, 8, 58 }, { 0x04, 9, 59 },
    { 0x07, 3, 60 }, { 0x0a, 5, 61 }, { 0x08, 5, 62 }, { 0x0c, 6, 63 }
};

// Table B.10: Motion Code (-16..+16, ISO/IEC 13818-2 Annex B)
constexpr VlcDef kMotionDefs[] = {
    { 0x01,  1,   0 },
    { 0x02,  3,   1 }, { 0x03,  3,  -1 },
    { 0x02,  4,   2 }, { 0x03,  4,  -2 },
    { 0x02,  5,   3 }, { 0x03,  5,  -3 },
    { 0x06,  7,   4 }, { 0x07,  7,  -4 },
    { 0x0a,  8,   5 }, { 0x0b,  8,  -5 },
    { 0x08,  8,   6 }, { 0x09,  8,  -6 },
    { 0x06,  8,   7 }, { 0x07,  8,  -7 },
    { 0x16, 10,   8 }, { 0x17, 10,  -8 },
    { 0x14, 10,   9 }, { 0x15, 10,  -9 },
    { 0x12, 10,  10 }, { 0x13, 10, -10 },
    { 0x22, 11,  11 }, { 0x23, 11, -11 },
    { 0x20, 11,  12 }, { 0x21, 11, -12 },
    { 0x1e, 11,  13 }, { 0x1f, 11, -13 },
    { 0x1c, 11,  14 }, { 0x1d, 11, -14 },
    { 0x1a, 11,  15 }, { 0x1b, 11, -15 },
    { 0x18, 11,  16 }, { 0x19, 11, -16 }
};

// Table B.12: DCT DC size luminance (0..11)
constexpr VlcDef kDcLumDefs[] = {
    { 0x4, 3, 0 }, { 0x0, 2, 1 }, { 0x1, 2, 2 }, { 0x5, 3, 3 },
    { 0x6, 3, 4 }, { 0xe, 4, 5 }, { 0x1e, 5, 6 }, { 0x3e, 6, 7 },
    { 0x7e, 7, 8 }, { 0xfe, 8, 9 }, { 0x1fe, 9, 10 }, { 0x1ff, 9, 11 }
};

// Table B.13: DCT DC size chrominance (0..11)
constexpr VlcDef kDcChrDefs[] = {
    { 0x0, 2, 0 }, { 0x1, 2, 1 }, { 0x2, 2, 2 }, { 0x6, 3, 3 },
    { 0xe, 4, 4 }, { 0x1e, 5, 5 }, { 0x3e, 6, 6 }, { 0x7e, 7, 7 },
    { 0xfe, 8, 8 }, { 0x1fe, 9, 9 }, { 0x3fe, 10, 10 }, { 0x3ff, 10, 11 }
};

// DCT Run/Level encoding: val = (run << 8) | level, or EOB=0x7FFF, ESC=0x7FFE
constexpr int16_t kDctEob = 0x7FFF;
constexpr int16_t kDctEsc = 0x7FFE;
constexpr int16_t rl(int r, int l) { return static_cast<int16_t>((r << 8) | l); }

// Table B.14 (MPEG-1 / MPEG-2 non-intra and intra_vlc_format==0)
// Codes omit the trailing sign bit 's' (handled after VLC match); EOB and ESC have no sign bit.
constexpr VlcDef kDctB14Defs[] = {
    { 0x2, 2, kDctEob },
    { 0x3, 2, rl(0, 1) },
    { 0x3, 3, rl(1, 1) },
    { 0x4, 4, rl(0, 2) }, { 0x5, 4, rl(2, 1) },
    { 0x5, 5, rl(0, 3) }, { 0x6, 5, rl(4, 1) }, { 0x7, 5, rl(3, 1) },
    { 0x1, 6, kDctEsc },
    { 0x4, 6, rl(7, 1) }, { 0x5, 6, rl(6, 1) }, { 0x6, 6, rl(1, 2) }, { 0x7, 6, rl(5, 1) },
    { 0x4, 7, rl(2, 2) }, { 0x5, 7, rl(9, 1) }, { 0x6, 7, rl(0, 4) }, { 0x7, 7, rl(8, 1) },
    { 0x20, 8, rl(13, 1) }, { 0x21, 8, rl(0, 6) }, { 0x22, 8, rl(12, 1) }, { 0x23, 8, rl(11, 1) },
    { 0x24, 8, rl(3, 2) },  { 0x25, 8, rl(1, 3) }, { 0x26, 8, rl(0, 5) },  { 0x27, 8, rl(10, 1) },
    // All 10..16-bit codes start with 6 leading zeros (000000...)
    { 0x08, 10, rl(16, 1) }, { 0x09, 10, rl(5, 2) },  { 0x0a, 10, rl(0, 7) },  { 0x0b, 10, rl(2, 3) },
    { 0x0c, 10, rl(1, 4) },  { 0x0d, 10, rl(15, 1) }, { 0x0e, 10, rl(14, 1) }, { 0x0f, 10, rl(4, 2) },
    { 0x10, 12, rl(0, 11) }, { 0x11, 12, rl(8, 2) },  { 0x12, 12, rl(4, 3) },  { 0x13, 12, rl(0, 10) },
    { 0x14, 12, rl(2, 4) },  { 0x15, 12, rl(7, 2) },  { 0x16, 12, rl(21, 1) }, { 0x17, 12, rl(20, 1) },
    { 0x18, 12, rl(0, 9) },  { 0x19, 12, rl(19, 1) }, { 0x1a, 12, rl(18, 1) }, { 0x1b, 12, rl(1, 5) },
    { 0x1c, 12, rl(3, 3) },  { 0x1d, 12, rl(0, 8) },  { 0x1e, 12, rl(6, 2) },  { 0x1f, 12, rl(17, 1) },
    { 0x10, 13, rl(10, 2) }, { 0x11, 13, rl(9, 2) },  { 0x12, 13, rl(5, 3) },  { 0x13, 13, rl(3, 4) },
    { 0x14, 13, rl(2, 5) },  { 0x15, 13, rl(1, 7) },  { 0x16, 13, rl(1, 6) },  { 0x17, 13, rl(0, 15) },
    { 0x18, 13, rl(0, 14) }, { 0x19, 13, rl(0, 13) }, { 0x1a, 13, rl(0, 12) }, { 0x1b, 13, rl(26, 1) },
    { 0x1c, 13, rl(25, 1) }, { 0x1d, 13, rl(24, 1) }, { 0x1e, 13, rl(23, 1) }, { 0x1f, 13, rl(22, 1) },
    { 0x10, 14, rl(0, 31) }, { 0x11, 14, rl(0, 30) }, { 0x12, 14, rl(0, 29) }, { 0x13, 14, rl(0, 28) },
    { 0x14, 14, rl(0, 27) }, { 0x15, 14, rl(0, 26) }, { 0x16, 14, rl(0, 25) }, { 0x17, 14, rl(0, 24) },
    { 0x18, 14, rl(0, 23) }, { 0x19, 14, rl(0, 22) }, { 0x1a, 14, rl(0, 21) }, { 0x1b, 14, rl(0, 20) },
    { 0x1c, 14, rl(0, 19) }, { 0x1d, 14, rl(0, 18) }, { 0x1e, 14, rl(0, 17) }, { 0x1f, 14, rl(0, 16) },
    { 0x10, 15, rl(0, 40) }, { 0x11, 15, rl(0, 39) }, { 0x12, 15, rl(0, 38) }, { 0x13, 15, rl(0, 37) },
    { 0x14, 15, rl(0, 36) }, { 0x15, 15, rl(0, 35) }, { 0x16, 15, rl(0, 34) }, { 0x17, 15, rl(0, 33) },
    { 0x18, 15, rl(0, 32) }, { 0x19, 15, rl(1, 14) }, { 0x1a, 15, rl(1, 13) }, { 0x1b, 15, rl(1, 12) },
    { 0x1c, 15, rl(1, 11) }, { 0x1d, 15, rl(1, 10) }, { 0x1e, 15, rl(1, 9) },  { 0x1f, 15, rl(1, 8) },
    { 0x10, 16, rl(1, 18) }, { 0x11, 16, rl(1, 17) }, { 0x12, 16, rl(1, 16) }, { 0x13, 16, rl(1, 15) },
    { 0x14, 16, rl(6, 3) },  { 0x15, 16, rl(16, 2) }, { 0x16, 16, rl(15, 2) }, { 0x17, 16, rl(14, 2) },
    { 0x18, 16, rl(13, 2) }, { 0x19, 16, rl(12, 2) }, { 0x1a, 16, rl(11, 2) }, { 0x1b, 16, rl(31, 1) },
    { 0x1c, 16, rl(30, 1) }, { 0x1d, 16, rl(29, 1) }, { 0x1e, 16, rl(28, 1) }, { 0x1f, 16, rl(27, 1) }
};

// Table B.15 (MPEG-2 intra_vlc_format==1, ISO/IEC 13818-2 Annex B, all 113 entries)
constexpr VlcDef kDctB15Defs[] = {
    { 0x02,  2, rl(0,  1) }, { 0x06,  3, rl(0,  2) }, { 0x07,  4, rl(0,  3) }, { 0x1c,  5, rl(0,  4) },
    { 0x1d,  5, rl(0,  5) }, { 0x05,  6, rl(0,  6) }, { 0x04,  6, rl(0,  7) }, { 0x7b,  7, rl(0,  8) },
    { 0x7c,  7, rl(0,  9) }, { 0x23,  8, rl(0, 10) }, { 0x22,  8, rl(0, 11) }, { 0xfa,  8, rl(0, 12) },
    { 0xfb,  8, rl(0, 13) }, { 0xfe,  8, rl(0, 14) }, { 0xff,  8, rl(0, 15) }, { 0x1f, 14, rl(0, 16) },
    { 0x1e, 14, rl(0, 17) }, { 0x1d, 14, rl(0, 18) }, { 0x1c, 14, rl(0, 19) }, { 0x1b, 14, rl(0, 20) },
    { 0x1a, 14, rl(0, 21) }, { 0x19, 14, rl(0, 22) }, { 0x18, 14, rl(0, 23) }, { 0x17, 14, rl(0, 24) },
    { 0x16, 14, rl(0, 25) }, { 0x15, 14, rl(0, 26) }, { 0x14, 14, rl(0, 27) }, { 0x13, 14, rl(0, 28) },
    { 0x12, 14, rl(0, 29) }, { 0x11, 14, rl(0, 30) }, { 0x10, 14, rl(0, 31) }, { 0x18, 15, rl(0, 32) },
    { 0x17, 15, rl(0, 33) }, { 0x16, 15, rl(0, 34) }, { 0x15, 15, rl(0, 35) }, { 0x14, 15, rl(0, 36) },
    { 0x13, 15, rl(0, 37) }, { 0x12, 15, rl(0, 38) }, { 0x11, 15, rl(0, 39) }, { 0x10, 15, rl(0, 40) },
    { 0x02,  3, rl(1,  1) }, { 0x06,  5, rl(1,  2) }, { 0x79,  7, rl(1,  3) }, { 0x27,  8, rl(1,  4) },
    { 0x20,  8, rl(1,  5) }, { 0x16, 13, rl(1,  6) }, { 0x15, 13, rl(1,  7) }, { 0x1f, 15, rl(1,  8) },
    { 0x1e, 15, rl(1,  9) }, { 0x1d, 15, rl(1, 10) }, { 0x1c, 15, rl(1, 11) }, { 0x1b, 15, rl(1, 12) },
    { 0x1a, 15, rl(1, 13) }, { 0x19, 15, rl(1, 14) }, { 0x13, 16, rl(1, 15) }, { 0x12, 16, rl(1, 16) },
    { 0x11, 16, rl(1, 17) }, { 0x10, 16, rl(1, 18) },
    { 0x05,  5, rl(2,  1) }, { 0x07,  7, rl(2,  2) }, { 0xfc,  8, rl(2,  3) }, { 0x0c, 10, rl(2,  4) },
    { 0x14, 13, rl(2,  5) }, { 0x07,  5, rl(3,  1) }, { 0x26,  8, rl(3,  2) }, { 0x1c, 12, rl(3,  3) },
    { 0x13, 13, rl(3,  4) }, { 0x06,  6, rl(4,  1) }, { 0xfd,  8, rl(4,  2) }, { 0x12, 12, rl(4,  3) },
    { 0x07,  6, rl(5,  1) }, { 0x04,  9, rl(5,  2) }, { 0x12, 13, rl(5,  3) }, { 0x06,  7, rl(6,  1) },
    { 0x1e, 12, rl(6,  2) }, { 0x14, 16, rl(6,  3) }, { 0x04,  7, rl(7,  1) }, { 0x15, 12, rl(7,  2) },
    { 0x05,  7, rl(8,  1) }, { 0x11, 12, rl(8,  2) }, { 0x78,  7, rl(9,  1) }, { 0x11, 13, rl(9,  2) },
    { 0x7a,  7, rl(10, 1) }, { 0x10, 13, rl(10, 2) }, { 0x21,  8, rl(11, 1) }, { 0x1a, 16, rl(11, 2) },
    { 0x25,  8, rl(12, 1) }, { 0x19, 16, rl(12, 2) }, { 0x24,  8, rl(13, 1) }, { 0x18, 16, rl(13, 2) },
    { 0x05,  9, rl(14, 1) }, { 0x17, 16, rl(14, 2) }, { 0x07,  9, rl(15, 1) }, { 0x16, 16, rl(15, 2) },
    { 0x0d, 10, rl(16, 1) }, { 0x15, 16, rl(16, 2) },
    { 0x1f, 12, rl(17, 1) }, { 0x1a, 12, rl(18, 1) }, { 0x19, 12, rl(19, 1) }, { 0x17, 12, rl(20, 1) },
    { 0x16, 12, rl(21, 1) }, { 0x1f, 13, rl(22, 1) }, { 0x1e, 13, rl(23, 1) }, { 0x1d, 13, rl(24, 1) },
    { 0x1c, 13, rl(25, 1) }, { 0x1b, 13, rl(26, 1) }, { 0x1f, 16, rl(27, 1) }, { 0x1e, 16, rl(28, 1) },
    { 0x1d, 16, rl(29, 1) }, { 0x1c, 16, rl(30, 1) }, { 0x1b, 16, rl(31, 1) },
    { 0x01,  6, kDctEsc },
    { 0x06,  4, kDctEob }
};

struct Mpeg2Tables {
    VlcLut<11> mbai;
    VlcLut<6>  mb_i, mb_p, mb_b;
    VlcLut<9>  cbp;
    VlcLut<11> motion;
    VlcLut<9>  dc_lum;
    VlcLut<10> dc_chr;
    VlcLut<8>  dct_b14_hi;   // 2..8 bit codes (never start with 000000)
    VlcLut<8>  dct_b15_hi;   // 2..8 bit codes (never start with 000000)
    // 9..16 bit codes all start with 6 leading zeros (000000...); decode via 10-bit subtable after 6 zeros
    VlcLut<10> dct_b14_long;
    VlcLut<10> dct_b15_long;

    Mpeg2Tables() {
        mbai.build(kMbaiDefs, sizeof(kMbaiDefs) / sizeof(kMbaiDefs[0]));
        mb_i.build(kMbTypeI, sizeof(kMbTypeI) / sizeof(kMbTypeI[0]));
        mb_p.build(kMbTypeP, sizeof(kMbTypeP) / sizeof(kMbTypeP[0]));
        mb_b.build(kMbTypeB, sizeof(kMbTypeB) / sizeof(kMbTypeB[0]));
        cbp.build(kCbpDefs, sizeof(kCbpDefs) / sizeof(kCbpDefs[0]));
        motion.build(kMotionDefs, sizeof(kMotionDefs) / sizeof(kMotionDefs[0]), 999);
        dc_lum.build(kDcLumDefs, sizeof(kDcLumDefs) / sizeof(kDcLumDefs[0]));
        dc_chr.build(kDcChrDefs, sizeof(kDcChrDefs) / sizeof(kDcChrDefs[0]));

        // Build short (<=8 bit) and long (9..16 bit, after 6 zero bits) DCT tables
        std::vector<VlcDef> b14_s, b14_l, b15_s, b15_l;
        for (const auto& d : kDctB14Defs) {
            if (d.bits <= 8) b14_s.push_back(d);
            else b14_l.push_back({ d.code, static_cast<uint8_t>(d.bits - 6), d.val });
        }
        for (const auto& d : kDctB15Defs) {
            if (d.bits <= 8) b15_s.push_back(d);
            else b15_l.push_back({ d.code, static_cast<uint8_t>(d.bits - 6), d.val });
        }
        dct_b14_hi.build(b14_s.data(), b14_s.size());
        dct_b14_long.build(b14_l.data(), b14_l.size());
        dct_b15_hi.build(b15_s.data(), b15_s.size());
        dct_b15_long.build(b15_l.data(), b15_l.size());
    }
};

const Mpeg2Tables& get_tables() {
    static const Mpeg2Tables t;
    return t;
}

inline int16_t decode_dct_vlc(BitReader& br, bool use_b15) {
    const auto& t = get_tables();
    uint32_t p8 = br.peek(8);
    if ((p8 >> 2) == 0u) { // 6 leading zeros -> 9..16 bit code
        br.skip(6);
        return (use_b15 ? t.dct_b15_long : t.dct_b14_long).decode(br);
    }
    const auto& lut = use_b15 ? t.dct_b15_hi : t.dct_b14_hi;
    uint8_t l = lut.len[p8];
    if (l == 0) return -1;
    br.skip(l);
    return lut.val[p8];
}

// ---------------------------------------------------------------------------
// Fast integer 8x8 2D IDCT (Chen-Wang / IEEE-1180 accurate fixed-point)
// ---------------------------------------------------------------------------
constexpr int kW1 = 2841; // 2048*sqrt(2)*cos(1*pi/16)
constexpr int kW2 = 2676; // 2048*sqrt(2)*cos(2*pi/16)
constexpr int kW3 = 2408; // 2048*sqrt(2)*cos(3*pi/16)
constexpr int kW5 = 1609; // 2048*sqrt(2)*cos(5*pi/16)
constexpr int kW6 = 1108; // 2048*sqrt(2)*cos(6*pi/16)
constexpr int kW7 = 565;  // 2048*sqrt(2)*cos(7*pi/16)

static void idct_row(int16_t* blk) {
    int x0 = blk[0], x1 = blk[4] << 11, x2 = blk[6], x3 = blk[2];
    int x4 = blk[1], x5 = blk[7], x6 = blk[5], x7 = blk[3];
    if (!(x1 | x2 | x3 | x4 | x5 | x6 | x7)) {
        if (x0 == 0) return;
        int16_t v = static_cast<int16_t>(x0 << 3);
        blk[0] = blk[1] = blk[2] = blk[3] = blk[4] = blk[5] = blk[6] = blk[7] = v;
        return;
    }
    x0 = (x0 << 11) + 128;
    int x8 = kW7 * (x4 + x5);
    x4 = x8 + (kW1 - kW7) * x4;
    x5 = x8 - (kW1 + kW7) * x5;
    x8 = kW3 * (x6 + x7);
    x6 = x8 - (kW3 - kW5) * x6;
    x7 = x8 - (kW3 + kW5) * x7;

    x8 = x0 + x1; x0 -= x1;
    x1 = kW6 * (x3 + x2);
    x2 = x1 - (kW2 + kW6) * x2;
    x3 = x1 + (kW2 - kW6) * x3;
    x1 = x4 + x6; x4 -= x6;
    x6 = x5 + x7; x5 -= x7;

    x7 = x8 + x3; x8 -= x3;
    x3 = x0 + x2; x0 -= x2;
    x2 = (181 * (x4 + x5) + 128) >> 8;
    x4 = (181 * (x4 - x5) + 128) >> 8;

    blk[0] = static_cast<int16_t>((x7 + x1) >> 8);
    blk[1] = static_cast<int16_t>((x3 + x2) >> 8);
    blk[2] = static_cast<int16_t>((x0 + x4) >> 8);
    blk[3] = static_cast<int16_t>((x8 + x6) >> 8);
    blk[4] = static_cast<int16_t>((x8 - x6) >> 8);
    blk[5] = static_cast<int16_t>((x0 - x4) >> 8);
    blk[6] = static_cast<int16_t>((x3 - x2) >> 8);
    blk[7] = static_cast<int16_t>((x7 - x1) >> 8);
}

static void idct_col(int16_t* blk) {
    int x0 = blk[8 * 0], x1 = blk[8 * 4] << 8, x2 = blk[8 * 6], x3 = blk[8 * 2];
    int x4 = blk[8 * 1], x5 = blk[8 * 7], x6 = blk[8 * 5], x7 = blk[8 * 3];
    if (!(x1 | x2 | x3 | x4 | x5 | x6 | x7)) {
        int16_t v = static_cast<int16_t>((x0 + 32) >> 6);
        blk[8*0] = blk[8*1] = blk[8*2] = blk[8*3] = blk[8*4] = blk[8*5] = blk[8*6] = blk[8*7] = v;
        return;
    }
    x0 = (x0 << 8) + 8192;
    int x8 = kW7 * (x4 + x5) + 4;
    x4 = (x8 + (kW1 - kW7) * x4) >> 3;
    x5 = (x8 - (kW1 + kW7) * x5) >> 3;
    x8 = kW3 * (x6 + x7) + 4;
    x6 = (x8 - (kW3 - kW5) * x6) >> 3;
    x7 = (x8 - (kW3 + kW5) * x7) >> 3;

    x8 = x0 + x1; x0 -= x1;
    x1 = kW6 * (x3 + x2) + 4;
    x2 = (x1 - (kW2 + kW6) * x2) >> 3;
    x3 = (x1 + (kW2 - kW6) * x3) >> 3;
    x1 = x4 + x6; x4 -= x6;
    x6 = x5 + x7; x5 -= x7;

    x7 = x8 + x3; x8 -= x3;
    x3 = x0 + x2; x0 -= x2;
    x2 = (181 * (x4 + x5) + 128) >> 8;
    x4 = (181 * (x4 - x5) + 128) >> 8;

    blk[8 * 0] = static_cast<int16_t>((x7 + x1) >> 14);
    blk[8 * 1] = static_cast<int16_t>((x3 + x2) >> 14);
    blk[8 * 2] = static_cast<int16_t>((x0 + x4) >> 14);
    blk[8 * 3] = static_cast<int16_t>((x8 + x6) >> 14);
    blk[8 * 4] = static_cast<int16_t>((x8 - x6) >> 14);
    blk[8 * 5] = static_cast<int16_t>((x0 - x4) >> 14);
    blk[8 * 6] = static_cast<int16_t>((x3 - x2) >> 14);
    blk[8 * 7] = static_cast<int16_t>((x7 - x1) >> 14);
}

static void idct_8x8(int16_t* blk) {
    for (int i = 0; i < 8; ++i) idct_row(blk + i * 8);
    for (int i = 0; i < 8; ++i) idct_col(blk + i);
}

inline uint8_t clamp_u8(int v) {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return static_cast<uint8_t>(v);
}

// ---------------------------------------------------------------------------
// Motion compensation helpers (supports frame & field strides + half-pel)
// ---------------------------------------------------------------------------
static void mc_block(uint8_t* dst, int dst_stride,
                     const uint8_t* ref, int ref_stride, int ref_w, int ref_h,
                     int dst_x, int dst_y, int mv_x, int mv_y,
                     int bw, int bh, bool average) {
    int sx = dst_x + (mv_x >> 1);
    int sy = dst_y + (mv_y >> 1);
    int hx = mv_x & 1;
    int hy = mv_y & 1;

    // Clamp base coordinates safely inside reference plane
    int max_x = ref_w - 1;
    int max_y = ref_h - 1;
    auto sample = [&](int x, int y) -> int {
        if (x < 0) x = 0; else if (x > max_x) x = max_x;
        if (y < 0) y = 0; else if (y > max_y) y = max_y;
        return ref[y * ref_stride + x];
    };

    bool fast = (sx >= 0 && sy >= 0 && sx + bw + hx <= ref_w && sy + bh + hy <= ref_h);
    if (fast) {
        const uint8_t* sp = ref + sy * ref_stride + sx;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
        if (bw == 16) {
            if (!hx && !hy) {
                for (int y = 0; y < bh; ++y) {
                    uint8_t* d = dst + y * dst_stride;
                    const uint8_t* s = sp + y * ref_stride;
                    uint8x16_t vs = vld1q_u8(s);
                    vst1q_u8(d, average ? vrhaddq_u8(vld1q_u8(d), vs) : vs);
                }
            } else if (hx && !hy) {
                for (int y = 0; y < bh; ++y) {
                    uint8_t* d = dst + y * dst_stride;
                    const uint8_t* s = sp + y * ref_stride;
                    uint8x16_t p = vrhaddq_u8(vld1q_u8(s), vld1q_u8(s + 1));
                    vst1q_u8(d, average ? vrhaddq_u8(vld1q_u8(d), p) : p);
                }
            } else if (!hx && hy) {
                for (int y = 0; y < bh; ++y) {
                    uint8_t* d = dst + y * dst_stride;
                    const uint8_t* s0 = sp + y * ref_stride;
                    const uint8_t* s1 = s0 + ref_stride;
                    uint8x16_t p = vrhaddq_u8(vld1q_u8(s0), vld1q_u8(s1));
                    vst1q_u8(d, average ? vrhaddq_u8(vld1q_u8(d), p) : p);
                }
            } else {
                for (int y = 0; y < bh; ++y) {
                    uint8_t* d = dst + y * dst_stride;
                    const uint8_t* s0 = sp + y * ref_stride;
                    const uint8_t* s1 = s0 + ref_stride;
                    uint16x8_t lo = vaddq_u16(vaddl_u8(vld1_u8(s0), vld1_u8(s0 + 1)),
                                              vaddl_u8(vld1_u8(s1), vld1_u8(s1 + 1)));
                    uint16x8_t hi = vaddq_u16(vaddl_u8(vld1_u8(s0 + 8), vld1_u8(s0 + 9)),
                                              vaddl_u8(vld1_u8(s1 + 8), vld1_u8(s1 + 9)));
                    uint8x16_t p = vcombine_u8(vrshrn_n_u16(lo, 2), vrshrn_n_u16(hi, 2));
                    vst1q_u8(d, average ? vrhaddq_u8(vld1q_u8(d), p) : p);
                }
            }
            return;
        } else if (bw == 8) {
            if (!hx && !hy) {
                for (int y = 0; y < bh; ++y) {
                    uint8_t* d = dst + y * dst_stride;
                    const uint8_t* s = sp + y * ref_stride;
                    uint8x8_t vs = vld1_u8(s);
                    vst1_u8(d, average ? vrhadd_u8(vld1_u8(d), vs) : vs);
                }
            } else if (hx && !hy) {
                for (int y = 0; y < bh; ++y) {
                    uint8_t* d = dst + y * dst_stride;
                    const uint8_t* s = sp + y * ref_stride;
                    uint8x8_t p = vrhadd_u8(vld1_u8(s), vld1_u8(s + 1));
                    vst1_u8(d, average ? vrhadd_u8(vld1_u8(d), p) : p);
                }
            } else if (!hx && hy) {
                for (int y = 0; y < bh; ++y) {
                    uint8_t* d = dst + y * dst_stride;
                    const uint8_t* s0 = sp + y * ref_stride;
                    const uint8_t* s1 = s0 + ref_stride;
                    uint8x8_t p = vrhadd_u8(vld1_u8(s0), vld1_u8(s1));
                    vst1_u8(d, average ? vrhadd_u8(vld1_u8(d), p) : p);
                }
            } else {
                for (int y = 0; y < bh; ++y) {
                    uint8_t* d = dst + y * dst_stride;
                    const uint8_t* s0 = sp + y * ref_stride;
                    const uint8_t* s1 = s0 + ref_stride;
                    uint16x8_t sum = vaddq_u16(vaddl_u8(vld1_u8(s0), vld1_u8(s0 + 1)),
                                               vaddl_u8(vld1_u8(s1), vld1_u8(s1 + 1)));
                    uint8x8_t p = vrshrn_n_u16(sum, 2);
                    vst1_u8(d, average ? vrhadd_u8(vld1_u8(d), p) : p);
                }
            }
            return;
        }
#endif
        if (!hx && !hy) {
            for (int y = 0; y < bh; ++y) {
                uint8_t* d = dst + y * dst_stride;
                const uint8_t* s = sp + y * ref_stride;
                if (!average) {
                    std::memcpy(d, s, static_cast<size_t>(bw));
                } else {
                    for (int x = 0; x < bw; ++x) d[x] = static_cast<uint8_t>((d[x] + s[x] + 1) >> 1);
                }
            }
        } else if (hx && !hy) {
            for (int y = 0; y < bh; ++y) {
                uint8_t* d = dst + y * dst_stride;
                const uint8_t* s = sp + y * ref_stride;
                if (!average) {
                    for (int x = 0; x < bw; ++x) d[x] = static_cast<uint8_t>((s[x] + s[x + 1] + 1) >> 1);
                } else {
                    for (int x = 0; x < bw; ++x) {
                        int p = (s[x] + s[x + 1] + 1) >> 1;
                        d[x] = static_cast<uint8_t>((d[x] + p + 1) >> 1);
                    }
                }
            }
        } else if (!hx && hy) {
            for (int y = 0; y < bh; ++y) {
                uint8_t* d = dst + y * dst_stride;
                const uint8_t* s0 = sp + y * ref_stride;
                const uint8_t* s1 = s0 + ref_stride;
                if (!average) {
                    for (int x = 0; x < bw; ++x) d[x] = static_cast<uint8_t>((s0[x] + s1[x] + 1) >> 1);
                } else {
                    for (int x = 0; x < bw; ++x) {
                        int p = (s0[x] + s1[x] + 1) >> 1;
                        d[x] = static_cast<uint8_t>((d[x] + p + 1) >> 1);
                    }
                }
            }
        } else {
            for (int y = 0; y < bh; ++y) {
                uint8_t* d = dst + y * dst_stride;
                const uint8_t* s0 = sp + y * ref_stride;
                const uint8_t* s1 = s0 + ref_stride;
                if (!average) {
                    for (int x = 0; x < bw; ++x) d[x] = static_cast<uint8_t>((s0[x] + s0[x + 1] + s1[x] + s1[x + 1] + 2) >> 2);
                } else {
                    for (int x = 0; x < bw; ++x) {
                        int p = (s0[x] + s0[x + 1] + s1[x] + s1[x + 1] + 2) >> 2;
                        d[x] = static_cast<uint8_t>((d[x] + p + 1) >> 1);
                    }
                }
            }
        }
        return;
    }

    // Border-clamped fallback
    for (int y = 0; y < bh; ++y) {
        uint8_t* d = dst + y * dst_stride;
        for (int x = 0; x < bw; ++x) {
            int p;
            if (!hx && !hy) p = sample(sx + x, sy + y);
            else if (hx && !hy) p = (sample(sx + x, sy + y) + sample(sx + x + 1, sy + y) + 1) >> 1;
            else if (!hx && hy) p = (sample(sx + x, sy + y) + sample(sx + x, sy + y + 1) + 1) >> 1;
            else p = (sample(sx + x, sy + y) + sample(sx + x + 1, sy + y) +
                      sample(sx + x, sy + y + 1) + sample(sx + x + 1, sy + y + 1) + 2) >> 2;
            d[x] = average ? static_cast<uint8_t>((d[x] + p + 1) >> 1) : static_cast<uint8_t>(p);
        }
    }
}

// Decode one MPEG-2 motion vector component (ISO/IEC 13818-2 7.6.3.1)
static int decode_mv_comp(BitReader& br, int& pmv, int f_code, int v_shift) {
    int r_size = std::max(0, f_code - 1);
    int f = 1 << r_size;
    int high = (16 * f) - 1;
    int low  = -(16 * f);
    int range = 32 * f;

    int code = get_tables().motion.decode(br);
    if (code == 999) return pmv >> v_shift;

    int delta = 0;
    if (f == 1 || code == 0) {
        delta = code;
    } else {
        int residual = static_cast<int>(br.read(r_size));
        delta = ((std::abs(code) - 1) * f) + residual + 1;
        if (code < 0) delta = -delta;
    }

    int pred = pmv >> v_shift;
    int vec = pred + delta;
    if (vec < low) vec += range;
    if (vec > high) vec -= range;
    pmv = vec << v_shift;
    return vec;
}

} // namespace

// ---------------------------------------------------------------------------
// BT.601 YUV 4:2:0 -> RGBA8 (ABGR little-endian uint32_t) conversion helpers
// ---------------------------------------------------------------------------
static inline void yuv420_row_to_rgba8(const uint8_t* py, const uint8_t* pcb, const uint8_t* pcr,
                                       int w, uint32_t* dst) {
    int x = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    const int16x8_t v_y_off = vdupq_n_s16(16);
    const int16x8_t v_c_off = vdupq_n_s16(128);
    const int32x4_t v_128   = vdupq_n_s32(128);
    const uint8x8_t v_alpha = vdup_n_u8(255);
    for (; x + 8 <= w; x += 8) {
        uint8x8_t vy8 = vld1_u8(py + x);
        int16x8_t vy  = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vy8)), v_y_off);

        uint32_t cb4 = 0, cr4 = 0;
        std::memcpy(&cb4, pcb + (x >> 1), 4);
        std::memcpy(&cr4, pcr + (x >> 1), 4);
        uint8x8_t cb_lo = vreinterpret_u8_u32(vdup_n_u32(cb4));
        uint8x8_t cr_lo = vreinterpret_u8_u32(vdup_n_u32(cr4));
        uint8x8_t cb8 = vzip_u8(cb_lo, cb_lo).val[0];
        uint8x8_t cr8 = vzip_u8(cr_lo, cr_lo).val[0];

        int16x8_t vcb = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(cb8)), v_c_off);
        int16x8_t vcr = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(cr8)), v_c_off);

        int32x4_t y_lo = vmlal_n_s16(v_128, vget_low_s16(vy), 298);
        int32x4_t y_hi = vmlal_n_s16(v_128, vget_high_s16(vy), 298);

        int32x4_t r_lo = vmlal_n_s16(y_lo, vget_low_s16(vcr), 409);
        int32x4_t r_hi = vmlal_n_s16(y_hi, vget_high_s16(vcr), 409);
        int32x4_t g_lo = vmlal_n_s16(vmlal_n_s16(y_lo, vget_low_s16(vcb), -100), vget_low_s16(vcr), -208);
        int32x4_t g_hi = vmlal_n_s16(vmlal_n_s16(y_hi, vget_high_s16(vcb), -100), vget_high_s16(vcr), -208);
        int32x4_t b_lo = vmlal_n_s16(y_lo, vget_low_s16(vcb), 516);
        int32x4_t b_hi = vmlal_n_s16(y_hi, vget_high_s16(vcb), 516);

        uint8x8x4_t rgba;
        rgba.val[0] = vqmovun_s16(vcombine_s16(vshrn_n_s32(r_lo, 8), vshrn_n_s32(r_hi, 8)));
        rgba.val[1] = vqmovun_s16(vcombine_s16(vshrn_n_s32(g_lo, 8), vshrn_n_s32(g_hi, 8)));
        rgba.val[2] = vqmovun_s16(vcombine_s16(vshrn_n_s32(b_lo, 8), vshrn_n_s32(b_hi, 8)));
        rgba.val[3] = v_alpha;
        vst4_u8(reinterpret_cast<uint8_t*>(dst + x), rgba);
    }
#endif
    for (; x < w; ++x) {
        int c = static_cast<int>(py[x]) - 16;
        int d = static_cast<int>(pcb[x >> 1]) - 128;
        int e = static_cast<int>(pcr[x >> 1]) - 128;
        int y298 = 298 * c + 128;
        uint32_t r = clamp_u8((y298 + 409 * e) >> 8);
        uint32_t g = clamp_u8((y298 - 100 * d - 208 * e) >> 8);
        uint32_t b = clamp_u8((y298 + 516 * d) >> 8);
        dst[x] = 0xFF000000u | (b << 16) | (g << 8) | r;
    }
}

void Mpeg2Decoder::yuv420_to_rgba8_rows(const uint8_t* y_plane, const uint8_t* cb_plane, const uint8_t* cr_plane,
                                        int w, int y_begin, int y_end, uint32_t* out_rgba) {
    int cw = w >> 1;
    for (int y = y_begin; y < y_end; ++y) {
        const uint8_t* py  = y_plane  + static_cast<size_t>(y) * static_cast<size_t>(w);
        const uint8_t* pcb = cb_plane + static_cast<size_t>(y >> 1) * static_cast<size_t>(cw);
        const uint8_t* pcr = cr_plane + static_cast<size_t>(y >> 1) * static_cast<size_t>(cw);
        uint32_t* dst = out_rgba + static_cast<size_t>(y) * static_cast<size_t>(w);
        yuv420_row_to_rgba8(py, pcb, pcr, w, dst);
    }
}

void Mpeg2Decoder::yuv420_to_rgba8_fields(const uint8_t* y_plane, const uint8_t* cb_plane, const uint8_t* cr_plane,
                                          int w, int h, uint32_t* out_top_rgba, uint32_t* out_bot_rgba) {
    int cw = w >> 1;
    int fh = h >> 1;
    // Sequential pass for Top field (even rows) to keep CDRAM write-combining contiguous
    for (int fy = 0; fy < fh; ++fy) {
        int y = fy * 2;
        const uint8_t* py  = y_plane  + static_cast<size_t>(y) * static_cast<size_t>(w);
        const uint8_t* pcb = cb_plane + static_cast<size_t>(fy) * static_cast<size_t>(cw);
        const uint8_t* pcr = cr_plane + static_cast<size_t>(fy) * static_cast<size_t>(cw);
        yuv420_row_to_rgba8(py, pcb, pcr, w, out_top_rgba + static_cast<size_t>(fy) * static_cast<size_t>(w));
    }
    // Sequential pass for Bottom field (odd rows)
    for (int fy = 0; fy < fh; ++fy) {
        int y = fy * 2 + 1;
        const uint8_t* py  = y_plane  + static_cast<size_t>(y) * static_cast<size_t>(w);
        const uint8_t* pcb = cb_plane + static_cast<size_t>(fy) * static_cast<size_t>(cw);
        const uint8_t* pcr = cr_plane + static_cast<size_t>(fy) * static_cast<size_t>(cw);
        yuv420_row_to_rgba8(py, pcb, pcr, w, out_bot_rgba + static_cast<size_t>(fy) * static_cast<size_t>(w));
    }
}

// ---------------------------------------------------------------------------
// Mpeg2Decoder Implementation (2-core parallel slice decode + YUV->RGBA)
// ---------------------------------------------------------------------------
Mpeg2Decoder::Mpeg2Decoder() {
    (void)get_tables(); // Initialize VLC tables before spawning worker thread
    reset();
    start_worker();
}

Mpeg2Decoder::~Mpeg2Decoder() {
    stop_worker();
}

#if defined(__vita__)
int Mpeg2Decoder::vita_worker_entry(SceSize /*args*/, void* argp) {
    Mpeg2Decoder* self = *reinterpret_cast<Mpeg2Decoder**>(argp);
    while (true) {
        sceKernelWaitSema(self->work_sema_, 1, nullptr);
        if (self->worker_quit_.load(std::memory_order_acquire)) break;
        self->run_worker_job();
        sceKernelSignalSema(self->done_sema_, 1);
    }
    return 0;
}
#endif

void Mpeg2Decoder::start_worker() {
    if (worker_started_) return;
    worker_quit_.store(false, std::memory_order_release);
#if defined(__vita__)
    work_sema_ = sceKernelCreateSema("bfe_mp2_w", 0, 0, 1, nullptr);
    done_sema_ = sceKernelCreateSema("bfe_mp2_d", 0, 0, 1, nullptr);
    if (work_sema_ >= 0 && done_sema_ >= 0) {
        worker_tid_ = sceKernelCreateThread(
            "bfe_mpeg2_w", vita_worker_entry, 0x10000100, 128 * 1024, 0,
            SCE_KERNEL_CPU_MASK_USER_2, nullptr);
        if (worker_tid_ >= 0) {
            Mpeg2Decoder* self = this;
            if (sceKernelStartThread(worker_tid_, sizeof(self), &self) >= 0) {
                worker_started_ = true;
                return;
            }
            sceKernelDeleteThread(worker_tid_);
            worker_tid_ = -1;
        }
    }
    if (work_sema_ >= 0) { sceKernelDeleteSema(work_sema_); work_sema_ = -1; }
    if (done_sema_ >= 0) { sceKernelDeleteSema(done_sema_); done_sema_ = -1; }
#else
    worker_has_job_ = false;
    worker_job_done_ = false;
    worker_thread_ = std::thread([this]() {
        while (true) {
            {
                std::unique_lock<std::mutex> lk(worker_mtx_);
                worker_cv_.wait(lk, [this]() {
                    return worker_has_job_ || worker_quit_.load(std::memory_order_acquire);
                });
                if (worker_quit_.load(std::memory_order_acquire)) break;
                worker_has_job_ = false;
            }
            run_worker_job();
            {
                std::lock_guard<std::mutex> lk(worker_mtx_);
                worker_job_done_ = true;
            }
            worker_cv_.notify_one();
        }
    });
    worker_started_ = true;
#endif
}

void Mpeg2Decoder::stop_worker() {
    if (!worker_started_) return;
    worker_quit_.store(true, std::memory_order_release);
#if defined(__vita__)
    sceKernelSignalSema(work_sema_, 1);
    sceKernelWaitThreadEnd(worker_tid_, nullptr, nullptr);
    sceKernelDeleteThread(worker_tid_);
    sceKernelDeleteSema(work_sema_);
    sceKernelDeleteSema(done_sema_);
    worker_tid_ = -1;
    work_sema_ = -1;
    done_sema_ = -1;
#else
    {
        std::lock_guard<std::mutex> lk(worker_mtx_);
    }
    worker_cv_.notify_one();
    if (worker_thread_.joinable()) worker_thread_.join();
#endif
    worker_started_ = false;
}

void Mpeg2Decoder::run_worker_job() {
    if (worker_task_ == WorkerTask::SLICES) {
        for (size_t i = worker_slice_begin_; i < worker_slice_end_; ++i) {
            const SliceJob& j = pending_slices_[i];
            decode_slice(slice_pool_.data() + j.offset, j.length, j.code);
        }
    } else if (worker_task_ == WorkerTask::YUV_TO_RGBA && worker_yuv_src_) {
        yuv420_to_rgba8_rows(worker_yuv_src_->y.data(),
                             worker_yuv_src_->cb.data(),
                             worker_yuv_src_->cr.data(),
                             width_, worker_yuv_y0_, worker_yuv_y1_,
                             rgba_buf_.data());
    }
}

void Mpeg2Decoder::dispatch_worker(WorkerTask task) {
    worker_task_ = task;
#if defined(__vita__)
    sceKernelSignalSema(work_sema_, 1);
#else
    {
        std::lock_guard<std::mutex> lk(worker_mtx_);
        worker_job_done_ = false;
        worker_has_job_ = true;
    }
    worker_cv_.notify_one();
#endif
}

void Mpeg2Decoder::wait_worker() {
#if defined(__vita__)
    sceKernelWaitSema(done_sema_, 1, nullptr);
#else
    std::unique_lock<std::mutex> lk(worker_mtx_);
    worker_cv_.wait(lk, [this]() { return worker_job_done_; });
#endif
}

void Mpeg2Decoder::reset() {
    width_ = height_ = mb_w_ = mb_h_ = 0;
    fps_ = 29.97;
    is_mpeg2_ = false;
    progressive_seq_ = false;
    std::memcpy(intra_qmat_, kDefaultIntraQMat, 64);
    std::memset(non_intra_qmat_, 16, 64);
    pic_type_ = 0;
    f_code_[0][0] = f_code_[0][1] = f_code_[1][0] = f_code_[1][1] = 1;
    intra_dc_prec_ = 0;
    pic_struct_ = 3;
    top_field_first_ = 1;
    frame_pred_frame_dct_ = 1;
    concealment_mv_ = 0;
    q_scale_type_ = 0;
    intra_vlc_format_ = 0;
    alternate_scan_ = 0;
    progressive_frame_ = 1;
    in_picture_ = false;
    pic_has_slices_ = false;
    ref_fwd_.valid = false;
    ref_bwd_.valid = false;
    cur_frame_.valid = false;
    es_buf_.clear();
    es_pos_ = 0;
    slice_pool_.clear();
    pending_slices_.clear();
}

void Mpeg2Decoder::alloc_frames(int w, int h) {
    int mw = (w + 15) / 16;
    int mh = (h + 15) / 16;
    if (mw == mb_w_ && mh == mb_h_ && width_ == w && height_ == h && !cur_frame_.y.empty()) {
        return;
    }
    width_ = w;
    height_ = h;
    mb_w_ = mw;
    mb_h_ = mh;
    size_t y_sz = static_cast<size_t>(mw * 16) * static_cast<size_t>(mh * 16);
    size_t c_sz = static_cast<size_t>(mw * 8) * static_cast<size_t>(mh * 8);
    auto init_buf = [&](PlaneBuf& b) {
        b.y.assign(y_sz, 16);
        b.cb.assign(c_sz, 128);
        b.cr.assign(c_sz, 128);
        b.valid = false;
    };
    init_buf(ref_fwd_);
    init_buf(ref_bwd_);
    init_buf(cur_frame_);
    rgba_buf_.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 0xFF000000u);
}

void Mpeg2Decoder::emit_frame(const PlaneBuf& fb, const FrameCallback& cb, const YuvFrameCallback& yuv_cb) {
    if (!fb.valid || width_ <= 0 || height_ <= 0) return;
    if (yuv_cb) {
        yuv_cb(fb.y.data(), fb.cb.data(), fb.cr.data(), width_, height_, fb.interlaced, fb.top_field_first);
        return;
    }
    if (!cb) return;
    if (worker_started_ && height_ >= 32) {
        int mid_y = (height_ / 2) & ~1;
        worker_yuv_src_ = &fb;
        worker_yuv_y0_ = mid_y;
        worker_yuv_y1_ = height_;
        dispatch_worker(WorkerTask::YUV_TO_RGBA);
        yuv420_to_rgba8_rows(fb.y.data(), fb.cb.data(), fb.cr.data(), width_, 0, mid_y, rgba_buf_.data());
        wait_worker();
    } else {
        yuv420_to_rgba8_rows(fb.y.data(), fb.cb.data(), fb.cr.data(), width_, 0, height_, rgba_buf_.data());
    }
    cb(rgba_buf_.data(), width_, height_);
}

void Mpeg2Decoder::finish_current_picture(const FrameCallback& cb, const YuvFrameCallback& yuv_cb) {
    if (!in_picture_ || pending_slices_.empty()) {
        in_picture_ = false;
        pic_has_slices_ = false;
        pending_slices_.clear();
        slice_pool_.clear();
        return;
    }

    // Decode all slices in this picture in parallel across Core 0 + worker (Core 2 on Vita)
    size_t n_slices = pending_slices_.size();
    if (worker_started_ && n_slices >= 4u) {
        size_t mid = n_slices / 2u;
        worker_slice_begin_ = mid;
        worker_slice_end_ = n_slices;
        dispatch_worker(WorkerTask::SLICES);
        for (size_t i = 0; i < mid; ++i) {
            const SliceJob& j = pending_slices_[i];
            decode_slice(slice_pool_.data() + j.offset, j.length, j.code);
        }
        wait_worker();
    } else {
        for (size_t i = 0; i < n_slices; ++i) {
            const SliceJob& j = pending_slices_[i];
            decode_slice(slice_pool_.data() + j.offset, j.length, j.code);
        }
    }
    pending_slices_.clear();
    slice_pool_.clear();

    cur_frame_.valid = true;
    cur_frame_.interlaced = (is_mpeg2_ && !progressive_seq_ && !progressive_frame_);
    cur_frame_.top_field_first = (top_field_first_ != 0);
    if (pic_type_ == 1 || pic_type_ == 2) {
        // I or P frame: output the previous backward reference (display order), then shift refs
        if (ref_bwd_.valid) {
            emit_frame(ref_bwd_, cb, yuv_cb);
        }
        std::swap(ref_fwd_, ref_bwd_);
        std::swap(ref_bwd_, cur_frame_);
    } else if (pic_type_ == 3) {
        // B frame: output immediately in display order
        emit_frame(cur_frame_, cb, yuv_cb);
    }
    in_picture_ = false;
    pic_has_slices_ = false;
}

void Mpeg2Decoder::flush(const FrameCallback& cb) {
    if (es_pos_ < es_buf_.size()) {
        // Append sequence end code so the final start-code unit gets processed
        static const uint8_t kEnd[4] = { 0x00, 0x00, 0x01, 0xB7 };
        decode_es(kEnd, 4, cb);
    }
    finish_current_picture(cb, YuvFrameCallback{});
    if (ref_bwd_.valid) {
        emit_frame(ref_bwd_, cb, YuvFrameCallback{});
        ref_bwd_.valid = false;
    }
}

void Mpeg2Decoder::flush_yuv(const YuvFrameCallback& cb) {
    if (es_pos_ < es_buf_.size()) {
        static const uint8_t kEnd[4] = { 0x00, 0x00, 0x01, 0xB7 };
        decode_es_yuv(kEnd, 4, cb);
    }
    finish_current_picture(FrameCallback{}, cb);
    if (ref_bwd_.valid) {
        emit_frame(ref_bwd_, FrameCallback{}, cb);
        ref_bwd_.valid = false;
    }
}

void Mpeg2Decoder::parse_sequence_header(const uint8_t* p, size_t len) {
    if (len < 8) return;
    BitReader br(p, len);
    int w = static_cast<int>(br.read(12));
    int h = static_cast<int>(br.read(12));
    br.skip(4); // aspect_ratio
    int fr_code = static_cast<int>(br.read(4));
    fps_ = kFrameRates[fr_code & 15];
    br.skip(18 + 1 + 10 + 1); // bit_rate, marker, vbv, constrained
    if (br.read(1)) {
        for (int i = 0; i < 64; ++i) intra_qmat_[kScanOrder[0][i]] = static_cast<uint8_t>(br.read(8));
    } else {
        std::memcpy(intra_qmat_, kDefaultIntraQMat, 64);
    }
    if (br.read(1)) {
        for (int i = 0; i < 64; ++i) non_intra_qmat_[kScanOrder[0][i]] = static_cast<uint8_t>(br.read(8));
    } else {
        std::memset(non_intra_qmat_, 16, 64);
    }
    if (w > 0 && h > 0 && w <= 1920 && h <= 1088) {
        alloc_frames(w, h);
    }
}

void Mpeg2Decoder::parse_extension(const uint8_t* p, size_t len) {
    if (len < 2) return;
    BitReader br(p, len);
    int ext_id = static_cast<int>(br.read(4));
    if (ext_id == 1) { // Sequence Extension
        is_mpeg2_ = true;
        br.skip(8); // profile_and_level
        progressive_seq_ = (br.read(1) != 0);
        // chroma_format(2), h_ext(2), v_ext(2)...
    } else if (ext_id == 3) { // Quant Matrix Extension
        if (br.read(1)) {
            for (int i = 0; i < 64; ++i) intra_qmat_[kScanOrder[0][i]] = static_cast<uint8_t>(br.read(8));
        }
        if (br.read(1)) {
            for (int i = 0; i < 64; ++i) non_intra_qmat_[kScanOrder[0][i]] = static_cast<uint8_t>(br.read(8));
        }
    } else if (ext_id == 8) { // Picture Coding Extension
        f_code_[0][0] = static_cast<int>(br.read(4));
        f_code_[0][1] = static_cast<int>(br.read(4));
        f_code_[1][0] = static_cast<int>(br.read(4));
        f_code_[1][1] = static_cast<int>(br.read(4));
        intra_dc_prec_        = static_cast<int>(br.read(2));
        pic_struct_           = static_cast<int>(br.read(2));
        top_field_first_      = static_cast<int>(br.read(1));
        frame_pred_frame_dct_ = static_cast<int>(br.read(1));
        concealment_mv_       = static_cast<int>(br.read(1));
        q_scale_type_         = static_cast<int>(br.read(1));
        intra_vlc_format_     = static_cast<int>(br.read(1));
        alternate_scan_       = static_cast<int>(br.read(1));
        br.skip(1 + 1); // repeat_first_field, chroma_420_type
        progressive_frame_    = static_cast<int>(br.read(1));
    }
}

void Mpeg2Decoder::parse_picture_header(const uint8_t* p, size_t len,
                                        const FrameCallback& cb, const YuvFrameCallback& yuv_cb) {
    finish_current_picture(cb, yuv_cb);
    if (len < 4) return;
    BitReader br(p, len);
    br.skip(10); // temporal_reference
    pic_type_ = static_cast<int>(br.read(3));
    br.skip(16); // vbv_delay
    if (pic_type_ == 2 || pic_type_ == 3) {
        br.skip(1); // full_pel_forward
        f_code_[0][0] = f_code_[0][1] = static_cast<int>(br.read(3));
    }
    if (pic_type_ == 3) {
        br.skip(1); // full_pel_backward
        f_code_[1][0] = f_code_[1][1] = static_cast<int>(br.read(3));
    }
    in_picture_ = (pic_type_ >= 1 && pic_type_ <= 3 && width_ > 0 && height_ > 0);
    pic_has_slices_ = false;
}

void Mpeg2Decoder::decode_slice(const uint8_t* p, size_t len, uint8_t slice_code) {
    if (!in_picture_ || len < 2 || mb_w_ <= 0 || mb_h_ <= 0) return;
    int slice_row = static_cast<int>(slice_code) - 1;
    if (slice_row < 0 || slice_row >= mb_h_) return;

    pic_has_slices_ = true;
    BitReader br(p, len);
    const auto& tbl = get_tables();

    int q_code = static_cast<int>(br.read(5));
    int quant = kQuantScale[q_scale_type_ & 1][q_code & 31];
    if (quant == 0) quant = 1;
    while (br.read(1)) {
        br.skip(8); // extra_information_slice
    }

    int dc_reset = 128 << intra_dc_prec_;
    int dc_pred[3] = { dc_reset, dc_reset, dc_reset };
    int pmv[2][2][2] = {}; // [r][s][t]: r=0..1, s=0(fwd)/1(bwd), t=0(h)/1(v)
    int prev_mb_type = 0;

    int mb_x = -1;
    int mb_y = slice_row;
    const int y_stride = mb_w_ * 16;
    const int c_stride = mb_w_ * 8;
    const int y_h = mb_h_ * 16;
    const int c_h = mb_h_ * 8;

    auto copy_skipped_mb = [&](int sx, int sy) {
        int px = sx * 16, py = sy * 16;
        int cx = sx * 8,  cy = sy * 8;
        if (pic_type_ == 2) {
            // P-frame skipped MB: zero MV from ref_bwd_ (most recent I/P ref)
            const PlaneBuf& ref = ref_bwd_.valid ? ref_bwd_ : ref_fwd_;
            if (!ref.valid) return;
            mc_block(cur_frame_.y.data() + py * y_stride + px, y_stride,
                     ref.y.data(), y_stride, y_stride, y_h, px, py, 0, 0, 16, 16, false);
            mc_block(cur_frame_.cb.data() + cy * c_stride + cx, c_stride,
                     ref.cb.data(), c_stride, c_stride, c_h, cx, cy, 0, 0, 8, 8, false);
            mc_block(cur_frame_.cr.data() + cy * c_stride + cx, c_stride,
                     ref.cr.data(), c_stride, c_stride, c_h, cx, cy, 0, 0, 8, 8, false);
        } else if (pic_type_ == 3) {
            // B-frame skipped MB: reuse previous MB's direction and PMV
            bool fwd = (prev_mb_type & MB_FWD) != 0;
            bool bwd = (prev_mb_type & MB_BWD) != 0;
            bool avg = false;
            if (fwd && ref_fwd_.valid) {
                int mx = pmv[0][0][0], my = pmv[0][0][1];
                mc_block(cur_frame_.y.data() + py * y_stride + px, y_stride,
                         ref_fwd_.y.data(), y_stride, y_stride, y_h, px, py, mx, my, 16, 16, false);
                mc_block(cur_frame_.cb.data() + cy * c_stride + cx, c_stride,
                         ref_fwd_.cb.data(), c_stride, c_stride, c_h, cx, cy, mx / 2, my / 2, 8, 8, false);
                mc_block(cur_frame_.cr.data() + cy * c_stride + cx, c_stride,
                         ref_fwd_.cr.data(), c_stride, c_stride, c_h, cx, cy, mx / 2, my / 2, 8, 8, false);
                avg = true;
            }
            if (bwd && ref_bwd_.valid) {
                int mx = pmv[0][1][0], my = pmv[0][1][1];
                mc_block(cur_frame_.y.data() + py * y_stride + px, y_stride,
                         ref_bwd_.y.data(), y_stride, y_stride, y_h, px, py, mx, my, 16, 16, avg);
                mc_block(cur_frame_.cb.data() + cy * c_stride + cx, c_stride,
                         ref_bwd_.cb.data(), c_stride, c_stride, c_h, cx, cy, mx / 2, my / 2, 8, 8, avg);
                mc_block(cur_frame_.cr.data() + cy * c_stride + cx, c_stride,
                         ref_bwd_.cr.data(), c_stride, c_stride, c_h, cx, cy, mx / 2, my / 2, 8, 8, avg);
            }
        }
    };

    while (!br.eof()) {
        if (br.peek(23) == 0u) break; // Next start code / slice end

        // 1. Macroblock Address Increment
        int mb_inc = 0;
        while (true) {
            int16_t v = tbl.mbai.decode(br);
            if (v <= 0) return;
            if (v == 35) continue; // macroblock_stuffing
            if (v == 34) {
                mb_inc += 33;
            } else {
                mb_inc += v;
                break;
            }
        }

        // Fill skipped macroblocks
        if (mb_x >= 0 && mb_inc > 1) {
            dc_pred[0] = dc_pred[1] = dc_pred[2] = dc_reset;
            if (pic_type_ == 2) std::memset(pmv, 0, sizeof(pmv));
            for (int k = 1; k < mb_inc; ++k) {
                ++mb_x;
                if (mb_x >= mb_w_) { mb_x -= mb_w_; ++mb_y; }
                if (mb_y >= mb_h_) return;
                copy_skipped_mb(mb_x, mb_y);
            }
        }
        mb_x += (mb_x < 0) ? mb_inc : 1;
        while (mb_x >= mb_w_) { mb_x -= mb_w_; ++mb_y; }
        if (mb_y >= mb_h_) return;

        // 2. Macroblock Type
        int mb_type = (pic_type_ == 1) ? tbl.mb_i.decode(br)
                    : (pic_type_ == 2) ? tbl.mb_p.decode(br)
                                       : tbl.mb_b.decode(br);
        if (mb_type < 0) return;
        bool is_intra = (mb_type & MB_INTRA) != 0;
        bool has_fwd  = (mb_type & MB_FWD) != 0;
        bool has_bwd  = (mb_type & MB_BWD) != 0;
        bool has_pat  = (mb_type & MB_PATTERN) != 0;
        bool has_q    = (mb_type & MB_QUANT) != 0;
        prev_mb_type = mb_type;

        // 3. Motion type & DCT type (MPEG-2 Frame Picture)
        int motion_type = 2; // 2=frame-based, 1=field-based, 3=dual-prime
        int dct_type = 0;    // 0=frame DCT, 1=field DCT
        if (is_mpeg2_) {
            if ((has_fwd || has_bwd) && !frame_pred_frame_dct_) {
                motion_type = static_cast<int>(br.read(2));
            }
            if ((is_intra || has_pat) && !frame_pred_frame_dct_) {
                dct_type = static_cast<int>(br.read(1));
            }
        }

        // 4. Quantizer scale code
        if (has_q) {
            int qc = static_cast<int>(br.read(5));
            quant = kQuantScale[q_scale_type_ & 1][qc & 31];
            if (quant == 0) quant = 1;
        }

        // 5. Motion Vectors
        int mv[2][2][2] = {};    // [r][s][t]
        int field_sel[2][2] = {}; // [r][s]: 0=top, 1=bottom
        if (has_fwd || has_bwd) {
            if (motion_type == 2) { // Frame-based MC
                if (has_fwd) {
                    mv[0][0][0] = decode_mv_comp(br, pmv[0][0][0], f_code_[0][0], 0);
                    mv[0][0][1] = decode_mv_comp(br, pmv[0][0][1], f_code_[0][1], 0);
                    pmv[1][0][0] = pmv[0][0][0];
                    pmv[1][0][1] = pmv[0][0][1];
                }
                if (has_bwd) {
                    mv[0][1][0] = decode_mv_comp(br, pmv[0][1][0], f_code_[1][0], 0);
                    mv[0][1][1] = decode_mv_comp(br, pmv[0][1][1], f_code_[1][1], 0);
                    pmv[1][1][0] = pmv[0][1][0];
                    pmv[1][1][1] = pmv[0][1][1];
                }
            } else if (motion_type == 1) { // Field-based MC: motion_vectors(0) [r=0,1] then motion_vectors(1) [r=0,1]
                if (has_fwd) {
                    for (int r = 0; r < 2; ++r) {
                        field_sel[r][0] = static_cast<int>(br.read(1));
                        mv[r][0][0] = decode_mv_comp(br, pmv[r][0][0], f_code_[0][0], 0);
                        mv[r][0][1] = decode_mv_comp(br, pmv[r][0][1], f_code_[0][1], 1);
                    }
                }
                if (has_bwd) {
                    for (int r = 0; r < 2; ++r) {
                        field_sel[r][1] = static_cast<int>(br.read(1));
                        mv[r][1][0] = decode_mv_comp(br, pmv[r][1][0], f_code_[1][0], 0);
                        mv[r][1][1] = decode_mv_comp(br, pmv[r][1][1], f_code_[1][1], 1);
                    }
                }
            } else if (motion_type == 3) { // Dual-Prime (P-frame)
                mv[0][0][0] = decode_mv_comp(br, pmv[0][0][0], f_code_[0][0], 0);
                // dmvector[0]
                if (br.read(1)) br.skip(1);
                mv[0][0][1] = decode_mv_comp(br, pmv[0][0][1], f_code_[0][1], 1);
                // dmvector[1]
                if (br.read(1)) br.skip(1);
                pmv[1][0][0] = pmv[0][0][0];
                pmv[1][0][1] = pmv[0][0][1];
                motion_type = 2; // approximate as frame MC
                mv[0][0][1] <<= 1;
            }
        } else if (is_intra) {
            if (concealment_mv_) {
                decode_mv_comp(br, pmv[0][0][0], f_code_[0][0], 0);
                decode_mv_comp(br, pmv[0][0][1], f_code_[0][1], 0);
                br.skip(1); // marker
                pmv[1][0][0] = pmv[0][0][0];
                pmv[1][0][1] = pmv[0][0][1];
            } else {
                std::memset(pmv, 0, sizeof(pmv));
            }
        } else {
            // Non-intra, no MV (P-frame 0,0)
            std::memset(pmv, 0, sizeof(pmv));
        }

        // 6. Coded Block Pattern
        int cbp = is_intra ? 0x3F : 0;
        if (has_pat) {
            int16_t c = tbl.cbp.decode(br);
            if (c < 0) return;
            cbp = c;
        }

        // 7. Motion Compensation for Non-Intra MBs
        int px = mb_x * 16, py = mb_y * 16;
        int cx = mb_x * 8,  cy = mb_y * 8;
        if (!is_intra) {
            dc_pred[0] = dc_pred[1] = dc_pred[2] = dc_reset;
            bool avg = false;
            const PlaneBuf& fwd_ref = (pic_type_ == 2) ? (ref_bwd_.valid ? ref_bwd_ : ref_fwd_) : ref_fwd_;
            const PlaneBuf& bwd_ref = ref_bwd_;

            auto do_mc = [&](int s, const PlaneBuf& ref, bool do_avg) {
                if (!ref.valid) return;
                if (motion_type == 1) { // Field-based MC: top field (r=0) and bottom field (r=1)
                    for (int r = 0; r < 2; ++r) {
                        int fsel = field_sel[r][s];
                        int mx = mv[r][s][0];
                        int my = mv[r][s][1];
                        mc_block(cur_frame_.y.data() + (py + r) * y_stride + px, y_stride * 2,
                                 ref.y.data() + fsel * y_stride, y_stride * 2, y_stride, y_h / 2,
                                 px, py / 2, mx, my, 16, 8, do_avg);
                        mc_block(cur_frame_.cb.data() + (cy + r) * c_stride + cx, c_stride * 2,
                                 ref.cb.data() + fsel * c_stride, c_stride * 2, c_stride, c_h / 2,
                                 cx, cy / 2, mx / 2, my / 2, 8, 4, do_avg);
                        mc_block(cur_frame_.cr.data() + (cy + r) * c_stride + cx, c_stride * 2,
                                 ref.cr.data() + fsel * c_stride, c_stride * 2, c_stride, c_h / 2,
                                 cx, cy / 2, mx / 2, my / 2, 8, 4, do_avg);
                    }
                } else { // Frame-based MC
                    int mx = mv[0][s][0];
                    int my = mv[0][s][1];
                    mc_block(cur_frame_.y.data() + py * y_stride + px, y_stride,
                             ref.y.data(), y_stride, y_stride, y_h, px, py, mx, my, 16, 16, do_avg);
                    mc_block(cur_frame_.cb.data() + cy * c_stride + cx, c_stride,
                             ref.cb.data(), c_stride, c_stride, c_h, cx, cy, mx / 2, my / 2, 8, 8, do_avg);
                    mc_block(cur_frame_.cr.data() + cy * c_stride + cx, c_stride,
                             ref.cr.data(), c_stride, c_stride, c_h, cx, cy, mx / 2, my / 2, 8, 8, do_avg);
                }
            };

            if (has_fwd || (!has_fwd && !has_bwd)) {
                do_mc(0, fwd_ref, false);
                avg = true;
            }
            if (has_bwd) {
                do_mc(1, bwd_ref, avg);
            }
        }

        // 8. Decode 6 DCT blocks (Y0, Y1, Y2, Y3, Cb, Cr)
        const uint8_t* scan = kScanOrder[alternate_scan_ & 1];
        const uint8_t* qmat = is_intra ? intra_qmat_ : non_intra_qmat_;
        bool use_b15 = is_intra && (intra_vlc_format_ != 0);

        for (int b = 0; b < 6; ++b) {
            if ((cbp & (1 << (5 - b))) == 0) continue;

            int16_t blk[64] = {};
            int idx = 0;
            int mismatch = 0;
            int last_nz = 0;

            if (is_intra) {
                int cc = (b < 4) ? 0 : (b - 3); // 0=Y, 1=Cb, 2=Cr
                int16_t dc_sz = (cc == 0) ? tbl.dc_lum.decode(br) : tbl.dc_chr.decode(br);
                if (dc_sz < 0) return;
                int dc_diff = 0;
                if (dc_sz > 0) {
                    int v = static_cast<int>(br.read(dc_sz));
                    if (v < (1 << (dc_sz - 1))) v -= (1 << dc_sz) - 1;
                    dc_diff = v;
                }
                dc_pred[cc] += dc_diff;
                int dc_mult = 8 >> intra_dc_prec_;
                int dc_val = dc_pred[cc] * dc_mult;
                blk[0] = static_cast<int16_t>(dc_val);
                mismatch ^= dc_val;
                idx = 1;
            }

            // AC coefficients (and DC for non-intra) - MPEG-2 blocks ALWAYS terminate with EOB even after idx==63
            bool first_non_intra = !is_intra;
            while (!br.eof()) {
                int run = 0, level = 0;
                if (first_non_intra && br.peek(1) == 1u) {
                    // First coefficient in non-intra block: '1s' => run=0, level=+-1
                    br.skip(1);
                    run = 0;
                    level = br.read(1) ? -1 : 1;
                    first_non_intra = false;
                } else {
                    first_non_intra = false;
                    int16_t sym = decode_dct_vlc(br, use_b15);
                    if (sym < 0) return;
                    if (sym == kDctEob) break;
                    if (sym == kDctEsc) {
                        run = static_cast<int>(br.read(6));
                        if (is_mpeg2_) {
                            int lv = static_cast<int>(br.read(12));
                            if (lv >= 2048) lv -= 4096;
                            level = lv;
                        } else {
                            int lv = static_cast<int>(br.read(8));
                            if (lv == 0) lv = static_cast<int>(br.read(8));
                            else if (lv == 128) lv = static_cast<int>(br.read(8)) - 256;
                            else if (lv > 128) lv -= 256;
                            level = lv;
                        }
                    } else {
                        run = sym >> 8;
                        level = sym & 0xFF;
                        if (br.read(1)) level = -level;
                    }
                }

                idx += run;
                if (idx < 64) {
                    int pos = scan[idx];
                    int qval;
                    if (is_intra) {
                        qval = (2 * level * quant * static_cast<int>(qmat[pos])) / 32;
                    } else {
                        int sgn = (level > 0) ? 1 : -1;
                        qval = ((2 * level + sgn) * quant * static_cast<int>(qmat[pos])) / 32;
                    }
                    if (qval > 2047) qval = 2047;
                    else if (qval < -2048) qval = -2048;
                    blk[pos] = static_cast<int16_t>(qval);
                    if (pos > last_nz && qval != 0) last_nz = pos;
                    mismatch ^= qval;
                }
                ++idx;
            }

            // Store or add 8x8 block into cur_frame_
            uint8_t* dst = nullptr;
            int stride = 0;
            if (b < 4) {
                if (dct_type == 0) {
                    // Frame DCT: Y0(0,0), Y1(8,0), Y2(0,8), Y3(8,8)
                    int ox = (b & 1) * 8;
                    int oy = (b >> 1) * 8;
                    dst = cur_frame_.y.data() + (py + oy) * y_stride + (px + ox);
                    stride = y_stride;
                } else {
                    // Field DCT: Y0(top,0), Y1(top,8), Y2(bot,0), Y3(bot,8) with stride=2*y_stride
                    int ox = (b & 1) * 8;
                    int field = (b >> 1);
                    dst = cur_frame_.y.data() + (py + field) * y_stride + (px + ox);
                    stride = y_stride * 2;
                }
            } else if (b == 4) {
                dst = cur_frame_.cb.data() + cy * c_stride + cx;
                stride = c_stride;
            } else {
                dst = cur_frame_.cr.data() + cy * c_stride + cx;
                stride = c_stride;
            }

            // Fast DC-only path (skips 2D IDCT completely for flat blocks)
            if (last_nz == 0) {
                int dc = (static_cast<int>(blk[0]) + 4) >> 3;
                if (is_intra) {
                    uint8_t v = clamp_u8(dc);
                    for (int r = 0; r < 8; ++r) {
                        std::memset(dst + r * stride, v, 8);
                    }
                } else if (dc != 0) {
                    for (int r = 0; r < 8; ++r) {
                        uint8_t* d = dst + r * stride;
                        for (int c = 0; c < 8; ++c) d[c] = clamp_u8(static_cast<int>(d[c]) + dc);
                    }
                }
                continue;
            }

            // MPEG-2 mismatch control (ISO/IEC 13818-2 7.4.4)
            if (is_mpeg2_ && ((mismatch & 1) == 0)) {
                blk[63] ^= 1;
            }

            idct_8x8(blk);

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
            if (is_intra) {
                for (int r = 0; r < 8; ++r) {
                    vst1_u8(dst + r * stride, vqmovun_s16(vld1q_s16(blk + r * 8)));
                }
            } else {
                for (int r = 0; r < 8; ++r) {
                    uint8_t* d = dst + r * stride;
                    int16x8_t cur = vreinterpretq_s16_u16(vmovl_u8(vld1_u8(d)));
                    vst1_u8(d, vqmovun_s16(vaddq_s16(cur, vld1q_s16(blk + r * 8))));
                }
            }
#else
            if (is_intra) {
                for (int r = 0; r < 8; ++r) {
                    uint8_t* d = dst + r * stride;
                    const int16_t* s = blk + r * 8;
                    for (int c = 0; c < 8; ++c) d[c] = clamp_u8(s[c]);
                }
            } else {
                for (int r = 0; r < 8; ++r) {
                    uint8_t* d = dst + r * stride;
                    const int16_t* s = blk + r * 8;
                    for (int c = 0; c < 8; ++c) d[c] = clamp_u8(static_cast<int>(d[c]) + s[c]);
                }
            }
#endif
        }
    }
}

int Mpeg2Decoder::decode_es(const uint8_t* data, size_t size, const FrameCallback& cb) {
    return decode_es_impl(data, size, cb, YuvFrameCallback{});
}

int Mpeg2Decoder::decode_es_yuv(const uint8_t* data, size_t size, const YuvFrameCallback& cb) {
    return decode_es_impl(data, size, FrameCallback{}, cb);
}

int Mpeg2Decoder::decode_es_impl(const uint8_t* data, size_t size,
                                 const FrameCallback& cb, const YuvFrameCallback& yuv_cb) {
    if (!data || size == 0) return 0;
    es_buf_.insert(es_buf_.end(), data, data + size);

    int emitted = 0;
    FrameCallback wrapped_cb;
    if (cb) {
        wrapped_cb = [&](const uint32_t* rgba, int w, int h) {
            ++emitted;
            cb(rgba, w, h);
        };
    }
    YuvFrameCallback wrapped_yuv_cb;
    if (yuv_cb) {
        wrapped_yuv_cb = [&](const uint8_t* y, const uint8_t* cbp, const uint8_t* crp,
                             int w, int h, bool interlaced, bool tff) {
            ++emitted;
            yuv_cb(y, cbp, crp, w, h, interlaced, tff);
        };
    }

    // Find start codes (00 00 01 XX) and process complete units between consecutive start codes
    auto find_sc = [&](size_t from) -> size_t {
        size_t n = es_buf_.size();
        const uint8_t* buf = es_buf_.data();
        for (size_t i = from; i + 3 < n; ++i) {
            if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1) {
                return i;
            }
        }
        return n;
    };

    size_t pos = find_sc(es_pos_);
    if (pos == es_buf_.size()) {
        if (es_buf_.size() > 3) {
            size_t keep_from = es_buf_.size() - 3;
            std::memmove(es_buf_.data(), es_buf_.data() + keep_from, 3);
            es_buf_.resize(3);
            es_pos_ = 0;
        }
        return 0;
    }

    while (true) {
        size_t next = find_sc(pos + 4);
        if (next == es_buf_.size()) break; // Wait for more bytes to complete this unit

        uint8_t code = es_buf_[pos + 3];
        const uint8_t* payload = es_buf_.data() + pos + 4;
        size_t plen = next - (pos + 4);

        if (code == 0xB3u) {
            parse_sequence_header(payload, plen);
        } else if (code == 0xB5u) {
            parse_extension(payload, plen);
        } else if (code == 0x00u) {
            parse_picture_header(payload, plen, wrapped_cb, wrapped_yuv_cb);
        } else if (code >= 0x01u && code <= 0xAFu) {
            if (in_picture_ && plen >= 2 && mb_w_ > 0 && mb_h_ > 0) {
                size_t off = slice_pool_.size();
                slice_pool_.insert(slice_pool_.end(), payload, payload + plen);
                pending_slices_.push_back({ code, off, plen });
                pic_has_slices_ = true;
            }
        } else if (code == 0xB7u) {
            finish_current_picture(wrapped_cb, wrapped_yuv_cb);
        }
        pos = next;
    }

    es_pos_ = pos;
    if (es_pos_ >= 65536u || (es_pos_ > 0 && es_pos_ * 2u >= es_buf_.size())) {
        size_t rem = es_buf_.size() - es_pos_;
        if (rem > 0) {
            std::memmove(es_buf_.data(), es_buf_.data() + es_pos_, rem);
        }
        es_buf_.resize(rem);
        es_pos_ = 0;
    }
    return emitted;
}

} // namespace bfe
