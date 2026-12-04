#include "png_writer.h"
#include <zlib.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#if defined(__vita__)
#include <psp2/io/fcntl.h>
#else
#include <fstream>
#endif

namespace bfe {

namespace {

void put_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

void write_chunk(std::vector<uint8_t>& out, const char type[4], const uint8_t* data, size_t len) {
    put_be32(out, static_cast<uint32_t>(len));
    size_t type_pos = out.size();
    out.insert(out.end(), type, type + 4);
    if (len > 0 && data) {
        out.insert(out.end(), data, data + len);
    }
    uLong crc = crc32(0L, Z_NULL, 0);
    crc = crc32(crc, out.data() + type_pos, static_cast<uInt>(4 + len));
    put_be32(out, static_cast<uint32_t>(crc));
}

uint8_t paeth_predictor(int a, int b, int c) {
    int p = a + b - c;
    int pa = std::abs(p - a);
    int pb = std::abs(p - b);
    int pc = std::abs(p - c);
    if (pa <= pb && pa <= pc) return static_cast<uint8_t>(a);
    if (pb <= pc) return static_cast<uint8_t>(b);
    return static_cast<uint8_t>(c);
}

bool read_file_bytes(const std::string& path, std::vector<uint8_t>& out) {
#if defined(__vita__)
    SceUID fd = sceIoOpen(path.c_str(), SCE_O_RDONLY, 0);
    if (fd < 0) return false;
    SceOff sz = sceIoLseek(fd, 0, SCE_SEEK_END);
    if (sz <= 0 || sz > 32 * 1024 * 1024) {
        sceIoClose(fd);
        return false;
    }
    sceIoLseek(fd, 0, SCE_SEEK_SET);
    out.resize(static_cast<size_t>(sz));
    size_t off = 0;
    while (off < out.size()) {
        int n = sceIoRead(fd, out.data() + off, static_cast<SceSize>(out.size() - off));
        if (n <= 0) break;
        off += static_cast<size_t>(n);
    }
    sceIoClose(fd);
    return off == out.size();
#else
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) return false;
    auto sz = ifs.tellg();
    if (sz <= 0 || sz > 32 * 1024 * 1024) return false;
    ifs.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(sz));
    return static_cast<bool>(ifs.read(reinterpret_cast<char*>(out.data()), sz));
#endif
}

} // namespace

