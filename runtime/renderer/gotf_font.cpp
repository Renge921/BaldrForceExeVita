#include "gotf_font.h"
#include "disc_fs.h"
#include "memory.h"
#include "overlay_ui.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace bfe {

namespace {

inline uint16_t rd16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline uint32_t blend_pixel(uint32_t dst, uint32_t src_rgb, uint8_t alpha) {
    if (alpha == 0) return dst;
    if (alpha == 255) return (src_rgb & 0x00FFFFFFu) | 0xFF000000u;
    const uint32_t inv = 255u - alpha;
    const uint32_t sr = src_rgb & 0xFFu;
    const uint32_t sg = (src_rgb >> 8) & 0xFFu;
    const uint32_t sb = (src_rgb >> 16) & 0xFFu;
    const uint32_t dr = dst & 0xFFu;
    const uint32_t dg = (dst >> 8) & 0xFFu;
    const uint32_t db = (dst >> 16) & 0xFFu;
    const uint32_t da = (dst >> 24) & 0xFFu;
    const uint32_t or_ = (sr * alpha + dr * inv + 127u) / 255u;
    const uint32_t og_ = (sg * alpha + dg * inv + 127u) / 255u;
    const uint32_t ob_ = (sb * alpha + db * inv + 127u) / 255u;
    const uint32_t oa_ = std::min<uint32_t>(255u, da + ((alpha * (255u - da) + 127u) / 255u));
    return or_ | (og_ << 8) | (ob_ << 16) | (oa_ << 24);
}

struct Utf8SjisEntry {
    uint32_t cp;
    uint16_t sjis;
};

// Compact UTF-8 codepoint -> Shift-JIS table for Japanese UI labels used in the weapon chart.
// All entries are verified present in the game's 1292-char table at 0x003B31B0.
static const Utf8SjisEntry kUiUtf8ToSjis[] = {
    { 0x3000, 0x8140 }, // 　
    { 0x30FB, 0x8145 }, // ・
    { 0x30FC, 0x815B }, // ー
    { 0x25CB, 0x819B }, // ○
    { 0x00D7, 0x817E }, // ×
    { 0x2192, 0x81A8 }, // →
    { 0x3042, 0x82A0 }, // あ
    { 0x3068, 0x82C6 }, // と
    { 0x308B, 0x82E9 }, // る
    { 0x30C1, 0x8360 }, // チ
    { 0x30C8, 0x8367 }, // ト
    { 0x30E3, 0x8383 }, // ャ
    { 0x30AD, 0x834C }, // キ
    { 0x5168, 0x9153 }, // 全
    { 0x4F53, 0x91CC }, // 体
    { 0x8FD1, 0x8BDF }, // 近
    { 0x63A5, 0x90DA }, // 接
    { 0x5C04, 0x8ECB }, // 射
    { 0x6483, 0x8C82 }, // 撃
    { 0x5175, 0x95BA }, // 兵
    { 0x88C5, 0x9195 }, // 装
    { 0x958B, 0x8A4A }, // 開
    { 0x767A, 0x94AD }, // 発
    { 0x521D, 0x8F89 }, // 初
    { 0x671F, 0x8AFA }, // 期
    { 0x6240, 0x8F8A }, // 所
    { 0x6301, 0x8E9D }, // 持
    { 0x6E08, 0x8DCF }, // 済
    { 0x4E2D, 0x9286 }, // 中
    { 0x53EF, 0x89C2 }, // 可
    { 0x80FD, 0x945C }, // 能
    { 0x672A, 0x96A2 }, // 未
    { 0x89E3, 0x89F0 }, // 解
    { 0x653E, 0x95FA }, // 放
    { 0x56DE, 0x89F1 }, // 回
    { 0x6570, 0x9094 }, // 数
    { 0x5FC5, 0x954B }, // 必
    { 0x8981, 0x9776 }, // 要
    { 0x5143, 0x8CB3 }, // 元
    { 0x5148, 0x90E6 }, // 先
    { 0x623B, 0x96DF }, // 戻
    { 0x5207, 0x90D8 }, // 切
    { 0x66FF, 0x91D6 }, // 替
    { 0x79FB, 0x88DA }, // 移
    { 0x52D5, 0x93AE }, // 動
    { 0x73FE, 0x8CBB }, // 現
    { 0x5728, 0x8DDD }, // 在
    { 0x4ED6, 0x91BC }, // 他
    { 0x5099, 0x94F5 }, // 備
    { 0x4F7F, 0x8E67 }, // 使
    { 0x7528, 0x9770 }, // 用
    { 0x6B8B, 0x8E63 }, // 残
    { 0x9054, 0x9242 }, // 達
    { 0x6210, 0x90AC }, // 成
    { 0x6B21, 0x8E9F }, // 次
    { 0x5341, 0x8F5C }, // 十
    { 0x5B57, 0x8E9A }, // 字
    { 0x53C2, 0x8E51 }, // 参
    { 0x7167, 0x8FC6 }, // 照
    { 0x7121, 0x96B3 }, // 無
    { 0x306A, 0x82C8 }, // な
    { 0x3057, 0x82B5 }, // し
    { 0x9589, 0x95C2 }, // 閉
    { 0x3058, 0x82B6 }, // じ
};

bool decode_gotf_entry(const uint8_t* mrg, size_t mrg_size, int entry_idx,
                       int& out_w, int& out_h, uint32_t out_clut[16], std::vector<uint8_t>& out_pixels) {
    if (!mrg || mrg_size < 16 || std::memcmp(mrg, "mrgd00", 6) != 0) return false;
    const uint16_t count = rd16(mrg + 6);
    if (entry_idx < 0 || entry_idx >= static_cast<int>(count)) return false;
    const size_t hdr_end = 8u + static_cast<size_t>(count) * 8u;
    if (hdr_end > mrg_size) return false;

    const uint8_t* ent = mrg + 8u + static_cast<size_t>(entry_idx) * 8u;
    const uint16_t a = rd16(ent + 0);
    const uint16_t b = rd16(ent + 2);
    const size_t off = hdr_end + static_cast<size_t>(a) * 2048u + static_cast<size_t>(b);
    if (off + 24u > mrg_size || std::memcmp(mrg + off, "mrgd00", 6) != 0) return false;

    const uint16_t icnt = rd16(mrg + off + 6);
    if (icnt < 2) return false;
    const size_t ihdr_off = off + 8u + static_cast<size_t>(icnt) * 8u;
    if (ihdr_off + 80u > mrg_size) return false;

    out_w = static_cast<int>(rd16(mrg + ihdr_off + 0));
    out_h = static_cast<int>(rd16(mrg + ihdr_off + 2));

    // Read 16-entry RGBA CLUT stored right after the 16-byte MZP image header (PS2 GS alpha: 0..128)
    const uint8_t* clut_src = mrg + ihdr_off + 16u;
    for (int i = 0; i < 16; ++i) {
        const uint8_t r = clut_src[i * 4 + 0];
        const uint8_t g = clut_src[i * 4 + 1];
        const uint8_t bl = clut_src[i * 4 + 2];
        const uint8_t al = static_cast<uint8_t>(std::min<int>(255, static_cast<int>(clut_src[i * 4 + 3]) * 2));
        out_clut[i] = static_cast<uint32_t>(r) |
                      (static_cast<uint32_t>(g) << 8) |
                      (static_cast<uint32_t>(bl) << 16) |
                      (static_cast<uint32_t>(al) << 24);
    }

    const uint8_t* ient1 = mrg + off + 8u + 8u;
    const uint16_t ia1 = rd16(ient1 + 0);
    const uint16_t ib1 = rd16(ient1 + 2);
    const size_t idat_off = ihdr_off + static_cast<size_t>(ia1) * 2048u + static_cast<size_t>(ib1);
    if (idat_off + 8u > mrg_size) return false;

    if (!GotfSmallFont::mzx0_decompress(mrg + idat_off, mrg_size - idat_off, out_pixels)) {
        return false;
    }
    const size_t expected = static_cast<size_t>(out_w / 2) * static_cast<size_t>(out_h);
    return out_pixels.size() >= expected;
}

} // namespace

