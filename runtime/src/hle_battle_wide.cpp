#include "hle.h"
#include "recomp_runtime.h"
#include <algorithm>
#include <cstring>

namespace bfe {

// Expanded-column battle tilemap renderer replacing func_001c2038.
// The original PS2 function allocates a 42-column (672px) stack array `col_y[42]`
// and hardcodes `< 42` in its tile-merging loops, which clips battle maps on the right
// whenever viewport width exceeds 672px. Expanding `col_y` to 64 columns (1024px)
// enables full 848x448 true widescreen battle rendering without right-edge tile cutoff.
void hle_battle_draw_map(CpuContext& ctx) {
    EeMemory* const _mem = ctx.mem;
    uint8_t* const __restrict _ram = _mem->main_ram();
    hle_notify_event_battle_map_drawn(_mem);
    int32_t col_y[64];

    ctx.set_u32(29, ctx.u32(29) + static_cast<uint32_t>(-384));
    ctx.set_u32(11, 0x003c0000u);
    ee_w64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(288)), ctx.u64(16));
    ctx.set_u32(11, ctx.u32(11) + static_cast<uint32_t>(-16948));
    ee_w64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(296)), ctx.u64(17));
    ee_w64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(304)), ctx.u64(18));
    ee_w64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(312)), ctx.u64(19));
    ee_w64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(320)), ctx.u64(20));
    ee_w64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(328)), ctx.u64(21));
    ee_w64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(336)), ctx.u64(22));
    ee_w64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(344)), ctx.u64(23));
    ee_w64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(352)), ctx.u64(30));
    ee_w64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(360)), ctx.u64(31));
    ee_w32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(372)), ctx.f[21].u);
    ee_w32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(368)), ctx.f[20].u);
    ctx.set_u32(19, ee_r32(_ram, _mem, (ctx.u32(4) + static_cast<uint32_t>(56))));
    ctx.f[12].u = ee_r32(_ram, _mem, ctx.u32(11));
    ee_w32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(264)), ctx.u32(0));
    ctx.set_u32(31, 0x001c2088u);
    ee_w32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(268)), ctx.u32(0));
    dispatch_indirect_call(ctx, 0x0011ce18u);

    ctx.set_u32(15, 0x00340000u);
    ctx.set_s32(12, static_cast<int16_t>(ee_r16(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(40)))));
    ctx.set_u32(9, ctx.u32(15) + static_cast<uint32_t>(1848));
    ctx.set_u32(14, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(168))));
    ctx.set_s32(13, static_cast<int16_t>(ee_r16(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(42)))));
    ctx.set_u32(15, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(172))));
    ctx.set_u32(14, ctx.u32(14) - ctx.u32(12));
    ee_w32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(8)), ctx.u32(14));
    ctx.set_u32(15, ctx.u32(15) - ctx.u32(13));
    ee_w32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(12)), ctx.u32(15));
    ctx.set_u32(12, ee_r32(_ram, _mem, (ctx.u32(9) + static_cast<uint32_t>(4940))));
    ctx.set_u32(15, ee_r32(_ram, _mem, ctx.u32(12)));
    ctx.set_u64(14, (ctx.s64(14) < ctx.s64(15)) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(14) == ctx.u64(0));
        if (_taken) {
            ctx.set_u32(10, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(12))));
            goto L_001c20d0;
        }
    }
    ee_w32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(8)), ctx.u32(15));
    ctx.set_u32(12, ee_r32(_ram, _mem, (ctx.u32(9) + static_cast<uint32_t>(4940))));
    ctx.set_u32(10, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(12))));
L_001c20d0:
    ctx.set_u32(14, ee_r32(_ram, _mem, (ctx.u32(12) + static_cast<uint32_t>(4))));
    ctx.set_u64(15, (ctx.s64(10) < ctx.s64(14)) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) == ctx.u64(0));
        if (_taken) {
            ctx.set_u32(13, ee_r32(_ram, _mem, (ctx.u32(12) + static_cast<uint32_t>(8))));
            goto L_001c20f0;
        }
    }
    ee_w32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(12)), ctx.u32(14));
    ctx.set_u64(10, ctx.u64(14) + ctx.u64(0));
    ctx.set_u32(12, ee_r32(_ram, _mem, (ctx.u32(9) + static_cast<uint32_t>(4940))));
    ctx.set_u32(13, ee_r32(_ram, _mem, (ctx.u32(12) + static_cast<uint32_t>(8))));
L_001c20f0:
    ctx.set_u32(14, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(16))));
    ctx.set_u32(11, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(8))));
    ctx.set_u32(13, ctx.u32(13) - ctx.u32(14));
    ctx.set_u64(15, (ctx.s64(11) < ctx.s64(13)) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) != ctx.u64(0));
        if (_taken) {
            ctx.set_u32(15, ee_r32(_ram, _mem, (ctx.u32(12) + static_cast<uint32_t>(12))));
            goto L_001c2118;
        }
    }
    ee_w32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(8)), ctx.u32(13));
    ctx.set_u64(11, ctx.u64(13) + ctx.u64(0));
    ctx.set_u32(12, ee_r32(_ram, _mem, (ctx.u32(9) + static_cast<uint32_t>(4940))));
    ctx.set_u32(15, ee_r32(_ram, _mem, (ctx.u32(12) + static_cast<uint32_t>(12))));
L_001c2118:
    ctx.set_u32(14, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(20))));
    ctx.set_u32(15, ctx.u32(15) - ctx.u32(14));
    ctx.set_u64(13, (ctx.s64(10) < ctx.s64(15)) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(13) != ctx.u64(0));
        if (_taken) {
            ctx.set_u32(14, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(244))));
            goto L_001c2138;
        }
    }
    ee_w32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(12)), ctx.u32(15));
    ctx.set_u64(10, ctx.u64(15) + ctx.u64(0));
    ctx.set_u32(14, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(244))));
L_001c2138:
    ctx.set_u32(15, ctx.u32(0) + static_cast<uint32_t>(256));
    {
        bool _taken = (ctx.u64(14) != ctx.u64(15));
        if (_taken) {
            ctx.set_u32(15, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(72))));
            goto L_001c2154;
        }
    }
    ctx.set_u32(15, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(248))));
    {
        bool _taken = (ctx.u64(15) == ctx.u64(14));
        ctx.set_u32(12, ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(264))));
        if (_taken) { goto L_001c216c; }
    }
    ctx.set_u32(15, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(72))));
