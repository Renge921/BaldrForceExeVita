#pragma once

#include <cstdint>
#include <cstring>

namespace bfe {

class EeMemory;

// PS2 Emotion Engine (MIPS R5900) 128-bit General Purpose Register
union alignas(16) Gpr128 {
    uint8_t  b[16];
    int8_t   sb[16];
    uint16_t h[8];
    int16_t  sh[8];
    uint32_t w[4];
    int32_t  sw[4];
    uint64_t d[2];
    int64_t  sd[2];
};

static_assert(sizeof(Gpr128) == 16, "Gpr128 must be 16 bytes");

union Fpr32 {
    float    f;
    uint32_t u;
    int32_t  s;
};

struct alignas(16) Vec4f {
    float x;
    float y;
    float z;
    float w;
};

struct CpuContext {
    // 32 x 128-bit GPRs (r[0] is hardwired to 0)
    Gpr128 r[32]{};

    // 128-bit HI/LO registers: d[0] = HI/LO, d[1] = HI1/LO1
    Gpr128 hi{};
    Gpr128 lo{};

    // Shift Amount register (used by QFSRV)
    uint32_t sa = 0;

    // Program Counter & COP0 minimal state
    uint32_t pc = 0;
    uint32_t cop0_status = 0x00010001u; // EIE | IE
    uint32_t cop0_count = 0;

    // COP1 (FPU) single-precision registers, accumulator, control/status
    Fpr32    f[32]{};
    Fpr32    f_acc{};
    uint32_t fcr0 = 0x00002E00; // R5900 FPU Imp/Rev
    uint32_t fcr31 = 0;         // Bit 23 = Condition flag (C)

    // COP2 (VU0 Macro Mode) minimal register file
    Vec4f    vf[32]{};
    uint16_t vi[16]{};
    Vec4f    vu0_acc{};
    float    vu0_q = 1.0f;
    float    vu0_p = 0.0f;
    float    vu0_i = 0.0f;

    // Pointer to EE memory subsystem
    EeMemory* mem = nullptr;

    // Execution control flags
    bool halted = false;

    void reset();

    // --- GPR access helpers ---
    inline uint32_t u32(int reg) const { return (reg == 0) ? 0u : r[reg].w[0]; }
    inline int32_t  s32(int reg) const { return (reg == 0) ? 0 : r[reg].sw[0]; }
    inline uint64_t u64(int reg) const { return (reg == 0) ? 0ull : r[reg].d[0]; }
    inline int64_t  s64(int reg) const { return (reg == 0) ? 0ll : r[reg].sd[0]; }

    // Standard MIPS 32-bit write: sign-extends 32-bit result into lower 64 bits
    inline void set_s32(int reg, int32_t val) {
        if (reg != 0) {
            r[reg].sd[0] = static_cast<int64_t>(val);
        }
    }
    inline void set_u32(int reg, uint32_t val) {
        if (reg != 0) {
            r[reg].sd[0] = static_cast<int64_t>(static_cast<int32_t>(val));
        }
    }

    // 64-bit write (preserves upper 64 bits on R5900)
    inline void set_u64(int reg, uint64_t val) {
        if (reg != 0) {
            r[reg].d[0] = val;
        }
    }
    inline void set_s64(int reg, int64_t val) {
        if (reg != 0) {
            r[reg].sd[0] = val;
        }
    }

    // Full 128-bit quadword write
    inline void set_q(int reg, const Gpr128& val) {
        if (reg != 0) {
            r[reg] = val;
        }
    }

    // FPU condition flag (FCR31 bit 23)
    inline bool fpu_cond() const { return (fcr31 & (1u << 23)) != 0; }
    inline void set_fpu_cond(bool c) {
        if (c) fcr31 |= (1u << 23);
        else   fcr31 &= ~(1u << 23);
    }
};

} // namespace bfe
