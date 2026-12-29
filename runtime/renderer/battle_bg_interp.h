#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace bfe {

struct BattleBgQuad {
    uint64_t tex_key = 0;
    float x0 = 0.0f;
    float y0 = 0.0f;
    float w  = 0.0f;
    float h  = 0.0f;
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 0.0f;
    float v1 = 0.0f;
};

// Compute the exact screen-space translation (out_dx, out_dy) of the battle floor tilemap
// between two consecutive 30Hz game frames directly from the rendered floor quads.
//
// Why direct vertex consensus instead of camera registers:
// - H3D double-buffers its render queue (1-frame latency between hle_battle_draw_map()
//   and the DMA kick that renders those tiles), so camera register deltas lag or lead
//   the actual drawn tiles by 1 frame during acceleration/deceleration and camera cuts.
// - During event-battle zoom-in sequences, floor tiles are scaled non-uniformly by zoom,
//   so a raw camera delta does not match screen-space tile displacement.
// - Matching interior 128x128 floor tiles by (tex_key, UV, size) and taking the consensus
//   translation yields sub-pixel exact (dx, dy) with zero frame lag, and automatically
//   declines during camera cuts or zoom animations.
inline bool compute_battle_bg_scroll_delta(const BattleBgQuad* prev_quads, size_t prev_count,
                                           const BattleBgQuad* cur_quads, size_t cur_count,
                                           float& out_dx, float& out_dy,
                                           size_t* out_consensus_votes = nullptr,
                                           size_t* out_total_votes = nullptr) {
    out_dx = 0.0f;
    out_dy = 0.0f;
    if (out_consensus_votes) *out_consensus_votes = 0;
    if (out_total_votes) *out_total_votes = 0;
    if (!prev_quads || !cur_quads || prev_count == 0 || cur_count == 0) {
        return false;
    }

    constexpr size_t kMaxVotes = 96;
    struct Vote {
        float dx;
        float dy;
    };
    Vote unique_votes[kMaxVotes];
    Vote all_votes[kMaxVotes];
    size_t n_unique = 0;
    size_t n_all = 0;

    constexpr float kMaxDelta = 64.0f;
    constexpr float kUvTol = 0.002f;
    constexpr float kSizeTol = 0.5f;

    for (size_t i = 0; i < cur_count && n_all < kMaxVotes; ++i) {
        const BattleBgQuad& cq = cur_quads[i];
        // Ignore thin edge-clipped slivers so only stable tiles vote.
        if (cq.w < 16.0f || cq.h < 16.0f) continue;

        float best_d2 = kMaxDelta * kMaxDelta * 2.0f + 1.0f;
        float best_dx = 0.0f;
        float best_dy = 0.0f;
        size_t match_count = 0;

        for (size_t j = 0; j < prev_count; ++j) {
            const BattleBgQuad& pq = prev_quads[j];
            if (pq.tex_key != cq.tex_key) continue;
            if (std::fabs(pq.w - cq.w) > kSizeTol || std::fabs(pq.h - cq.h) > kSizeTol) continue;
            if (std::fabs(pq.u0 - cq.u0) > kUvTol || std::fabs(pq.v0 - cq.v0) > kUvTol ||
                std::fabs(pq.u1 - cq.u1) > kUvTol || std::fabs(pq.v1 - cq.v1) > kUvTol) {
                continue;
            }
            const float dx = cq.x0 - pq.x0;
            const float dy = cq.y0 - pq.y0;
            if (std::fabs(dx) > kMaxDelta || std::fabs(dy) > kMaxDelta) continue;
            ++match_count;
            const float d2 = dx * dx + dy * dy;
            if (d2 < best_d2) {
                best_d2 = d2;
                best_dx = dx;
                best_dy = dy;
            }
        }
        if (match_count > 0) {
            all_votes[n_all++] = { best_dx, best_dy };
            // Prefer unambiguous tiles that have only one candidate within kMaxDelta.
            // Repeated small floor tiles (e.g. 16px/32px grid) can otherwise match a
            // neighboring identical tile when scroll speed exceeds half the tile pitch.
            if (match_count == 1 && n_unique < kMaxVotes) {
                unique_votes[n_unique++] = { best_dx, best_dy };
            }
        }
    }

    const Vote* votes = (n_unique >= 2) ? unique_votes : all_votes;
    const size_t n_votes = (n_unique >= 2) ? n_unique : n_all;

    if (out_total_votes) *out_total_votes = n_votes;
    if (n_votes < 2) {
        return false;
    }

    constexpr float kConsensusTol = 0.35f;
    size_t best_count = 0;
    float best_sum_dx = 0.0f;
    float best_sum_dy = 0.0f;

    for (size_t i = 0; i < n_votes; ++i) {
        size_t cnt = 0;
        float sdx = 0.0f;
        float sdy = 0.0f;
        for (size_t j = 0; j < n_votes; ++j) {
            if (std::fabs(votes[j].dx - votes[i].dx) <= kConsensusTol &&
                std::fabs(votes[j].dy - votes[i].dy) <= kConsensusTol) {
                ++cnt;
                sdx += votes[j].dx;
                sdy += votes[j].dy;
            }
        }
        if (cnt > best_count) {
            best_count = cnt;
            best_sum_dx = sdx;
            best_sum_dy = sdy;
        }
    }

    if (out_consensus_votes) *out_consensus_votes = best_count;
    // Require a clear majority agreeing on one rigid translation (rejects zoom/camera cuts).
    if (best_count < 2 || best_count * 2 < n_votes) {
        return false;
    }

    out_dx = best_sum_dx / static_cast<float>(best_count);
    out_dy = best_sum_dy / static_cast<float>(best_count);
    return true;
}

} // namespace bfe