L_001c2154:
    ctx.set_u32(14, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(76))));
    ctx.set_u32(15, ctx.u32(15) - ctx.u32(11));
    ctx.set_u32(14, ctx.u32(14) - ctx.u32(10));
    ee_w32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(264)), ctx.u32(15));
    ee_w32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(268)), ctx.u32(14));
    ctx.set_u32(12, ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(264))));
L_001c216c:
    ctx.set_u32(16, 0x00340000u);
    ctx.set_u32(13, ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(268))));
    ctx.set_u32(16, ctx.u32(16) + static_cast<uint32_t>(1848));
    ctx.set_u32(15, ctx.u32(11) + ctx.u32(12));
    ctx.set_u32(11, 0x003c0000u);
    ctx.set_u32(14, ctx.u32(10) + ctx.u32(13));
    const bool is_full_battle_vp = (ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(20))) == 480u);
    if (is_full_battle_vp) {
        hle_set_battle_camera(static_cast<int32_t>(ctx.u32(15)), static_cast<int32_t>(ctx.u32(14)));
    }
    ctx.set_u32(11, ctx.u32(11) + static_cast<uint32_t>(-16944));
    ctx.set_s32(18, ctx.s32(15) >> 4);
    ctx.f[20].u = ee_r32(_ram, _mem, ctx.u32(11));
    ctx.set_s32(17, ctx.s32(14) >> 4);
    ctx.set_u32(12, ctx.u32(17) << 4);
    ctx.set_u32(13, ctx.u32(18) << 4);
    ctx.f[14].u = ctx.f[20].u;
    ctx.set_u32(14, ctx.u32(14) - ctx.u32(12));
    ctx.f[15].u = ctx.f[20].u;
    ctx.set_u32(15, ctx.u32(15) - ctx.u32(13));
    ctx.f[12].u = ctx.f[20].u;
    ee_w32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(56)), ctx.u32(15));
    ctx.f[13].u = ctx.f[20].u;
    ctx.set_u32(31, 0x001c21c0u);
    ee_w32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(60)), ctx.u32(14));
    dispatch_indirect_call(ctx, 0x0010b6b8u);
    ctx.f[12].u = ctx.f[20].u;
    ctx.set_u32(31, 0x001c21ccu);
    ctx.f[13].u = ctx.f[20].u;
    dispatch_indirect_call(ctx, 0x0010bfb0u);
    ctx.set_u32(13, ee_r32(_ram, _mem, (ctx.u32(16) + static_cast<uint32_t>(796))));
    ctx.set_u32(14, ctx.u32(0) + static_cast<uint32_t>(44));
    ctx.set_u32(15, 0x00280000u);
    ctx.set_u64(4, ctx.u64(0) + ctx.u64(0));
    mips_mult(ctx, ctx.s32(13), ctx.s32(14), 13);
    ctx.set_u32(15, ctx.u32(15) + static_cast<uint32_t>(23304));
    ctx.set_u32(13, ctx.u32(13) + ctx.u32(15));
    ctx.set_s32(13, static_cast<int16_t>(ee_r16(_ram, _mem, (ctx.u32(13) + static_cast<uint32_t>(2)))));
    ctx.set_u32(31, 0x001c21f4u);
    ee_w32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(260)), ctx.u32(13));
    dispatch_indirect_call(ctx, 0x0011ce38u);

    // Clear 64-column height tracker (expanded from original 42 columns)
    std::memset(col_y, 0, sizeof(col_y));

    ctx.set_s32(15, static_cast<int16_t>(ee_r16(_ram, _mem, (ctx.u32(16) + static_cast<uint32_t>(782)))));
    mips_mult(ctx, ctx.s32(17), ctx.s32(15), 17);
    ctx.set_u32(17, ctx.u32(17) + ctx.u32(18));
    ctx.set_u32(31, 0x001c2218u);
    ee_w32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(256)), ctx.u32(17));
    dispatch_indirect_call(ctx, 0x0011ce28u);
    ctx.set_u32(12, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(56))));
    ctx.f[20].u = ctx.f[0].u;
    ctx.set_u32(15, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(60))));
    ctx.set_u32(14, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(20))));
    ctx.set_u32(12, ctx.u32(0) - ctx.u32(12));
    ctx.set_u32(13, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(16))));
    ctx.set_u32(22, ctx.u32(0) - ctx.u32(15));
    ctx.set_s32(23, static_cast<int16_t>(ee_r16(_ram, _mem, (ctx.u32(16) + static_cast<uint32_t>(782)))));
    ctx.set_u32(21, ctx.u32(14) + static_cast<uint32_t>(16));
    ee_w32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(272)), ctx.u32(12));
    ctx.set_u32(20, ctx.u32(13) + static_cast<uint32_t>(16));
    ctx.set_u32(13, ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(272))));

    // Tag floor tilemap draws with +512.0f Z so GxmRenderer can apply coherent camera-delta 60fps scrolling.
    // Note: func_0010e188 and func_0010f028 take Z from $f14 (= ctx.f[20]), which was already loaded from
    // func_0011ce28 above (line 183), NOT from kH3dCurZAddr directly. Tag ctx.f[20] directly.
    constexpr float kBattleBgZTagOffset = 512.0f;
    if (is_full_battle_vp && ctx.f[20].f < 384.0f) {
        ctx.f[20].f += kBattleBgZTagOffset;
    }

L_001c2248:
    ctx.set_u64(17, ctx.u64(0) + ctx.u64(0));
    ctx.set_u32(16, ctx.u32(0) + static_cast<uint32_t>(32));
    ctx.set_u64(7, ctx.u64(0) + ctx.u64(0));
    ctx.set_u64(15, (ctx.s64(13) < ctx.s64(20)) ? 1ull : 0ull);
L_001c225c:
    {
        bool _taken = (ctx.u64(15) == ctx.u64(0));
        ctx.set_u32(13, ctx.u32(13) + static_cast<uint32_t>(16));
        if (_taken) { goto L_001c228c; }
    }
    ctx.set_u32(14, static_cast<uint32_t>(col_y[ctx.u32(7)]));
    ctx.set_u64(15, (ctx.s64(14) < ctx.s64(16)) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) == ctx.u64(0));
        if (_taken) { goto L_001c227c; }
    }
    ctx.set_u64(16, ctx.u64(14) + ctx.u64(0));
    ctx.set_u64(17, ctx.u64(7) + ctx.u64(0));
L_001c227c:
    ctx.set_u32(7, ctx.u32(7) + static_cast<uint32_t>(1));
    ctx.set_u64(15, (ctx.s64(7) < 64ll) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) != ctx.u64(0));
        ctx.set_u64(15, (ctx.s64(13) < ctx.s64(20)) ? 1ull : 0ull);
        if (_taken) { goto L_001c225c; }
    }