bool GotfSmallFont::mzx0_decompress(const uint8_t* src, size_t src_len, std::vector<uint8_t>& out) {
    if (!src || src_len < 8 || std::memcmp(src, "MZX0", 4) != 0) return false;
    const uint32_t out_len = rd32(src + 4);
    if (out_len == 0 || out_len > 4u * 1024u * 1024u) return false;

    out.clear();
    out.reserve(out_len + 2u);

    uint16_t ring[64];
    std::memset(ring, 0, sizeof(ring));
    int ring_w = 0;
    int clear_cnt = 0;
    uint16_t last = 0;
    size_t p = 8;

    while (out.size() < out_len && p < src_len) {
        if (clear_cnt <= 0) {
            clear_cnt = 0x1000;
            last = 0;
        }
        const uint8_t b = src[p++];
        const uint8_t cmd = b & 3u;
        const int cnt = static_cast<int>(b >> 2);
        --clear_cnt;

        if (cmd == 0) {
            for (int i = 0; i <= cnt; ++i) {
                out.push_back(static_cast<uint8_t>(last & 0xFFu));
                out.push_back(static_cast<uint8_t>((last >> 8) & 0xFFu));
            }
        } else if (cmd == 1) {
            if (p >= src_len) break;
            const size_t k = 2u * (static_cast<size_t>(src[p++]) + 1u);
            if (k > out.size()) return false;
            for (int i = 0; i <= cnt; ++i) {
                const size_t base = out.size() - k;
                const uint8_t lo = out[base];
                const uint8_t hi = out[base + 1];
                out.push_back(lo);
                out.push_back(hi);
            }
            if (out.size() >= 2) {
                last = static_cast<uint16_t>(out[out.size() - 2]) |
                       (static_cast<uint16_t>(out[out.size() - 1]) << 8);
            }
        } else if (cmd == 2) {
            last = ring[cnt & 63];
            out.push_back(static_cast<uint8_t>(last & 0xFFu));
            out.push_back(static_cast<uint8_t>((last >> 8) & 0xFFu));
        } else {
            for (int i = 0; i <= cnt; ++i) {
                if (p + 1 >= src_len) break;
                const uint8_t lo = src[p++];
                const uint8_t hi = src[p++];
                last = static_cast<uint16_t>(lo) | (static_cast<uint16_t>(hi) << 8);
                ring[ring_w] = last;
                ring_w = (ring_w + 1) & 63;
                out.push_back(lo);
                out.push_back(hi);
            }
        }
    }
    if (out.size() < out_len) return false;
    out.resize(out_len);
    return true;
}

