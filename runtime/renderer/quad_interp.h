#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace bfe {

struct PrevQuadRef {
    uint64_t tex_key;
    uint32_t vtx_start;
    float    cx, cy, w, h;
    float    u0, v0, u1, v1;
    uint8_t  flags; // bit0=textured, bit1=modulate, bit2=blend_en, bits3..4=blend_c
    int      next;
};

// O(N) 2D spatial-hash matcher for 60fps intermediate frame quad interpolation.
//
// Previously, quads were hashed only by (tex_key, flags, UV) into 256 buckets.
// Effects that draw hundreds of identical-UV sprites (such as the ADV chapter title
// CChapterHex grid with ~600-900 identical hexagon quads per frame) hashed every quad
// into a single bucket, causing O(N^2) ~800k-iteration linked-list scans on the Vita
// render thread (~97ms/frame -> ~10 FPS).
//
// Because matching is bounded by kMaxDist (64px for textured, 1px for untextured),
// hashing into 64x64px spatial cells guarantees exact equivalence while keeping each
// cell tiny. Matched entries are unlinked in O(1) so consumed quads are never revisited.
class QuadSpatialMatcher {
public:
    static constexpr int   kBuckets         = 1024;
    static constexpr float kCellSize        = 64.0f;
    static constexpr float kInvCellSize     = 1.0f / kCellSize;
    static constexpr float kMaxDist         = 64.0f;
    static constexpr float kMaxDistSq       = kMaxDist * kMaxDist;
    static constexpr int   kMaxProbePerCell = 64;

    void clear() {
        std::memset(heads_, -1, sizeof(heads_));
        quads_.clear();
    }

    void reserve(size_t n) {
        quads_.reserve(n);
    }

    static inline int cell_coord(float c) {
        if (c < -4096.0f) c = -4096.0f;
        else if (c > 4096.0f) c = 4096.0f;
        return static_cast<int>(std::floor(c * kInvCellSize));
    }

    static inline uint32_t uv_hash(float u0, float v0) {
        int iu = static_cast<int>(u0 * 255.0f);
        int iv = static_cast<int>(v0 * 255.0f);
        return static_cast<uint32_t>(iu) ^ (static_cast<uint32_t>(iv) << 4);
    }

    static inline int bucket_for(uint64_t tex_key, uint8_t flags, uint32_t uvh, int gx, int gy) {
        uint32_t h = static_cast<uint32_t>(tex_key ^ (tex_key >> 17) ^ (tex_key >> 33));
        h ^= static_cast<uint32_t>(flags) * 0x9e3779b1u;
        h ^= uvh * 0x85ebca6bu;
        h ^= static_cast<uint32_t>(gx) * 0x27d4eb2du;
        h ^= static_cast<uint32_t>(gy) * 0x165667b1u;
        return static_cast<int>((h ^ (h >> 10)) & (kBuckets - 1));
    }

    void add_prev(uint64_t tex_key, uint32_t vtx_start,
                  float cx, float cy, float w, float h,
                  float u0, float v0, float u1, float v1,
                  uint8_t flags) {
        int gx = cell_coord(cx);
        int gy = cell_coord(cy);
        uint32_t uvh = (flags & 1u) ? uv_hash(u0, v0) : 0u;
        int b = bucket_for(tex_key, flags, uvh, gx, gy);
        int idx = static_cast<int>(quads_.size());
        quads_.push_back({
            tex_key, vtx_start, cx, cy, w, h, u0, v0, u1, v1, flags, heads_[b]
        });
        heads_[b] = idx;
    }