L_001c228c:
    ctx.set_u32(30, ctx.u32(16) << 4);
    ctx.set_u32(15, ctx.u32(22) + ctx.u32(30));
    ctx.set_u64(15, (ctx.s64(15) < ctx.s64(21)) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) == ctx.u64(0));
        mips_mult(ctx, ctx.s32(16), ctx.s32(23), 13);
        if (_taken) { goto L_001c2610; }
    }
    ctx.set_u32(12, ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(256))));
    ctx.set_u32(11, 0x00340000u);
    ctx.set_u32(15, ctx.u32(12) + ctx.u32(17));
    ctx.set_u32(11, ctx.u32(11) + static_cast<uint32_t>(1848));
    ctx.set_u32(12, ctx.u32(0) + static_cast<uint32_t>(6));
    ctx.set_u32(14, ee_r32(_ram, _mem, (ctx.u32(11) + static_cast<uint32_t>(4808))));
    ctx.set_u32(15, ctx.u32(15) + ctx.u32(13));
    mips_mult(ctx, ctx.s32(15), ctx.s32(12), 15);
    ctx.set_u32(6, ctx.u32(14) + ctx.u32(15));
    ctx.set_s32(4, static_cast<int16_t>(ee_r16(_ram, _mem, ctx.u32(6))));
    ctx.set_u64(13, ctx.u64(6) + ctx.u64(0));
    ctx.set_s32(18, static_cast<int16_t>(ee_r16(_ram, _mem, (ctx.u32(6) + static_cast<uint32_t>(2)))));
    ctx.set_u32(6, ctx.u32(6) + static_cast<uint32_t>(6));
    ctx.set_s32(10, static_cast<int16_t>(ee_r16(_ram, _mem, (ctx.u32(6) + static_cast<uint32_t>(2)))));
    ctx.set_s32(14, static_cast<int16_t>(ee_r16(_ram, _mem, ctx.u32(6))));
    ctx.set_u64(15, ctx.u64(4) | ctx.u64(10));
    ctx.set_u64(14, ctx.u64(14) | ctx.u64(18));
    ctx.set_u64(15, ctx.u64(15) | ctx.u64(14));
    {
        bool _taken = (ctx.u64(15) != ctx.u64(0));
        ctx.set_u64(6, ctx.u64(13) + ctx.u64(0));
        if (_taken) { goto L_001c2480; }
    }
    ctx.set_u64(25, ctx.u64(0) + ctx.u64(0));
    ctx.set_u32(24, ctx.u32(0) + static_cast<uint32_t>(32));
    ctx.set_u64(15, (ctx.s64(17) < 64ll) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) == ctx.u64(0));
        ctx.set_u64(7, ctx.u64(17) + ctx.u64(0));
        if (_taken) { goto L_001c23c0; }
    }
    mips_mult(ctx, ctx.s32(23), ctx.s32(12), 4);
    ctx.set_u32(14, ctx.u32(17) << 4);
    ctx.set_u32(3, ctx.u32(0) + static_cast<uint32_t>(6));
    ctx.set_u32(12, ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(272))));
    ctx.set_u32(5, ctx.u32(14) + ctx.u32(12));
L_001c2324:
    ctx.set_u32(15, static_cast<uint32_t>(col_y[ctx.u32(7)]));
    ctx.set_u64(15, (ctx.s64(16) < ctx.s64(15)) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) != ctx.u64(0));
        ctx.set_u64(15, (ctx.s64(5) < ctx.s64(20)) ? 1ull : 0ull);
        if (_taken) { goto L_001c23c0; }
    }
    {
        bool _taken = (ctx.u64(15) == ctx.u64(0));
        ctx.set_u32(12, ctx.u32(0) + static_cast<uint32_t>(1));
        if (_taken) { goto L_001c23c4; }
    }
    ctx.set_s32(15, static_cast<int16_t>(ee_r16(_ram, _mem, ctx.u32(6))));
    ctx.set_s32(14, static_cast<int16_t>(ee_r16(_ram, _mem, (ctx.u32(6) + static_cast<uint32_t>(2)))));
    ctx.set_u64(15, ctx.u64(15) | ctx.u64(14));
    {
        bool _taken = (ctx.u64(15) != ctx.u64(0));
        if (_taken) {
            ctx.set_u64(14, ctx.u64(24) ^ 0x0020ull);
            goto L_001c23c8;
        }
    }
    ctx.set_u32(8, ctx.u32(16) + static_cast<uint32_t>(1));
    ctx.set_u32(25, ctx.u32(25) + static_cast<uint32_t>(1));
    ctx.set_u64(15, (ctx.s64(8) < 32ll) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) == ctx.u64(0));
        ctx.set_u32(9, ctx.u32(6) + ctx.u32(4));
        if (_taken) { goto L_001c23a0; }
    }
    mips_mult(ctx, ctx.s32(23), ctx.s32(3), 13);
    ctx.set_u32(15, ctx.u32(8) << 4);
    ctx.set_u32(11, ctx.u32(15) + ctx.u32(22));
L_001c2370:
    ctx.set_u64(15, (ctx.s64(11) < ctx.s64(21)) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) == ctx.u64(0));
        ctx.set_u32(11, ctx.u32(11) + static_cast<uint32_t>(16));
        if (_taken) { goto L_001c23a0; }
    }
    ctx.set_s32(15, static_cast<int16_t>(ee_r16(_ram, _mem, ctx.u32(9))));
    ctx.set_s32(14, static_cast<int16_t>(ee_r16(_ram, _mem, (ctx.u32(9) + static_cast<uint32_t>(2)))));
    ctx.set_u64(15, ctx.u64(15) | ctx.u64(14));
    {
        bool _taken = (ctx.u64(15) != ctx.u64(0));
        ctx.set_u32(9, ctx.u32(9) + ctx.u32(13));
        if (_taken) { goto L_001c23a0; }
    }
    ctx.set_u32(8, ctx.u32(8) + static_cast<uint32_t>(1));
    ctx.set_u64(15, (ctx.s64(8) < 32ll) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) != ctx.u64(0));
        ctx.set_u32(12, ctx.u32(12) + static_cast<uint32_t>(1));
        if (_taken) { goto L_001c2370; }
    }