void GotfSmallFont::clear() {
    loaded_ = false;
    w14_ = h14_ = w15_ = h15_ = 0;
    atlas14_.clear();
    atlas15_.clear();
    sjis_to_idx_.clear();
}

bool GotfSmallFont::load_from_buffers(const uint8_t* gotf_mrg, size_t gotf_size,
                                      const uint8_t* sjis_table_2584, size_t table_size) {
    clear();
    if (!gotf_mrg || !sjis_table_2584 || table_size < static_cast<size_t>(kTableSize * 2)) {
        return false;
    }
    if (!decode_gotf_entry(gotf_mrg, gotf_size, 14, w14_, h14_, clut14_, atlas14_)) return false;
    if (!decode_gotf_entry(gotf_mrg, gotf_size, 15, w15_, h15_, clut15_, atlas15_)) return false;

    sjis_to_idx_.reserve(kTableSize * 2);
    for (int i = 0; i < kTableSize; ++i) {
        const uint16_t code = (static_cast<uint16_t>(sjis_table_2584[i * 2]) << 8) |
                              static_cast<uint16_t>(sjis_table_2584[i * 2 + 1]);
        if (sjis_to_idx_.find(code) == sjis_to_idx_.end()) {
            sjis_to_idx_.emplace(code, i);
        }
    }
    loaded_ = true;
    return true;
}

bool GotfSmallFont::load(const DiscFs* disc, const EeMemory* mem) {
    if (!disc || !mem) return false;
    std::vector<uint8_t> gotf_buf;
    if (!disc->read_all("GOTF.MRG", gotf_buf)) {
        return false;
    }
    const uint8_t* ram = mem->main_ram();
    if (!ram) return false;
    // Read table pointer from 0x002E50E0 if valid, otherwise fallback to kSjisTableAddr (0x003B31B0)
    uint32_t tbl_addr = rd32(ram + 0x002E50E0u);
    if (tbl_addr < 0x00100000u || tbl_addr + static_cast<uint32_t>(kTableSize * 2) > 0x02000000u) {
        tbl_addr = kSjisTableAddr;
    }
    const bool ok = load_from_buffers(gotf_buf.data(), gotf_buf.size(),
                                      ram + tbl_addr, static_cast<size_t>(kTableSize * 2));
    if (ok) {
        std::printf("[FONT] Loaded GOTF.MRG small font (14:%dx%d, 15:%dx%d, %d Shift-JIS glyphs)\n",
                    w14_, h14_, w15_, h15_, kTableSize);
    }
    return ok;
}