bool write_rgba8_png(const std::string& path, int width, int height, const uint8_t* rgba) {
    if (width <= 0 || height <= 0 || !rgba) return false;

    size_t row_bytes = static_cast<size_t>(width) * 4u;
    std::vector<uint8_t> raw(static_cast<size_t>(height) * (1u + row_bytes));
    for (int y = 0; y < height; ++y) {
        size_t dst = static_cast<size_t>(y) * (1u + row_bytes);
        raw[dst] = 0;
        const uint8_t* src = rgba + static_cast<size_t>(y) * row_bytes;
        std::copy(src, src + row_bytes, raw.data() + dst + 1);
    }

    uLongf comp_bound = compressBound(static_cast<uLong>(raw.size()));
    std::vector<uint8_t> comp(comp_bound);
    if (compress2(comp.data(), &comp_bound, raw.data(), static_cast<uLong>(raw.size()), 6) != Z_OK) {
        return false;
    }
    comp.resize(comp_bound);

    std::vector<uint8_t> png;
    static const uint8_t kSig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    png.insert(png.end(), kSig, kSig + 8);

    std::vector<uint8_t> ihdr;
    put_be32(ihdr, static_cast<uint32_t>(width));
    put_be32(ihdr, static_cast<uint32_t>(height));
    ihdr.push_back(8); // bit depth
    ihdr.push_back(6); // color type RGBA
    ihdr.push_back(0); // compression
    ihdr.push_back(0); // filter
    ihdr.push_back(0); // interlace
    write_chunk(png, "IHDR", ihdr.data(), ihdr.size());
    write_chunk(png, "IDAT", comp.data(), comp.size());
    write_chunk(png, "IEND", nullptr, 0);

#if defined(__vita__)
    SceUID fd = sceIoOpen(path.c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (fd < 0) return false;
    int wrote = sceIoWrite(fd, png.data(), static_cast<SceSize>(png.size()));
    sceIoClose(fd);
    return wrote == static_cast<int>(png.size());
#else
    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return ofs.good();
#endif
}

bool read_rgba8_png(const std::string& path, int& out_w, int& out_h, std::vector<uint32_t>& out_rgba) {
    std::vector<uint8_t> file;
    if (!read_file_bytes(path, file)) return false;
    static const uint8_t kSig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    if (file.size() < 33 || std::memcmp(file.data(), kSig, 8) != 0) return false;

    int w = 0, h = 0;
    uint8_t bit_depth = 0, color_type = 0, interlace = 0;
    std::vector<uint8_t> idat;
    uint8_t palette[256 * 3]{};
    int palette_entries = 0;
    uint8_t trns[256];
    std::memset(trns, 255, sizeof(trns));

    size_t pos = 8;
    while (pos + 12 <= file.size()) {
        uint32_t len = read_be32(file.data() + pos);
        const char* type = reinterpret_cast<const char*>(file.data() + pos + 4);
        if (pos + 12 + len > file.size()) break;
        const uint8_t* chunk = file.data() + pos + 8;

        if (std::memcmp(type, "IHDR", 4) == 0 && len >= 13) {
            w = static_cast<int>(read_be32(chunk + 0));
            h = static_cast<int>(read_be32(chunk + 4));
            bit_depth  = chunk[8];
            color_type = chunk[9];
            interlace  = chunk[12];
        } else if (std::memcmp(type, "PLTE", 4) == 0) {
            palette_entries = std::min(256, static_cast<int>(len / 3));
            std::memcpy(palette, chunk, static_cast<size_t>(palette_entries) * 3u);
        } else if (std::memcmp(type, "tRNS", 4) == 0) {
            int n = std::min(256, static_cast<int>(len));
            std::memcpy(trns, chunk, static_cast<size_t>(n));
        } else if (std::memcmp(type, "IDAT", 4) == 0) {
            idat.insert(idat.end(), chunk, chunk + len);
        } else if (std::memcmp(type, "IEND", 4) == 0) {
            break;
        }
        pos += 12 + len;
    }

    if (w <= 0 || h <= 0 || w > 2048 || h > 2048 || bit_depth != 8 || interlace != 0 || idat.empty()) {
        return false;
    }

    int bpp = 0;
    if (color_type == 0) bpp = 1;      // Grayscale
    else if (color_type == 2) bpp = 3; // RGB
    else if (color_type == 3) bpp = 1; // Indexed
    else if (color_type == 4) bpp = 2; // Gray + Alpha
    else if (color_type == 6) bpp = 4; // RGBA
    else return false;

    size_t row_bytes = static_cast<size_t>(w) * static_cast<size_t>(bpp);
    size_t raw_size = static_cast<size_t>(h) * (1u + row_bytes);
    std::vector<uint8_t> raw(raw_size);
    uLongf dst_len = static_cast<uLongf>(raw_size);
    if (uncompress(raw.data(), &dst_len, idat.data(), static_cast<uLong>(idat.size())) != Z_OK ||
        dst_len < raw_size) {
        return false;
    }

    std::vector<uint8_t> prev_row(row_bytes, 0);
    std::vector<uint8_t> cur_row(row_bytes, 0);
    out_rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h));

    for (int y = 0; y < h; ++y) {
        const uint8_t* src = raw.data() + static_cast<size_t>(y) * (1u + row_bytes);
        uint8_t filter = src[0];
        const uint8_t* in = src + 1;
        for (size_t i = 0; i < row_bytes; ++i) {
            int a = (i >= static_cast<size_t>(bpp)) ? cur_row[i - static_cast<size_t>(bpp)] : 0;
            int b = prev_row[i];
            int c = (i >= static_cast<size_t>(bpp)) ? prev_row[i - static_cast<size_t>(bpp)] : 0;
            uint8_t v = in[i];
            switch (filter) {
                case 0: cur_row[i] = v; break;
                case 1: cur_row[i] = static_cast<uint8_t>((v + a) & 0xFF); break;
                case 2: cur_row[i] = static_cast<uint8_t>((v + b) & 0xFF); break;
                case 3: cur_row[i] = static_cast<uint8_t>((v + ((a + b) >> 1)) & 0xFF); break;
                case 4: cur_row[i] = static_cast<uint8_t>((v + paeth_predictor(a, b, c)) & 0xFF); break;
                default: return false;
            }
        }
        uint32_t* dst = out_rgba.data() + static_cast<size_t>(y) * static_cast<size_t>(w);
        for (int x = 0; x < w; ++x) {
            uint8_t r = 0, g = 0, b = 0, a = 255;
            if (color_type == 6) {
                r = cur_row[x * 4 + 0]; g = cur_row[x * 4 + 1];
                b = cur_row[x * 4 + 2]; a = cur_row[x * 4 + 3];
            } else if (color_type == 2) {
                r = cur_row[x * 3 + 0]; g = cur_row[x * 3 + 1]; b = cur_row[x * 3 + 2];
            } else if (color_type == 3) {
                int idx = cur_row[x];
                if (idx < palette_entries) {
                    r = palette[idx * 3 + 0]; g = palette[idx * 3 + 1]; b = palette[idx * 3 + 2];
                    a = trns[idx];
                }
            } else if (color_type == 0) {
                r = g = b = cur_row[x];
            } else if (color_type == 4) {
                r = g = b = cur_row[x * 2 + 0]; a = cur_row[x * 2 + 1];
            }
            dst[x] = static_cast<uint32_t>(r) |
                     (static_cast<uint32_t>(g) << 8) |
                     (static_cast<uint32_t>(b) << 16) |
                     (static_cast<uint32_t>(a) << 24);
        }
        std::swap(prev_row, cur_row);
    }

    out_w = w;
    out_h = h;
    return true;
}