L_001c23a0:
    ctx.set_u64(15, (ctx.s64(12) < ctx.s64(24)) ? 1ull : 0ull);
    ctx.set_u32(7, ctx.u32(7) + static_cast<uint32_t>(1));
    if (ctx.u64(15) != 0) ctx.set_u64(24, ctx.u64(12));
    ctx.set_u32(5, ctx.u32(5) + static_cast<uint32_t>(16));
    ctx.set_u64(15, (ctx.s64(7) < 64ll) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) != ctx.u64(0));
        ctx.set_u32(6, ctx.u32(6) + static_cast<uint32_t>(6));
        if (_taken) { goto L_001c2324; }
    }
L_001c23c0:
    ctx.set_u32(12, ctx.u32(0) + static_cast<uint32_t>(1));
L_001c23c4:
    ctx.set_u64(14, ctx.u64(24) ^ 0x0020ull);
L_001c23c8:
    ctx.set_u32(11, ctx.u32(17) + ctx.u32(25));
    ctx.set_u64(15, (ctx.s64(17) < ctx.s64(11)) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) == ctx.u64(0));
        if (ctx.u64(14) != 0) ctx.set_u64(12, ctx.u64(24));
        if (_taken) { goto L_001c2408; }
    }
    {
        int32_t next_y = static_cast<int32_t>(ctx.u32(16) + ctx.u32(12));
        for (uint32_t c = ctx.u32(17); c < ctx.u32(11) && c < 64u; ++c) {
            col_y[c] = next_y;
        }
    }
L_001c2408:
    ctx.f[12].u = ctx.u32(25);
    ctx.set_u32(15, ctx.u32(0) + static_cast<uint32_t>(16));
    ctx.f[13].u = ctx.u32(12);
    ctx.f[12].f = static_cast<float>(ctx.f[12].s);
    ee_w16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(6)), static_cast<uint16_t>(ctx.u32(15)));
    ctx.f[13].f = static_cast<float>(ctx.f[13].s);
    ee_w16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(4)), static_cast<uint16_t>(ctx.u32(15)));
    ee_w16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(2)), static_cast<uint16_t>(ctx.u32(0)));
    ctx.set_u32(31, 0x001c2430u);
    ee_w16_ram(_ram, ctx.u32(29), static_cast<uint16_t>(ctx.u32(0)));
    dispatch_indirect_call(ctx, 0x0010bfb0u);
    ctx.set_u32(13, ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(272))));
    ctx.set_u32(15, ctx.u32(17) << 4);
    ctx.set_u32(14, ctx.u32(22) + ctx.u32(30));
    ctx.f[14].u = ctx.f[20].u;
    ctx.set_u32(15, ctx.u32(13) + ctx.u32(15));
    ctx.f[13].u = ctx.u32(14);
    ctx.f[12].u = ctx.u32(15);
    ctx.set_u32(5, ctx.u32(0) + static_cast<uint32_t>(16));
    ctx.f[13].f = static_cast<float>(ctx.f[13].s);
    ctx.set_u32(4, ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(260))));
    ctx.f[12].f = static_cast<float>(ctx.f[12].s);
    ctx.set_u32(31, 0x001c2464u);
    ctx.set_u64(6, ctx.u64(29) + ctx.u64(0));
    dispatch_indirect_call(ctx, 0x0010e188u);
    ctx.set_u32(14, 0x003c0000u);
    ctx.set_u32(14, ctx.u32(14) + static_cast<uint32_t>(-16944));
    ctx.f[12].u = ee_r32(_ram, _mem, ctx.u32(14));
    ctx.set_u32(31, 0x001c2478u);
    ctx.f[13].u = ctx.f[12].u;
    dispatch_indirect_call(ctx, 0x0010bfb0u);
    {
        ctx.set_u32(13, ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(272))));
        goto L_001c2248;
    }

L_001c2480:
    ee_w16_ram(_ram, ctx.u32(29), static_cast<uint16_t>(ctx.u32(4)));
    ctx.set_u64(25, ctx.u64(0) + ctx.u64(0));
    ee_w16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(2)), static_cast<uint16_t>(ctx.u32(18)));
    ctx.set_u32(24, ctx.u32(0) + static_cast<uint32_t>(32));
    ctx.set_u64(15, (ctx.s64(17) < 64ll) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) == ctx.u64(0));
        ctx.set_u64(7, ctx.u64(17) + ctx.u64(0));
        if (_taken) { goto L_001c2570; }
    }
    mips_mult(ctx, ctx.s32(23), ctx.s32(12), 13);
    ctx.set_u32(11, ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(272))));
    ctx.set_u32(14, ctx.u32(17) << 4);
    ctx.set_u32(2, ctx.u32(14) + ctx.u32(11));
    ctx.set_u32(12, ctx.u32(0) + static_cast<uint32_t>(6));
    ctx.hi.d[1] = ctx.u64(12);
L_001c24c0:
    ctx.set_u32(15, static_cast<uint32_t>(col_y[ctx.u32(7)]));
    ctx.set_u64(15, (ctx.s64(16) < ctx.s64(15)) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) != ctx.u64(0));
        ctx.set_u64(15, (ctx.s64(2) < ctx.s64(20)) ? 1ull : 0ull);
        if (_taken) { goto L_001c2570; }
    }
    {
        bool _taken = (ctx.u64(15) == ctx.u64(0));
        ctx.set_u32(12, ctx.u32(0) + static_cast<uint32_t>(1));
        if (_taken) { goto L_001c2574; }
    }
    ctx.set_s32(14, static_cast<int16_t>(ee_r16(_ram, _mem, ctx.u32(6))));
    {
        bool _taken = (ctx.u64(4) != ctx.u64(14));
        ctx.set_s32(10, static_cast<int16_t>(ee_r16(_ram, _mem, (ctx.u32(6) + static_cast<uint32_t>(2)))));
        if (_taken) { goto L_001c2574; }
    }
    {
        bool _taken = (ctx.u64(18) != ctx.u64(10));
        ctx.set_u64(14, ctx.u64(24) ^ 0x0020ull);
        if (_taken) { goto L_001c2578; }
    }
    ctx.set_u32(8, ctx.u32(16) + static_cast<uint32_t>(1));
    ctx.set_u32(25, ctx.u32(25) + static_cast<uint32_t>(1));
    ctx.set_u32(9, ctx.u32(6) + ctx.u32(13));
    ctx.set_u64(15, (ctx.s64(8) < 32ll) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) == ctx.u64(0));
        ctx.set_u32(10, ctx.u32(10) + static_cast<uint32_t>(16));
        if (_taken) { goto L_001c254c; }
    }
    ctx.set_u64(14, ctx.hi.d[1]);
    ctx.set_u32(15, ctx.u32(8) << 4);
    mips_mult(ctx, ctx.s32(23), ctx.s32(14), 5);
    ctx.set_u32(11, ctx.u32(15) + ctx.u32(22));