int GotfSmallFont::measure_sjis(const char* sjis) const {
    if (!sjis) return 0;
    if (!loaded_) {
        return static_cast<int>(std::strlen(sjis)) * 6;
    }
    int w = 0;
    const uint8_t* p = reinterpret_cast<const uint8_t*>(sjis);
    while (*p) {
        const uint8_t c = *p;
        if (((c >= 0x81u && c <= 0x9Fu) || (c >= 0xE0u && c <= 0xFCu)) && p[1] != 0) {
            w += kFullAdv;
            p += 2;
        } else {
            w += kHalfAdv;
            p += 1;
        }
    }
    return w;
}

void GotfSmallFont::blit_glyph_4bpp(uint32_t* rgba, int buf_w, int buf_h, int dst_x, int dst_y,
                                    const std::vector<uint8_t>& atlas, const uint32_t clut[16],
                                    int atlas_w, int atlas_h,
                                    int src_x, int src_y, int gw, int gh, uint32_t color, int max_x) const {
    if (!rgba || atlas.empty()) return;
    const uint32_t base_r = color & 0xFFu;
    const uint32_t base_g = (color >> 8) & 0xFFu;
    const uint32_t base_b = (color >> 16) & 0xFFu;
    const uint32_t base_a = (color >> 24) & 0xFFu;
    if (base_a == 0) return;
    const int clip_x = (max_x > 0 && max_x < buf_w) ? max_x : buf_w;

    for (int gy = 0; gy < gh; ++gy) {
        const int dy = dst_y + gy;
        if (dy < 0 || dy >= buf_h) continue;
        const int sy = src_y + gy;
        if (sy < 0 || sy >= atlas_h) continue;
        const size_t row_off = static_cast<size_t>(sy) * static_cast<size_t>(atlas_w / 2);
        uint32_t* dst_row = rgba + static_cast<size_t>(dy) * static_cast<size_t>(buf_w);

        for (int gx = 0; gx < gw; ++gx) {
            const int dx = dst_x + gx;
            if (dx < 0 || dx >= clip_x) continue;
            const int sx = src_x + gx;
            if (sx < 0 || sx >= atlas_w) continue;
            const uint8_t packed = atlas[row_off + static_cast<size_t>(sx >> 1)];
            const uint8_t nib = (sx & 1) ? static_cast<uint8_t>(packed >> 4)
                                         : static_cast<uint8_t>(packed & 0x0Fu);
            const uint32_t c = clut[nib];
            const uint32_t ca = (c >> 24) & 0xFFu;
            if (ca == 0) continue;
            // Modulate CLUT RGB by requested text color (keeps dark outline dark and tints white glyph body)
            const uint32_t sr = ((c & 0xFFu) * base_r + 127u) / 255u;
            const uint32_t sg = (((c >> 8) & 0xFFu) * base_g + 127u) / 255u;
            const uint32_t sb = (((c >> 16) & 0xFFu) * base_b + 127u) / 255u;
            const uint32_t sa = (ca * base_a + 127u) / 255u;
            const uint32_t mod_rgb = sr | (sg << 8) | (sb << 16);
            dst_row[dx] = blend_pixel(dst_row[dx], mod_rgb, static_cast<uint8_t>(sa));
        }
    }
}