void generate_default_wallpaper(int width, int height, std::vector<uint32_t>& out_rgba) {
    if (width <= 0 || height <= 0) return;
    out_rgba.resize(static_cast<size_t>(width) * static_cast<size_t>(height));

    // 4:3 pillarbox edge X positions on 960x544 (~117 and ~843)
    const float content_w = static_cast<float>(height) * (4.0f / 3.0f);
    const float edge_l = (static_cast<float>(width) - content_w) * 0.5f;
    const float edge_r = static_cast<float>(width) - edge_l;

    for (int y = 0; y < height; ++y) {
        float fy = static_cast<float>(y) / static_cast<float>(height);
        // Deep cyber navy gradient
        float base_r = 6.0f + 8.0f * (1.0f - std::fabs(fy - 0.5f) * 2.0f);
        float base_g = 14.0f + 18.0f * (1.0f - std::fabs(fy - 0.5f) * 2.0f);
        float base_b = 28.0f + 32.0f * (1.0f - std::fabs(fy - 0.5f) * 2.0f);

        uint32_t* row = out_rgba.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
        for (int x = 0; x < width; ++x) {
            float r = base_r, g = base_g, b = base_b;

            // Fine cyber grid (32px spacing) + subtle diagonal scanlines
            bool gx = ((x % 32) == 0);
            bool gy = ((y % 32) == 0);
            if (gx || gy) {
                r += 6.0f; g += 22.0f; b += 34.0f;
            }
            if ((y & 3) == 0) {
                r *= 0.90f; g *= 0.92f; b *= 0.94f;
            }

            // Diagonal circuit accent in the sidebars
            if (((x + y) % 64) == 0 || ((x - y + 1024) % 64) == 0) {
                r += 4.0f; g += 14.0f; b += 22.0f;
            }

            // Soft cyan glow along the 4:3 frame border
            float dl = std::fabs(static_cast<float>(x) - edge_l);
            float dr = std::fabs(static_cast<float>(x) - edge_r);
            float d  = std::min(dl, dr);
            if (d < 10.0f) {
                float glow = (1.0f - d / 10.0f);
                glow = glow * glow;
                r += 30.0f * glow;
                g += 130.0f * glow;
                b += 175.0f * glow;
            }

            uint8_t cr = static_cast<uint8_t>(std::clamp(static_cast<int>(r), 0, 255));
            uint8_t cg = static_cast<uint8_t>(std::clamp(static_cast<int>(g), 0, 255));
            uint8_t cb = static_cast<uint8_t>(std::clamp(static_cast<int>(b), 0, 255));
            row[x] = static_cast<uint32_t>(cr) |
                     (static_cast<uint32_t>(cg) << 8) |
                     (static_cast<uint32_t>(cb) << 16) |
                     0xFF000000u;
        }
    }
}

} // namespace bfe