L_001c2514:
    ctx.set_u64(15, (ctx.s64(11) < ctx.s64(21)) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) == ctx.u64(0));
        ctx.set_u32(11, ctx.u32(11) + static_cast<uint32_t>(16));
        if (_taken) { goto L_001c254c; }
    }
    ctx.set_s32(15, static_cast<int16_t>(ee_r16(_ram, _mem, (ctx.u32(9) + static_cast<uint32_t>(2)))));
    ctx.set_s32(14, static_cast<int16_t>(ee_r16(_ram, _mem, ctx.u32(9))));
    {
        bool _taken = (ctx.u64(4) != ctx.u64(14));
        ctx.set_u32(9, ctx.u32(9) + ctx.u32(5));
        if (_taken) { goto L_001c254c; }
    }
    {
        bool _taken = (ctx.u64(10) != ctx.u64(15));
        ctx.set_u64(15, (ctx.s64(12) < ctx.s64(24)) ? 1ull : 0ull);
        if (_taken) { goto L_001c2550; }
    }
    ctx.set_u32(8, ctx.u32(8) + static_cast<uint32_t>(1));
    ctx.set_u32(12, ctx.u32(12) + static_cast<uint32_t>(1));
    ctx.set_u64(15, (ctx.s64(8) < 32ll) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) != ctx.u64(0));
        ctx.set_u32(10, ctx.u32(10) + static_cast<uint32_t>(16));
        if (_taken) { goto L_001c2514; }
    }
L_001c254c:
    ctx.set_u64(15, (ctx.s64(12) < ctx.s64(24)) ? 1ull : 0ull);
L_001c2550:
    ctx.set_u32(7, ctx.u32(7) + static_cast<uint32_t>(1));
    if (ctx.u64(15) != 0) ctx.set_u64(24, ctx.u64(12));
    ctx.set_u32(4, ctx.u32(4) + static_cast<uint32_t>(16));
    ctx.set_u32(2, ctx.u32(2) + static_cast<uint32_t>(16));
    ctx.set_u64(15, (ctx.s64(7) < 64ll) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) != ctx.u64(0));
        ctx.set_u32(6, ctx.u32(6) + static_cast<uint32_t>(6));
        if (_taken) { goto L_001c24c0; }
    }
L_001c2570:
    ctx.set_u32(12, ctx.u32(0) + static_cast<uint32_t>(1));
L_001c2574:
    ctx.set_u64(14, ctx.u64(24) ^ 0x0020ull);
L_001c2578:
    ctx.set_u32(11, ctx.u32(17) + ctx.u32(25));
    ctx.set_u64(15, (ctx.s64(17) < ctx.s64(11)) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) == ctx.u64(0));
        if (ctx.u64(14) != 0) ctx.set_u64(12, ctx.u64(24));
        if (_taken) { goto L_001c25b8; }
    }
    {
        int32_t next_y = static_cast<int32_t>(ctx.u32(16) + ctx.u32(12));
        for (uint32_t c = ctx.u32(17); c < ctx.u32(11) && c < 64u; ++c) {
            col_y[c] = next_y;
        }
    }
L_001c25b8:
    ctx.set_u32(11, ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(272))));
    ctx.set_u32(15, ctx.u32(17) << 4);
    ctx.set_u32(14, ctx.u32(22) + ctx.u32(30));
    ctx.f[14].u = ctx.f[20].u;
    ctx.set_u32(15, ctx.u32(11) + ctx.u32(15));
    ctx.f[13].u = ctx.u32(14);
    ctx.f[12].u = ctx.u32(15);
    ctx.set_u32(13, ctx.u32(25) << 4);
    ctx.set_u64(14, ee_r16_ram(_ram, ctx.u32(29)));
    ctx.set_u32(12, ctx.u32(12) << 4);
    ctx.set_u64(15, ee_r16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(2))));
    ctx.f[13].f = static_cast<float>(ctx.f[13].s);
    ctx.f[12].f = static_cast<float>(ctx.f[12].s);
    ctx.set_u32(14, ctx.u32(14) + ctx.u32(13));
    ctx.set_u32(15, ctx.u32(15) + ctx.u32(12));
    ee_w16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(4)), static_cast<uint16_t>(ctx.u32(14)));
    ctx.set_u32(4, ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(260))));
    ctx.set_u64(5, ctx.u64(29) + ctx.u64(0));
    ctx.set_u32(31, 0x001c2608u);
    ee_w16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(6)), static_cast<uint16_t>(ctx.u32(15)));
    dispatch_indirect_call(ctx, 0x0010f028u);
    {
        ctx.set_u32(13, ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(272))));
        goto L_001c2248;
    }