void GotfSmallFont::draw_sjis(uint32_t* rgba, int buf_w, int buf_h, int x, int y,
                              const char* sjis, uint32_t color, int max_x) const {
    if (!rgba || !sjis) return;
    if (!loaded_) {
        OverlayUiCanvas::draw_text(rgba, buf_w, buf_h, x, y + 4, sjis, color, 1);
        return;
    }

    int cx = x;
    const uint8_t* p = reinterpret_cast<const uint8_t*>(sjis);
    while (*p) {
        const uint8_t c = *p;
        if (((c >= 0x81u && c <= 0x9Fu) || (c >= 0xE0u && c <= 0xFCu)) && p[1] != 0) {
            if (max_x > 0 && cx + kFullAdv > max_x) break;
            const uint16_t code = (static_cast<uint16_t>(c) << 8) | static_cast<uint16_t>(p[1]);
            auto it = sjis_to_idx_.find(code);
            if (it != sjis_to_idx_.end()) {
                const int idx = it->second;
                const int page = idx / 289;
                if (page < 2) {
                    const int u = (idx % 17) * 15;
                    const int v = ((idx % 578) / 17) * 15;
                    blit_glyph_4bpp(rgba, buf_w, buf_h, cx, y, atlas14_, clut14_, w14_, h14_, u, v, kFullW, kGlyphH, color, max_x);
                } else if (page < 4) {
                    const int u = 255 + (idx % 17) * 15;
                    const int v = ((idx % 578) / 17) * 15;
                    blit_glyph_4bpp(rgba, buf_w, buf_h, cx, y, atlas14_, clut14_, w14_, h14_, u, v, kFullW, kGlyphH, color, max_x);
                } else {
                    const int u = (idx % 17) * 15;
                    const int v = ((idx % 289) / 17) * 15;
                    blit_glyph_4bpp(rgba, buf_w, buf_h, cx, y, atlas15_, clut15_, w15_, h15_, u, v, kFullW, kGlyphH, color, max_x);
                }
            }
            cx += kFullAdv;
            p += 2;
        } else {
            if (max_x > 0 && cx + kHalfAdv > max_x) break;
            if (c >= 0x20u && c <= 0xDFu && (c < 0x80u || c >= 0xA0u)) {
                const int idx = (c < 0xA0u) ? static_cast<int>(c - 0x20u) : static_cast<int>(c - 0x40u);
                const int u = (idx % 25) * 10;
                const int v = 150 + (idx / 25) * 15;
                blit_glyph_4bpp(rgba, buf_w, buf_h, cx, y, atlas15_, clut15_, w15_, h15_, u, v, kHalfW, kGlyphH, color, max_x);
            }
            cx += kHalfAdv;
            p += 1;
        }
    }
}

std::string GotfSmallFont::ui_utf8_to_sjis(const char* utf8) {
    std::string out;
    if (!utf8) return out;
    const uint8_t* p = reinterpret_cast<const uint8_t*>(utf8);
    while (*p) {
        if (*p < 0x80u) {
            out.push_back(static_cast<char>(*p++));
            continue;
        }
        uint32_t cp = 0;
        if ((*p & 0xE0u) == 0xC0u && p[1]) {
            cp = (static_cast<uint32_t>(p[0] & 0x1Fu) << 6) | static_cast<uint32_t>(p[1] & 0x3Fu);
            p += 2;
        } else if ((*p & 0xF0u) == 0xE0u && p[1] && p[2]) {
            cp = (static_cast<uint32_t>(p[0] & 0x0Fu) << 12) |
                 (static_cast<uint32_t>(p[1] & 0x3Fu) << 6) |
                 static_cast<uint32_t>(p[2] & 0x3Fu);
            p += 3;
        } else {
            ++p;
            continue;
        }
        bool found = false;
        for (const auto& e : kUiUtf8ToSjis) {
            if (e.cp == cp) {
                out.push_back(static_cast<char>((e.sjis >> 8) & 0xFFu));
                out.push_back(static_cast<char>(e.sjis & 0xFFu));
                found = true;
                break;
            }
        }
        if (!found) {
            out.push_back('?');
        }
    }
    return out;
}

void GotfSmallFont::draw_ui_utf8(uint32_t* rgba, int buf_w, int buf_h, int x, int y,
                                 const char* utf8, uint32_t color, int max_x) const {
    std::string sjis = ui_utf8_to_sjis(utf8);
    draw_sjis(rgba, buf_w, buf_h, x, y, sjis.c_str(), color, max_x);
}

int GotfSmallFont::measure_ui_utf8(const char* utf8) const {
    std::string sjis = ui_utf8_to_sjis(utf8);
    return measure_sjis(sjis.c_str());
}

} // namespace bfe
