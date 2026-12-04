#pragma once

#include "cpu_context.h"
#include "memory.h"
#include <cstdint>
#include <cmath>
#include <cstdlib>

namespace bfe {

using RecompFunc = void (*)(CpuContext& ctx);

struct FuncEntry {
    uint32_t   addr;
    RecompFunc fn;
    const char* name;
};

// HLE hook registration & fast dispatch
void register_hle_hook(uint32_t addr, RecompFunc fn, const char* name = nullptr);
void clear_hle_hooks();
bool try_invoke_hle(CpuContext& ctx, uint32_t addr);

// Runtime dispatch and traps
void dispatch_indirect_call(CpuContext& ctx, uint32_t target_addr);
void handle_syscall(CpuContext& ctx, uint32_t pc);
void handle_break(CpuContext& ctx, uint32_t pc, uint32_t code);
void handle_unimplemented_op(CpuContext& ctx, uint32_t pc, uint32_t raw_insn, const char* mnemonic);

// Lookup function by guest address (returns nullptr if not found)
RecompFunc lookup_recomp_func(uint32_t addr);
size_t     recomp_func_count();

// Macro emitted by the static recompiler for not-yet-implemented R5900 instructions
#define UNIMPLEMENTED_OP(ctx, pc, raw_insn, mnemonic) \
    ::bfe::handle_unimplemented_op((ctx), (pc), (raw_insn), (mnemonic))

// Restrict-qualified fast guest RAM accessors for recompiled functions.
// Hot path checks Cached RAM [0x00..0x02) with a SINGLE instruction (tst + bne) and zero
// address masking; cold path handles Uncached [0x20..0x22) and Uncached Accelerated [0x30..0x32)
// inline with one check before falling back to *_slow() for MMIO (0x10..) and Scratchpad (0x70..).
// EeMemory allocates >= 64 bytes of tail padding past MAIN_RAM_SIZE so end-of-RAM size checks are unnecessary.
inline uint8_t ee_r8(const uint8_t* __restrict ram, const EeMemory* mem, uint32_t addr) {
    if (__builtin_expect((addr & 0xFE000000u) == 0u, 1)) {
        return ram[addr];
    }
    if ((addr & 0xEE000000u) == 0x20000000u) {
        return ram[addr & 0x01FFFFFFu];
    }
    return mem->read8_slow(addr);
}
inline uint16_t ee_r16(const uint8_t* __restrict ram, const EeMemory* mem, uint32_t addr) {
    if (__builtin_expect((addr & 0xFE000000u) == 0u, 1)) {
        uint16_t v; std::memcpy(&v, ram + addr, sizeof(v)); return v;
    }
    if ((addr & 0xEE000000u) == 0x20000000u) {
        uint16_t v; std::memcpy(&v, ram + (addr & 0x01FFFFFFu), sizeof(v)); return v;
    }
    return mem->read16_slow(addr);
}
inline uint32_t ee_r32(const uint8_t* __restrict ram, const EeMemory* mem, uint32_t addr) {
    if (__builtin_expect((addr & 0xFE000000u) == 0u, 1)) {
        uint32_t v; std::memcpy(&v, ram + addr, sizeof(v)); return v;
    }
    if ((addr & 0xEE000000u) == 0x20000000u) {
        uint32_t v; std::memcpy(&v, ram + (addr & 0x01FFFFFFu), sizeof(v)); return v;
    }
    return mem->read32_slow(addr);
}
inline uint64_t ee_r64(const uint8_t* __restrict ram, const EeMemory* mem, uint32_t addr) {
    if (__builtin_expect((addr & 0xFE000000u) == 0u, 1)) {
        uint64_t v; std::memcpy(&v, ram + addr, sizeof(v)); return v;
    }
    if ((addr & 0xEE000000u) == 0x20000000u) {
        uint64_t v; std::memcpy(&v, ram + (addr & 0x01FFFFFFu), sizeof(v)); return v;
    }
    return mem->read64_slow(addr);
}
inline Gpr128 ee_r128(const uint8_t* __restrict ram, const EeMemory* mem, uint32_t addr) {
    uint32_t aligned = addr & ~0xFu;
    if (__builtin_expect((aligned & 0xFE000000u) == 0u, 1)) {
        Gpr128 v; std::memcpy(&v, ram + aligned, sizeof(v)); return v;
    }
    if ((aligned & 0xEE000000u) == 0x20000000u) {
        Gpr128 v; std::memcpy(&v, ram + (aligned & 0x01FFFFFFu), sizeof(v)); return v;
    }
    return mem->read128_slow(aligned);
}
inline void ee_w8(uint8_t* __restrict ram, EeMemory* mem, uint32_t addr, uint8_t val) {
    if (__builtin_expect((addr & 0xFE000000u) == 0u, 1)) {
        ram[addr] = val; return;
    }
    if ((addr & 0xEE000000u) == 0x20000000u) {
        ram[addr & 0x01FFFFFFu] = val; return;
    }
    mem->write8_slow(addr, val);
}
inline void ee_w16(uint8_t* __restrict ram, EeMemory* mem, uint32_t addr, uint16_t val) {
    if (__builtin_expect((addr & 0xFE000000u) == 0u, 1)) {
        std::memcpy(ram + addr, &val, sizeof(val)); return;
    }
    if ((addr & 0xEE000000u) == 0x20000000u) {
        std::memcpy(ram + (addr & 0x01FFFFFFu), &val, sizeof(val)); return;
    }
    mem->write16_slow(addr, val);
}
inline void ee_w32(uint8_t* __restrict ram, EeMemory* mem, uint32_t addr, uint32_t val) {
    if (__builtin_expect((addr & 0xFE000000u) == 0u, 1)) {
        std::memcpy(ram + addr, &val, sizeof(val)); return;
    }
    if ((addr & 0xEE000000u) == 0x20000000u) {
        std::memcpy(ram + (addr & 0x01FFFFFFu), &val, sizeof(val)); return;
    }
    mem->write32_slow(addr, val);
}
inline void ee_w64(uint8_t* __restrict ram, EeMemory* mem, uint32_t addr, uint64_t val) {
    if (__builtin_expect((addr & 0xFE000000u) == 0u, 1)) {
        std::memcpy(ram + addr, &val, sizeof(val)); return;
    }
    if ((addr & 0xEE000000u) == 0x20000000u) {
        std::memcpy(ram + (addr & 0x01FFFFFFu), &val, sizeof(val)); return;
    }
    mem->write64_slow(addr, val);
}
inline void ee_w128(uint8_t* __restrict ram, EeMemory* mem, uint32_t addr, const Gpr128& val) {
    uint32_t aligned = addr & ~0xFu;
    if (__builtin_expect((aligned & 0xFE000000u) == 0u, 1)) {
        std::memcpy(ram + aligned, &val, sizeof(val)); return;
    }
    if ((aligned & 0xEE000000u) == 0x20000000u) {
        std::memcpy(ram + (aligned & 0x01FFFFFFu), &val, sizeof(val)); return;
    }
    mem->write128_slow(aligned, val);
}

// Branchless direct Main-RAM accessors for guaranteed-RAM base registers ($sp = r29, $gp = r28).
// Eliminates all branches and slow-path calls (so LLVM keeps $sp/$gp live in ARMv7 registers!).
inline uint8_t ee_r8_ram(const uint8_t* __restrict ram, uint32_t addr) {
    return ram[addr & 0x01FFFFFFu];
}
inline uint16_t ee_r16_ram(const uint8_t* __restrict ram, uint32_t addr) {
    uint16_t v; std::memcpy(&v, ram + (addr & 0x01FFFFFFu), sizeof(v)); return v;
}
inline uint32_t ee_r32_ram(const uint8_t* __restrict ram, uint32_t addr) {
    uint32_t v; std::memcpy(&v, ram + (addr & 0x01FFFFFFu), sizeof(v)); return v;
}
inline uint64_t ee_r64_ram(const uint8_t* __restrict ram, uint32_t addr) {
    uint64_t v; std::memcpy(&v, ram + (addr & 0x01FFFFFFu), sizeof(v)); return v;
}
inline Gpr128 ee_r128_ram(const uint8_t* __restrict ram, uint32_t addr) {
    Gpr128 v; std::memcpy(&v, ram + (addr & 0x01FFFFF0u), sizeof(v)); return v;
}
inline void ee_w8_ram(uint8_t* __restrict ram, uint32_t addr, uint8_t val) {
    ram[addr & 0x01FFFFFFu] = val;
}
inline void ee_w16_ram(uint8_t* __restrict ram, uint32_t addr, uint16_t val) {
    std::memcpy(ram + (addr & 0x01FFFFFFu), &val, sizeof(val));
}
inline void ee_w32_ram(uint8_t* __restrict ram, uint32_t addr, uint32_t val) {
    std::memcpy(ram + (addr & 0x01FFFFFFu), &val, sizeof(val));
}
inline void ee_w64_ram(uint8_t* __restrict ram, uint32_t addr, uint64_t val) {
    std::memcpy(ram + (addr & 0x01FFFFFFu), &val, sizeof(val));
}
inline void ee_w128_ram(uint8_t* __restrict ram, uint32_t addr, const Gpr128& val) {
    std::memcpy(ram + (addr & 0x01FFFFF0u), &val, sizeof(val));
}

// Arithmetic helpers matching MIPS R5900 semantics
inline uint32_t bits_from_float(float v) {
    uint32_t u;
    std::memcpy(&u, &v, sizeof(u));
    return u;
}

inline float float_from_bits(uint32_t u) {
    float v;
    std::memcpy(&v, &u, sizeof(v));
    return v;
}

inline void mips_mult(CpuContext& ctx, int32_t a, int32_t b, int rd = 0) {
    int64_t prod = static_cast<int64_t>(a) * static_cast<int64_t>(b);
    int32_t lo32 = static_cast<int32_t>(prod & 0xFFFFFFFFll);
    int32_t hi32 = static_cast<int32_t>((prod >> 32) & 0xFFFFFFFFll);
    ctx.lo.sd[0] = static_cast<int64_t>(lo32);
    ctx.hi.sd[0] = static_cast<int64_t>(hi32);
    if (rd != 0) ctx.set_s32(rd, lo32);
}

inline void mips_multu(CpuContext& ctx, uint32_t a, uint32_t b, int rd = 0) {
    uint64_t prod = static_cast<uint64_t>(a) * static_cast<uint64_t>(b);
    int32_t lo32 = static_cast<int32_t>(static_cast<uint32_t>(prod & 0xFFFFFFFFull));
    int32_t hi32 = static_cast<int32_t>(static_cast<uint32_t>((prod >> 32) & 0xFFFFFFFFull));
    ctx.lo.sd[0] = static_cast<int64_t>(lo32);
    ctx.hi.sd[0] = static_cast<int64_t>(hi32);
    if (rd != 0) ctx.set_s32(rd, lo32);
}

inline void mips_mult1(CpuContext& ctx, int32_t a, int32_t b, int rd = 0) {
    int64_t prod = static_cast<int64_t>(a) * static_cast<int64_t>(b);
    int32_t lo32 = static_cast<int32_t>(prod & 0xFFFFFFFFll);
    int32_t hi32 = static_cast<int32_t>((prod >> 32) & 0xFFFFFFFFll);
    ctx.lo.sd[1] = static_cast<int64_t>(lo32);
    ctx.hi.sd[1] = static_cast<int64_t>(hi32);
    if (rd != 0) ctx.set_s32(rd, lo32);
}

inline void mips_multu1(CpuContext& ctx, uint32_t a, uint32_t b, int rd = 0) {
    uint64_t prod = static_cast<uint64_t>(a) * static_cast<uint64_t>(b);
    int32_t lo32 = static_cast<int32_t>(static_cast<uint32_t>(prod & 0xFFFFFFFFull));
    int32_t hi32 = static_cast<int32_t>(static_cast<uint32_t>((prod >> 32) & 0xFFFFFFFFull));
    ctx.lo.sd[1] = static_cast<int64_t>(lo32);
    ctx.hi.sd[1] = static_cast<int64_t>(hi32);
    if (rd != 0) ctx.set_s32(rd, lo32);
}

inline void mips_div(CpuContext& ctx, int32_t a, int32_t b) {
    if (b == 0) {
        ctx.lo.sd[0] = (a >= 0) ? -1ll : 1ll;
        ctx.hi.sd[0] = static_cast<int64_t>(a);
    } else if (a == INT32_MIN && b == -1) {
        ctx.lo.sd[0] = static_cast<int64_t>(INT32_MIN);
        ctx.hi.sd[0] = 0;
    } else {
        ctx.lo.sd[0] = static_cast<int64_t>(a / b);
        ctx.hi.sd[0] = static_cast<int64_t>(a % b);
    }
}

inline void mips_divu(CpuContext& ctx, uint32_t a, uint32_t b) {
    if (b == 0) {
        ctx.lo.sd[0] = -1ll;
        ctx.hi.sd[0] = static_cast<int64_t>(static_cast<int32_t>(a));
    } else {
        ctx.lo.sd[0] = static_cast<int64_t>(static_cast<int32_t>(a / b));
        ctx.hi.sd[0] = static_cast<int64_t>(static_cast<int32_t>(a % b));
    }
}

inline void mips_div1(CpuContext& ctx, int32_t a, int32_t b) {
    if (b == 0) {
        ctx.lo.sd[1] = (a >= 0) ? -1ll : 1ll;
        ctx.hi.sd[1] = static_cast<int64_t>(a);
    } else if (a == INT32_MIN && b == -1) {
        ctx.lo.sd[1] = static_cast<int64_t>(INT32_MIN);
        ctx.hi.sd[1] = 0;
    } else {
        ctx.lo.sd[1] = static_cast<int64_t>(a / b);
        ctx.hi.sd[1] = static_cast<int64_t>(a % b);
    }
}

inline void mips_divu1(CpuContext& ctx, uint32_t a, uint32_t b) {
    if (b == 0) {
        ctx.lo.sd[1] = -1ll;
        ctx.hi.sd[1] = static_cast<int64_t>(static_cast<int32_t>(a));
    } else {
        ctx.lo.sd[1] = static_cast<int64_t>(static_cast<int32_t>(a / b));
        ctx.hi.sd[1] = static_cast<int64_t>(static_cast<int32_t>(a % b));
    }
}

// VU0 (COP2) macro-mode executor covering all encodings used by H3D / libvu0
inline void vu0_exec(CpuContext& ctx, uint32_t w) {
    uint32_t rs = (w >> 21) & 0x1Fu;
    uint32_t rt = (w >> 16) & 0x1Fu;
    uint32_t rd = (w >> 11) & 0x1Fu;
    uint32_t sa = (w >> 6) & 0x1Fu;
    uint32_t fn = w & 0x3Fu;

    auto lane = [](const Vec4f& v, int i) -> float {
        return (i == 0) ? v.x : (i == 1) ? v.y : (i == 2) ? v.z : v.w;
    };
    auto set_lane = [](Vec4f& v, int i, float val) {
        if (i == 0) v.x = val; else if (i == 1) v.y = val; else if (i == 2) v.z = val; else v.w = val;
    };

    if (rs == 0x01) { // QMFC2 rt, fs(rd)
        if (rt != 0) {
            ctx.r[rt].w[0] = bits_from_float(ctx.vf[rd].x);
            ctx.r[rt].w[1] = bits_from_float(ctx.vf[rd].y);
            ctx.r[rt].w[2] = bits_from_float(ctx.vf[rd].z);
            ctx.r[rt].w[3] = bits_from_float(ctx.vf[rd].w);
        }
        return;
    }
    if (rs == 0x05) { // QMTC2 rt, fs(rd)
        if (rd != 0) {
            ctx.vf[rd].x = float_from_bits(ctx.r[rt].w[0]);
            ctx.vf[rd].y = float_from_bits(ctx.r[rt].w[1]);
            ctx.vf[rd].z = float_from_bits(ctx.r[rt].w[2]);
            ctx.vf[rd].w = float_from_bits(ctx.r[rt].w[3]);
        }
        return;
    }
    if (rs == 0x02) { // CFC2 rt, vi(rd)
        if (rd < 16) ctx.set_u32(rt, ctx.vi[rd]);
        else if (rd == 21) ctx.set_u32(rt, bits_from_float(ctx.vu0_i));
        else if (rd == 22) ctx.set_u32(rt, bits_from_float(ctx.vu0_q));
        else ctx.set_u32(rt, 0u);
        return;
    }
    if (rs == 0x06) { // CTC2 rt, vi(rd)
        if (rd > 0 && rd < 16) ctx.vi[rd] = static_cast<uint16_t>(ctx.u32(rt));
        else if (rd == 21) ctx.vu0_i = float_from_bits(ctx.u32(rt));
        else if (rd == 22) ctx.vu0_q = float_from_bits(ctx.u32(rt));
        return;
    }
    if ((rs & 0x10u) == 0) return;

    uint32_t dest = (w >> 21) & 0xFu; // bit3=x, bit2=y, bit1=z, bit0=w
    auto mask_en = [&](int i) { return (dest & (8u >> i)) != 0; };
    Vec4f fs = ctx.vf[rd];
    Vec4f ft = ctx.vf[rt];
    uint32_t fd = sa;

    auto write_fd = [&](const Vec4f& res) {
        if (fd == 0) return;
        for (int i = 0; i < 4; ++i) if (mask_en(i)) set_lane(ctx.vf[fd], i, lane(res, i));
    };
    auto write_acc = [&](const Vec4f& res) {
        for (int i = 0; i < 4; ++i) if (mask_en(i)) set_lane(ctx.vu0_acc, i, lane(res, i));
    };

    if (fn < 0x3Cu) {
        Vec4f out{};
        if (fn <= 0x03) { // VADDx/y/z/w
            float b = lane(ft, static_cast<int>(fn & 3));
            for (int i = 0; i < 4; ++i) set_lane(out, i, lane(fs, i) + b);
            write_fd(out);
        } else if (fn <= 0x07) { // VSUBx/y/z/w
            float b = lane(ft, static_cast<int>(fn & 3));
            for (int i = 0; i < 4; ++i) set_lane(out, i, lane(fs, i) - b);
            write_fd(out);
        } else if (fn <= 0x0B) { // VMADDx/y/z/w
            float b = lane(ft, static_cast<int>(fn & 3));
            for (int i = 0; i < 4; ++i) set_lane(out, i, lane(ctx.vu0_acc, i) + lane(fs, i) * b);
            write_fd(out);
        } else if (fn <= 0x0F) { // VMSUBx/y/z/w
            float b = lane(ft, static_cast<int>(fn & 3));
            for (int i = 0; i < 4; ++i) set_lane(out, i, lane(ctx.vu0_acc, i) - lane(fs, i) * b);
            write_fd(out);
        } else if (fn <= 0x13) { // VMAXx/y/z/w
            float b = lane(ft, static_cast<int>(fn & 3));
            for (int i = 0; i < 4; ++i) set_lane(out, i, std::fmax(lane(fs, i), b));
            write_fd(out);
        } else if (fn <= 0x17) { // VMINIx/y/z/w
            float b = lane(ft, static_cast<int>(fn & 3));
            for (int i = 0; i < 4; ++i) set_lane(out, i, std::fmin(lane(fs, i), b));
            write_fd(out);
        } else if (fn <= 0x1B) { // VMULx/y/z/w
            float b = lane(ft, static_cast<int>(fn & 3));
            for (int i = 0; i < 4; ++i) set_lane(out, i, lane(fs, i) * b);
            write_fd(out);
        } else if (fn == 0x1C) { // VMULq
            for (int i = 0; i < 4; ++i) set_lane(out, i, lane(fs, i) * ctx.vu0_q);
            write_fd(out);
        } else if (fn == 0x20) { // VADDq
            for (int i = 0; i < 4; ++i) set_lane(out, i, lane(fs, i) + ctx.vu0_q);
            write_fd(out);
        } else if (fn == 0x28) { // VADD
            for (int i = 0; i < 4; ++i) set_lane(out, i, lane(fs, i) + lane(ft, i));
            write_fd(out);
        } else if (fn == 0x2A) { // VMUL
            for (int i = 0; i < 4; ++i) set_lane(out, i, lane(fs, i) * lane(ft, i));
            write_fd(out);
        } else if (fn == 0x2C) { // VSUB
            for (int i = 0; i < 4; ++i) set_lane(out, i, lane(fs, i) - lane(ft, i));
            write_fd(out);
        } else if (fn == 0x2E) { // VOPMSUB
            out.x = ctx.vu0_acc.x - fs.y * ft.z;
            out.y = ctx.vu0_acc.y - fs.z * ft.x;
            out.z = ctx.vu0_acc.z - fs.x * ft.y;
            out.w = ctx.vf[fd].w;
            if (fd != 0) ctx.vf[fd] = out;
        }
        return;
    }

    // Special2 (fn = 0x3C..0x3F, sa selects operation)
    uint32_t bc = fn & 3u;
    Vec4f out{};
    if (sa == 0x02) { // VMADDAx/y/z/w
        float b = lane(ft, static_cast<int>(bc));
        for (int i = 0; i < 4; ++i) set_lane(out, i, lane(ctx.vu0_acc, i) + lane(fs, i) * b);
        write_acc(out);
    } else if (sa == 0x06) { // VMULAx/y/z/w
        float b = lane(ft, static_cast<int>(bc));
        for (int i = 0; i < 4; ++i) set_lane(out, i, lane(fs, i) * b);
        write_acc(out);
    } else if (sa == 0x04) { // VITOF0 (bc=0), VITOF4 (bc=1)
        float scale = (bc == 1) ? (1.0f / 16.0f) : 1.0f;
        if (rt != 0) {
            for (int i = 0; i < 4; ++i) {
                if (mask_en(i)) {
                    int32_t iv = static_cast<int32_t>(bits_from_float(lane(fs, i)));
                    set_lane(ctx.vf[rt], i, static_cast<float>(iv) * scale);
                }
            }
        }
    } else if (sa == 0x05) { // VFTOI0 (bc=0), VFTOI4 (bc=1)
        float scale = (bc == 1) ? 16.0f : 1.0f;
        if (rt != 0) {
            for (int i = 0; i < 4; ++i) {
                if (mask_en(i)) {
                    int32_t iv = static_cast<int32_t>(lane(fs, i) * scale);
                    set_lane(ctx.vf[rt], i, float_from_bits(static_cast<uint32_t>(iv)));
                }
            }
        }
    } else if (sa == 0x0C && bc == 0) { // VMOVE ft, fs
        if (rt != 0) for (int i = 0; i < 4; ++i) if (mask_en(i)) set_lane(ctx.vf[rt], i, lane(fs, i));
    } else if (sa == 0x0C && bc == 1) { // VMR32 ft, fs
        if (rt != 0) {
            Vec4f r{fs.y, fs.z, fs.w, fs.x};
            for (int i = 0; i < 4; ++i) if (mask_en(i)) set_lane(ctx.vf[rt], i, lane(r, i));
        }
    } else if (sa == 0x0E) { // VDIV / VSQRT / VRSQRT / VWAITQ
        int fsf = static_cast<int>((w >> 21) & 3u);
        int ftf = static_cast<int>((w >> 23) & 3u);
        if (bc == 0) { // VDIV
            float denom = lane(ft, ftf);
            ctx.vu0_q = (denom != 0.0f) ? (lane(fs, fsf) / denom) : 0.0f;
        } else if (bc == 1) { // VSQRT
            ctx.vu0_q = std::sqrt(std::fabs(lane(ft, ftf)));
        } else if (bc == 2) { // VRSQRT
            float d = std::sqrt(std::fabs(lane(ft, ftf)));
            ctx.vu0_q = (d != 0.0f) ? (lane(fs, fsf) / d) : 0.0f;
        }
    }
    // VNOP (sa=0x0B, bc=3) and VWAITQ are no-ops
}

} // namespace bfe