L_001c2610:
    ctx.set_u32(31, 0x001c2618u);
    ctx.f[21].u = ctx.u32(0);
    dispatch_indirect_call(ctx, 0x0011ce28u);
    ctx.set_u32(12, 0x003c0000u);
    ee_w32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(256)), ctx.u32(0));
    ctx.set_u32(12, ctx.u32(12) + static_cast<uint32_t>(-16940));
    ctx.f[1].u = ee_r32(_ram, _mem, ctx.u32(12));
    ctx.f[0].f = ctx.f[0].f + ctx.f[1].f;
    ctx.set_u32(31, 0x001c2634u);
    ctx.f[12].u = ctx.f[0].u;
    dispatch_indirect_call(ctx, 0x0011ce18u);
    ctx.set_u32(14, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(8))));
    ctx.set_u32(13, 0x00340000u);
    ctx.set_u32(11, ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(264))));
    ctx.set_u32(12, ctx.u32(13) + static_cast<uint32_t>(1848));
    ctx.set_u32(15, ee_r32(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(12))));
    ctx.set_u32(14, ctx.u32(14) + ctx.u32(11));
    ctx.set_u32(13, ee_r32(_ram, _mem, (ctx.u32(12) + static_cast<uint32_t>(804))));
    ctx.set_u32(11, ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(268))));
    ctx.set_s32(14, ctx.s32(14) >> 4);
    ctx.set_u32(17, ctx.u32(14) << 4);
    ctx.set_u32(15, ctx.u32(15) + ctx.u32(11));
    ctx.set_s32(15, ctx.s32(15) >> 4);
    ctx.set_u32(21, ctx.u32(15) << 4);
    // Expand the map-object clip rect by +/-128px around the viewport while keeping r17/r21
    // unchanged as the draw-origin anchor. Without this margin, map structures (walls/buildings/
    // floor props) get clipped to 16px screen edges every scroll frame, mutating their UVs & size
    // and breaking 60fps quad interpolation at screen borders (causing edge block flicker/stutter).
    // Offscreen chunks are still culled cleanly by H3D's viewport cull limits in func_0010e8d4.
    constexpr int32_t kObjClipMargin = 128;
    const int32_t obj_vp_w = static_cast<int32_t>(ee_r16(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(16))));
    const int32_t obj_vp_h = static_cast<int32_t>(ee_r16(_ram, _mem, (ctx.u32(19) + static_cast<uint32_t>(20))));
    const int32_t clip_x0 = std::max<int32_t>(-32768, ctx.s32(17) - kObjClipMargin);
    const int32_t clip_y0 = std::max<int32_t>(-32768, ctx.s32(21) - kObjClipMargin);
    const int32_t clip_x1 = std::min<int32_t>(32767, ctx.s32(17) + obj_vp_w + 16 + kObjClipMargin);
    const int32_t clip_y1 = std::min<int32_t>(32767, ctx.s32(21) + obj_vp_h + 16 + kObjClipMargin);
    ee_w16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(16)), static_cast<uint16_t>(static_cast<int16_t>(clip_x0)));
    ee_w16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(18)), static_cast<uint16_t>(static_cast<int16_t>(clip_y0)));
    ee_w16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(20)), static_cast<uint16_t>(static_cast<int16_t>(clip_x1)));
    ctx.set_u32(15, static_cast<uint32_t>(clip_x1));
    ctx.set_u32(14, static_cast<uint32_t>(clip_y1));
    {
        bool _taken = (ctx.s64(13) <= 0);
        ee_w16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(22)), static_cast<uint16_t>(static_cast<int16_t>(clip_y1)));
        if (_taken) { goto L_001c28a8; }
    }
L_001c2694:
    ctx.set_u32(13, ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(256))));
    ctx.set_u32(15, ctx.u32(13) << 2);
    ctx.set_u32(15, ctx.u32(15) + ctx.u32(12));
    ctx.set_u32(15, ee_r32(_ram, _mem, (ctx.u32(15) + static_cast<uint32_t>(808))));
    {
        bool _taken = (ctx.s64(15) < 0);
        ctx.set_u32(14, 0x002f0000u);
        if (_taken) { goto L_001c288c; }
    }
    ctx.set_u32(15, ctx.u32(15) << 2);
    ctx.set_u32(14, ctx.u32(14) + static_cast<uint32_t>(-2616));
    ctx.set_u32(15, ctx.u32(15) + ctx.u32(14));
    ctx.set_u32(14, ee_r32(_ram, _mem, ctx.u32(15)));
    ctx.set_u32(18, ee_r32(_ram, _mem, (ctx.u32(14) + static_cast<uint32_t>(56))));
    ctx.set_s32(15, static_cast<int8_t>(ee_r8(_ram, _mem, (ctx.u32(18) + static_cast<uint32_t>(4)))));
    {
        bool _taken = (ctx.u64(15) != ctx.u64(0));
        ctx.set_u32(11, 0x00340000u);
        if (_taken) { goto L_001c2890; }
    }
    ctx.set_u32(13, ee_r32(_ram, _mem, (ctx.u32(18) + static_cast<uint32_t>(16))));
    ctx.set_u64(15, ee_r16(_ram, _mem, ctx.u32(13)));
    {
        bool _taken = (ctx.u64(15) == ctx.u64(0));
        ctx.set_u64(20, ctx.u64(0) + ctx.u64(0));
        if (_taken) { goto L_001c2888; }
    }
    ctx.set_u32(15, 0x003c0000u);
    ctx.set_u64(23, ctx.u64(19) + ctx.u64(0));
    ctx.set_u32(15, ctx.u32(15) + static_cast<uint32_t>(-16944));
    ctx.set_u32(19, ctx.u32(29) + static_cast<uint32_t>(32));
    ctx.f[20].u = ee_r32(_ram, _mem, ctx.u32(15));
    ctx.set_u32(22, ctx.u32(29) + static_cast<uint32_t>(16));
    ctx.set_u32(15, 0x00280000u);
    ctx.set_u32(30, ctx.u32(15) + static_cast<uint32_t>(23304));
    ctx.set_u32(15, ctx.u32(0) + static_cast<uint32_t>(20));
