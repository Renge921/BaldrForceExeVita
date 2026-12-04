#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace bfe {

// Write an RGBA8 image buffer (width * height * 4 bytes) to a PNG file using zlib.
bool write_rgba8_png(const std::string& path, int width, int height, const uint8_t* rgba);

// Read a PNG file (RGB/RGBA/Gray/Indexed 8-bit, non-interlaced) into RGBA8 uint32_t pixels.
// Works on both Linux and PS Vita (using sceIo on Vita).
bool read_rgba8_png(const std::string& path, int& out_w, int& out_h, std::vector<uint32_t>& out_rgba);

// Generate a procedural BALDR FORCE EXE cyber-grid wallpaper (RGBA8) as default fallback.
void generate_default_wallpaper(int width, int height, std::vector<uint32_t>& out_rgba);

} // namespace bfe
