#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace bfe {

class DiscFs;
class EeMemory;

// Software rasterizer for the game's built-in small Japanese font (GOTF.MRG entries 14 & 15).
// Loaded dynamically at runtime from disc assets + EE RAM table (0x003B31B0, 1292 Shift-JIS chars),
// so zero copyrighted font data is embedded in the repository.
//
// Cell metrics (matching func_00163228):
//   - Half-width ASCII (0x20..0x7E) & Katakana (0xA0..0xDF): 10x15 in GOTF[15] (y=150..255)
//   - Full-width Shift-JIS (1292 chars):                     15x15 in GOTF[14] (512x512) & GOTF[15] (y=0..149)
class GotfSmallFont {
public:
    static constexpr int kHalfW     = 10;
    static constexpr int kFullW     = 15;
    static constexpr int kGlyphH    = 15;
    static constexpr int kHalfAdv   = 8;  // Tight advance for crisp compact UI
    static constexpr int kFullAdv   = 15;
    static constexpr int kTableSize = 1292;
    static constexpr uint32_t kSjisTableAddr = 0x003B31B0u;

    // Decompress standard HuneX/Alchemist MZX0 stream starting at src[0..src_len).
    static bool mzx0_decompress(const uint8_t* src, size_t src_len, std::vector<uint8_t>& out);

    // Load GOTF.MRG entries 14 & 15 from DiscFs and the 1292-char Shift-JIS table from EeMemory.
    bool load(const DiscFs* disc, const EeMemory* mem);

    // Load directly from in-memory buffers (useful for unit tests).
    bool load_from_buffers(const uint8_t* gotf_mrg, size_t gotf_size,
                           const uint8_t* sjis_table_2584, size_t table_size);

    void clear();
    bool is_loaded() const { return loaded_; }

    // Measure pixel width of a Shift-JIS string.
    int measure_sjis(const char* sjis) const;

    // Draw a Shift-JIS string into an RGBA8 buffer with 4-bit alpha blending.
    // Falls back to OverlayUiCanvas::draw_text (ASCII 5x7) if not loaded.
    void draw_sjis(uint32_t* rgba, int buf_w, int buf_h, int x, int y,
                   const char* sjis, uint32_t color, int max_x = -1) const;

    // Draw a UTF-8 string containing ASCII + chart UI Japanese characters (converted to Shift-JIS).
    void draw_ui_utf8(uint32_t* rgba, int buf_w, int buf_h, int x, int y,
                      const char* utf8, uint32_t color, int max_x = -1) const;

    int measure_ui_utf8(const char* utf8) const;

    // Convert UI UTF-8 string (ASCII + supported Japanese UI chars) to Shift-JIS.
    static std::string ui_utf8_to_sjis(const char* utf8);

private:
    bool loaded_ = false;
    int  w14_ = 0, h14_ = 0;
    int  w15_ = 0, h15_ = 0;
    uint32_t clut14_[16]{};
    uint32_t clut15_[16]{};
    std::vector<uint8_t> atlas14_; // 4bpp packed (low nibble = even x, high nibble = odd x)
    std::vector<uint8_t> atlas15_;
    std::unordered_map<uint16_t, int> sjis_to_idx_;

    void blit_glyph_4bpp(uint32_t* rgba, int buf_w, int buf_h, int dst_x, int dst_y,
                         const std::vector<uint8_t>& atlas, const uint32_t clut[16],
                         int atlas_w, int atlas_h,
                         int src_x, int src_y, int gw, int gh, uint32_t color, int max_x) const;
};

} // namespace bfe