L_001c2700:
    ctx.set_u32(14, ee_r32(_ram, _mem, (ctx.u32(13) + static_cast<uint32_t>(16))));
    mips_mult(ctx, ctx.s32(20), ctx.s32(15), 15);
    ctx.set_u32(6, ctx.u32(0) + static_cast<uint32_t>(8));
    ctx.set_u64(4, ctx.u64(19) + ctx.u64(0));
    ctx.set_u32(16, ctx.u32(14) + ctx.u32(15));
    ctx.set_u32(20, ctx.u32(20) + static_cast<uint32_t>(1));
    ctx.set_u32(31, 0x001c2720u);
    ctx.set_u32(5, ctx.u32(16) + static_cast<uint32_t>(2));
    dispatch_indirect_call(ctx, 0x0023b564u);
    ctx.set_u32(5, ee_r32(_ram, _mem, (ctx.u32(18) + static_cast<uint32_t>(8))));
    ctx.set_u64(4, ctx.u64(19) + ctx.u64(0));
    ctx.set_u32(31, 0x001c2730u);
    ctx.set_u32(6, ee_r32(_ram, _mem, (ctx.u32(18) + static_cast<uint32_t>(12))));
    dispatch_indirect_call(ctx, 0x00101578u);
    ctx.set_u64(4, ctx.u64(29) + ctx.u64(0));
    ctx.set_u64(5, ctx.u64(22) + ctx.u64(0));
    ctx.set_u32(31, 0x001c2740u);
    ctx.set_u64(6, ctx.u64(19) + ctx.u64(0));
    dispatch_indirect_call(ctx, 0x001c1c18u);
    {
        bool _taken = (ctx.u64(2) == ctx.u64(0));
        ctx.set_u64(4, ctx.u64(0) + ctx.u64(0));
        if (_taken) { goto L_001c2870; }
    }
    ctx.set_u64(9, ee_r16_ram(_ram, ctx.u32(29)));
    ctx.set_u64(11, ee_r16(_ram, _mem, (ctx.u32(16) + static_cast<uint32_t>(10))));
    ctx.set_u64(15, ee_r16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(32))));
    ctx.set_u64(10, ee_r16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(2))));
    ctx.set_u32(11, ctx.u32(11) + ctx.u32(9));
    ctx.set_u64(12, ee_r16(_ram, _mem, (ctx.u32(16) + static_cast<uint32_t>(12))));
    ctx.set_u32(11, ctx.u32(11) - ctx.u32(15));
    ctx.set_u64(14, ee_r16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(34))));
    ctx.set_u32(12, ctx.u32(12) + ctx.u32(10));
    ctx.set_u64(13, ee_r16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(4))));
    ctx.set_u64(15, ee_r16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(6))));
    ctx.set_u32(12, ctx.u32(12) - ctx.u32(14));
    ctx.set_u32(13, ctx.u32(11) + ctx.u32(13));
    ee_w16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(48)), static_cast<uint16_t>(ctx.u32(11)));
    ctx.set_u32(15, ctx.u32(12) + ctx.u32(15));
    ee_w16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(50)), static_cast<uint16_t>(ctx.u32(12)));
    ctx.set_u32(13, ctx.u32(13) - ctx.u32(9));
    ctx.set_u32(15, ctx.u32(15) - ctx.u32(10));
    ee_w16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(52)), static_cast<uint16_t>(ctx.u32(13)));
    ctx.set_u32(31, 0x001c279cu);
    ee_w16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(54)), static_cast<uint16_t>(ctx.u32(15)));
    dispatch_indirect_call(ctx, 0x0011ce38u);
    ctx.f[12].u = ctx.f[20].u;
    ctx.f[13].u = ctx.f[20].u;
    ctx.f[14].u = ctx.f[20].u;
    ctx.set_u32(31, 0x001c27b0u);
    ctx.f[15].u = ctx.f[20].u;
    dispatch_indirect_call(ctx, 0x0010b6b8u);
    ctx.f[13].u = ctx.f[20].u;
    ctx.f[14].u = ctx.f[20].u;
    ctx.f[15].u = ctx.f[20].u;
    ctx.set_u32(31, 0x001c27c4u);
    ctx.f[12].u = ctx.f[20].u;
    dispatch_indirect_call(ctx, 0x0010b6b8u);
    ctx.f[12].u = ee_r32(_ram, _mem, (ctx.u32(18) + static_cast<uint32_t>(12)));
    ctx.set_u32(11, 0x003c0000u);
    ctx.set_u32(11, ctx.u32(11) + static_cast<uint32_t>(-16940));
    ctx.set_u32(12, 0x003c0000u);
    ctx.f[12].f = static_cast<float>(ctx.f[12].s);
    ctx.set_u32(12, ctx.u32(12) + static_cast<uint32_t>(-16936));
    ctx.f[0].u = ee_r32(_ram, _mem, ctx.u32(11));
    ctx.f[1].u = ee_r32(_ram, _mem, ctx.u32(12));
    ctx.f[12].f = ctx.f[12].f * ctx.f[0].f;
    ctx.set_u32(31, 0x001c27f0u);
    ctx.f[12].f = ctx.f[12].f + ctx.f[1].f;
    dispatch_indirect_call(ctx, 0x0011ce18u);
    ctx.set_u32(13, 0x00340000u);
    ctx.f[12].u = ctx.f[21].u;
    ctx.set_u32(13, ctx.u32(13) + static_cast<uint32_t>(1848));
    ctx.set_s32(5, static_cast<int16_t>(ee_r16_ram(_ram, ctx.u32(29))));
    ctx.set_u32(14, ee_r32(_ram, _mem, (ctx.u32(13) + static_cast<uint32_t>(800))));
    ctx.set_u32(7, ctx.u32(0) + static_cast<uint32_t>(16));
    ctx.set_s32(6, static_cast<int16_t>(ee_r16_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(2)))));
    ctx.set_u32(5, ctx.u32(5) - ctx.u32(17));
    ctx.set_u64(13, ee_r16(_ram, _mem, ctx.u32(16)));
    ctx.set_u32(15, ctx.u32(14) << 7);
    ctx.set_u32(15, ctx.u32(15) + ctx.u32(14));
    ctx.set_u32(12, ee_r32(_ram, _mem, (ctx.u32(23) + static_cast<uint32_t>(56))));
    ctx.set_u32(15, ctx.u32(15) + ctx.u32(13));
    ctx.set_u32(14, 0x00290000u);
    ctx.set_u32(14, ctx.u32(14) + static_cast<uint32_t>(2824));
    ctx.set_u32(13, ee_r32(_ram, _mem, (ctx.u32(23) + static_cast<uint32_t>(60))));
    ctx.set_u32(15, ctx.u32(15) << 2);
    ctx.set_u32(6, ctx.u32(6) - ctx.u32(21));
    ctx.set_u32(15, ctx.u32(15) + ctx.u32(14));
    ctx.set_u32(5, ctx.u32(5) - ctx.u32(12));
    ctx.set_u32(14, ee_r32(_ram, _mem, (ctx.u32(15) + static_cast<uint32_t>(4))));
    ctx.set_u32(6, ctx.u32(6) - ctx.u32(13));
    ctx.set_u32(8, ctx.u32(29) + static_cast<uint32_t>(48));
    ctx.set_u32(15, ctx.u32(0) + static_cast<uint32_t>(44));
    mips_mult(ctx, ctx.s32(14), ctx.s32(15), 14);
    ctx.set_u32(14, ctx.u32(14) + ctx.u32(30));
    ctx.set_u32(31, 0x001c2860u);
    ctx.set_s32(4, static_cast<int16_t>(ee_r16(_ram, _mem, (ctx.u32(14) + static_cast<uint32_t>(2)))));
    dispatch_indirect_call(ctx, 0x0011d1c0u);
    ctx.set_u32(15, 0x003c0000u);
    ctx.set_u32(15, ctx.u32(15) + static_cast<uint32_t>(-16932));
    ctx.f[0].u = ee_r32(_ram, _mem, ctx.u32(15));
    ctx.f[21].f = ctx.f[21].f + ctx.f[0].f;
L_001c2870:
    ctx.set_u32(13, ee_r32(_ram, _mem, (ctx.u32(18) + static_cast<uint32_t>(16))));
    ctx.set_u64(15, ee_r16(_ram, _mem, ctx.u32(13)));
    ctx.set_u64(15, (ctx.s64(20) < ctx.s64(15)) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) != ctx.u64(0));
        ctx.set_u32(15, ctx.u32(0) + static_cast<uint32_t>(20));
        if (_taken) { goto L_001c2700; }
    }
    ctx.set_u64(19, ctx.u64(23) + ctx.u64(0));