    // Find and unlink the closest matching previous-frame quad.
    // Returns index into quads() on hit, or -1 if no match is found.
    int match_and_consume(uint64_t tex_key, uint8_t flags, bool textured,
                          float cx, float cy, float qw, float qh,
                          float u0, float v0, float u1, float v1,
                          float& out_best_d2,
                          size_t* out_probes = nullptr) {
        const float tol_w  = textured ? std::max(4.0f, qw * 0.25f) : 1.0f;
        const float tol_h  = textured ? std::max(4.0f, qh * 0.25f) : 1.0f;
        const float max_d2 = textured ? kMaxDistSq : 1.0f;

        const int gx = cell_coord(cx);
        const int gy = cell_coord(cy);
        const uint32_t uvh = textured ? uv_hash(u0, v0) : 0u;

        int best = -1;
        int* best_prev_ptr = nullptr;
        float best_d2 = max_d2;
        size_t probes = 0;

        auto search_cell = [&](int cgx, int cgy) -> bool {
            int b = bucket_for(tex_key, flags, uvh, cgx, cgy);
            int* prev_ptr = &heads_[b];
            int idx = *prev_ptr;
            int cell_probes = 0;
            while (idx >= 0 && cell_probes < kMaxProbePerCell) {
                const PrevQuadRef& pr = quads_[idx];
                ++probes;
                ++cell_probes;
                if (pr.tex_key == tex_key && pr.flags == flags) {
                    bool ok = true;
                    if (textured) {
                        if (std::fabs(pr.u0 - u0) > 0.002f || std::fabs(pr.v0 - v0) > 0.002f ||
                            std::fabs(pr.u1 - u1) > 0.002f || std::fabs(pr.v1 - v1) > 0.002f) {
                            ok = false;
                        }
                    }
                    if (ok && std::fabs(pr.w - qw) <= tol_w && std::fabs(pr.h - qh) <= tol_h) {
                        float dx = cx - pr.cx;
                        float dy = cy - pr.cy;
                        float d2 = dx * dx + dy * dy;
                        if (d2 < best_d2) {
                            best_d2 = d2;
                            best = idx;
                            best_prev_ptr = prev_ptr;
                            if (d2 <= 1e-4f) {
                                return true; // Exact stationary match: no closer candidate possible
                            }
                        }
                    }
                }
                prev_ptr = &quads_[idx].next;
                idx = *prev_ptr;
            }
            return false;
        };

        // 1. Always search the home cell first (hits immediately for stationary quads)
        if (!search_cell(gx, gy) && best_d2 > 0.01f) {
            if (textured) {
                // 2. Textured quads may move up to 64px across cell boundaries -> check 8 neighbors
                static constexpr int kOffsets[8][2] = {
                    {-1,  0}, { 1,  0}, { 0, -1}, { 0,  1},
                    {-1, -1}, { 1, -1}, {-1,  1}, { 1,  1}
                };
                for (int i = 0; i < 8; ++i) {
                    if (search_cell(gx + kOffsets[i][0], gy + kOffsets[i][1])) {
                        break;
                    }
                }
            } else {
                // Untextured quads only match within 1px: only probe neighbor cells if within 1px of an edge
                float cell_x0 = static_cast<float>(gx) * kCellSize;
                float cell_y0 = static_cast<float>(gy) * kCellSize;
                int dx_dir = (cx - cell_x0 < 1.0f) ? -1 : ((cell_x0 + kCellSize - cx < 1.0f) ? 1 : 0);
                int dy_dir = (cy - cell_y0 < 1.0f) ? -1 : ((cell_y0 + kCellSize - cy < 1.0f) ? 1 : 0);
                if (dx_dir != 0) search_cell(gx + dx_dir, gy);
                if (dy_dir != 0) search_cell(gx, gy + dy_dir);
                if (dx_dir != 0 && dy_dir != 0) search_cell(gx + dx_dir, gy + dy_dir);
            }
        }

        if (out_probes) *out_probes = probes;
        if (best >= 0 && best_prev_ptr) {
            *best_prev_ptr = quads_[best].next; // O(1) unlink so consumed quad is never scanned again
            out_best_d2 = best_d2;
            return best;
        }
        return -1;
    }

    const std::vector<PrevQuadRef>& quads() const { return quads_; }

private:
    int heads_[kBuckets];
    std::vector<PrevQuadRef> quads_;
};

} // namespace bfe