L_001c2888:
    ctx.set_u32(13, ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(256))));
L_001c288c:
    ctx.set_u32(11, 0x00340000u);
L_001c2890:
    ctx.set_u32(12, ctx.u32(11) + static_cast<uint32_t>(1848));
    ctx.set_u32(13, ctx.u32(13) + static_cast<uint32_t>(1));
    ctx.set_u32(15, ee_r32(_ram, _mem, (ctx.u32(12) + static_cast<uint32_t>(804))));
    ctx.set_u64(15, (ctx.s64(13) < ctx.s64(15)) ? 1ull : 0ull);
    {
        bool _taken = (ctx.u64(15) != ctx.u64(0));
        ee_w32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(256)), ctx.u32(13));
        if (_taken) { goto L_001c2694; }
    }
L_001c28a8:
    ctx.set_u64(16, ee_r64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(288))));
    ctx.set_u64(17, ee_r64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(296))));
    ctx.set_u64(18, ee_r64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(304))));
    ctx.set_u64(19, ee_r64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(312))));
    ctx.set_u64(20, ee_r64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(320))));
    ctx.set_u64(21, ee_r64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(328))));
    ctx.set_u64(22, ee_r64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(336))));
    ctx.set_u64(23, ee_r64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(344))));
    ctx.set_u64(30, ee_r64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(352))));
    ctx.set_u64(31, ee_r64_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(360))));
    ctx.f[21].u = ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(372)));
    ctx.f[20].u = ee_r32_ram(_ram, (ctx.u32(29) + static_cast<uint32_t>(368)));
    ctx.set_u32(29, ctx.u32(29) + static_cast<uint32_t>(384));
}

void clamp_battle_camera_target(EeMemory* mem, uint32_t vp, int32_t& target_x, int32_t& target_y) {
    if (!mem || vp < 0x00100000u || vp + 256u > EeMemory::MAIN_RAM_SIZE) return;
    // Map boundary struct pointer used by func_001c1830: *(uint32_t*)(0x00340738 + 4940) = *(0x00341a84)
    uint32_t bounds = mem->read32(0x00341a84u);
    if (bounds < 0x00100000u || bounds + 16u > EeMemory::MAIN_RAM_SIZE) return;

    int32_t zoom_x = static_cast<int32_t>(mem->read32(vp + 244u));
    int32_t zoom_y = static_cast<int32_t>(mem->read32(vp + 248u));
    int32_t half_w = 0;
    int32_t half_h = 0;
    if (zoom_x == 256 && zoom_y == 256) {
        half_w = static_cast<int16_t>(mem->read16(vp + 40u));
        half_h = static_cast<int16_t>(mem->read16(vp + 42u));
    } else {
        int32_t w32 = static_cast<int32_t>(mem->read32(vp + 32u));
        int32_t w48 = static_cast<int32_t>(mem->read32(vp + 48u));
        int32_t h36 = static_cast<int32_t>(mem->read32(vp + 36u));
        int32_t h52 = static_cast<int32_t>(mem->read32(vp + 52u));
        half_w = static_cast<int16_t>(mem->read16(vp + 24u)) - ((w32 - w48) >> 1);
        half_h = static_cast<int16_t>(mem->read16(vp + 26u)) - ((h36 - h52) >> 1);
    }

    int32_t b_left   = static_cast<int32_t>(mem->read32(bounds + 0u));
    int32_t b_top    = static_cast<int32_t>(mem->read32(bounds + 4u));
    int32_t b_right  = static_cast<int32_t>(mem->read32(bounds + 8u));
    int32_t b_bottom = static_cast<int32_t>(mem->read32(bounds + 12u));

    int32_t min_x = b_left + half_w;
    int32_t max_x = b_right - half_w;
    int32_t min_y = b_top + half_h;
    int32_t max_y = b_bottom - half_h;

    // Match func_001c1830 clamp order: min first, then max.
    if (target_x < min_x) target_x = min_x;
    if (target_x > max_x) target_x = max_x;
    if (target_y < min_y) target_y = min_y;
    if (target_y > max_y) target_y = max_y;
}

void hle_event_wait_camera(CpuContext& ctx) {
    EeMemory* const mem = ctx.mem;
    if (!mem) {
        ctx.set_s32(2, 1);
        return;
    }

    const uint64_t saved_ra = ctx.u64(31);
    const uint32_t saved_sp = ctx.u32(29);
    const uint32_t sp = saved_sp - 16u;
    ctx.set_u32(29, sp);

    uint32_t mgr = mem->read32(0x0030a960u); // 0x00310000 - 22176
    uint32_t vp = (mgr >= 0x00100000u && mgr + 60u <= EeMemory::MAIN_RAM_SIZE)
        ? mem->read32(mgr + 56u) : 0u;

    ctx.set_u32(4, mgr);
    ctx.set_u32(5, sp);
    ctx.set_u32(6, sp + 4u);
    ctx.set_u32(31, 0x0019d264u);
    dispatch_indirect_call(ctx, 0x001c15c8u);

    int32_t target_x = static_cast<int32_t>(mem->read32(sp));
    int32_t target_y = static_cast<int32_t>(mem->read32(sp + 4u));
    clamp_battle_camera_target(mem, vp, target_x, target_y);

    int32_t done = 0;
    if (vp >= 0x00100000u && vp + 244u <= EeMemory::MAIN_RAM_SIZE) {
        int32_t cur_x   = static_cast<int32_t>(mem->read32(vp + 168u));
        int32_t cur_y   = static_cast<int32_t>(mem->read32(vp + 172u));
        int32_t exact_y = static_cast<int32_t>(mem->read32(vp + 240u));
        if (cur_x == target_x) {
            if (exact_y != 0) {
                done = (cur_y == target_y) ? 1 : 0;
            } else {
                int32_t tol = static_cast<int32_t>(mem->read32(vp + 232u));
                if (target_y >= cur_y - tol && target_y <= cur_y + tol) {
                    ctx.set_u32(4, mgr);
                    ctx.set_s32(5, target_x);
                    ctx.set_s32(6, target_y);
                    ctx.set_u32(31, 0x0019d2e0u);
                    dispatch_indirect_call(ctx, 0x001c1f40u);
                    done = 1;
                }
            }
        }
    }

    ctx.set_u32(29, saved_sp);
    ctx.set_u64(31, saved_ra);
    ctx.set_s32(2, done);
}

} // namespace bfe
