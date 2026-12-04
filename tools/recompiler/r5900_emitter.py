"""MIPS III / R5900 static recompiler instruction decoder and C++ code emitter."""

from dataclasses import dataclass
from pathlib import Path
import re
from typing import Dict, List, Optional, Set, Tuple


_HLE_HOOK_ADDRS: Optional[Set[int]] = None


def _get_hle_hook_addrs() -> Set[int]:
    """Scan runtime HLE sources once to emit try_invoke_hle() ONLY for actually hooked functions."""
    global _HLE_HOOK_ADDRS
    if _HLE_HOOK_ADDRS is not None:
        return _HLE_HOOK_ADDRS
    addrs: Set[int] = set()
    root = Path(__file__).resolve().parents[2]
    for rel in ("runtime/src/hle_ps2sdk.cpp", "runtime/src/hle_mc.cpp"):
        p = root / rel
        if p.exists():
            txt = p.read_text(encoding="utf-8", errors="ignore")
            for m in re.finditer(r"register_hle_hook\(\s*(0x[0-9a-fA-F]+)u?", txt):
                addrs.add(int(m.group(1), 16))
    _HLE_HOOK_ADDRS = addrs
    return addrs


def _s16(imm: int) -> int:
    return imm - 0x10000 if (imm & 0x8000) else imm


def _fmt_hex(v: int) -> str:
    return f"0x{v & 0xFFFFFFFF:08x}u"


@dataclass
class BranchInfo:
    kind: str  # "cond", "cond_likely", "j", "jal", "jr", "jalr"
    cond_expr: str = ""
    target: Optional[int] = None
    rs: int = 0
    rd: int = 0
    link: bool = False


def decode_branch(pc: int, w: int) -> Optional[BranchInfo]:
    op = (w >> 26) & 0x3F
    rs = (w >> 21) & 0x1F
    rt = (w >> 16) & 0x1F
    rd = (w >> 11) & 0x1F
    fn = w & 0x3F
    imm = _s16(w & 0xFFFF)
    rel_target = (pc + 4 + (imm << 2)) & 0xFFFFFFFF

    if op == 0x00:
        if fn == 0x08:
            return BranchInfo(kind="jr", rs=rs)
        if fn == 0x09:
            return BranchInfo(kind="jalr", rs=rs, rd=rd, link=True)
        return None
    if op == 0x02:  # J
        tgt = (pc & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
        return BranchInfo(kind="j", target=tgt)
    if op == 0x03:  # JAL
        tgt = (pc & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
        return BranchInfo(kind="jal", target=tgt, link=True)
    if op == 0x04:  # BEQ
        return BranchInfo(kind="cond", cond_expr=f"(ctx.u64({rs}) == ctx.u64({rt}))", target=rel_target)
    if op == 0x05:  # BNE
        return BranchInfo(kind="cond", cond_expr=f"(ctx.u64({rs}) != ctx.u64({rt}))", target=rel_target)
    if op == 0x06:  # BLEZ
        return BranchInfo(kind="cond", cond_expr=f"(ctx.s64({rs}) <= 0)", target=rel_target)
    if op == 0x07:  # BGTZ
        return BranchInfo(kind="cond", cond_expr=f"(ctx.s64({rs}) > 0)", target=rel_target)
    if op == 0x14:  # BEQL
        return BranchInfo(kind="cond_likely", cond_expr=f"(ctx.u64({rs}) == ctx.u64({rt}))", target=rel_target)
    if op == 0x15:  # BNEL
        return BranchInfo(kind="cond_likely", cond_expr=f"(ctx.u64({rs}) != ctx.u64({rt}))", target=rel_target)
    if op == 0x16:  # BLEZL
        return BranchInfo(kind="cond_likely", cond_expr=f"(ctx.s64({rs}) <= 0)", target=rel_target)
    if op == 0x17:  # BGTZL
        return BranchInfo(kind="cond_likely", cond_expr=f"(ctx.s64({rs}) > 0)", target=rel_target)
    if op == 0x01:  # REGIMM
        if rt == 0x00:  # BLTZ
            return BranchInfo(kind="cond", cond_expr=f"(ctx.s64({rs}) < 0)", target=rel_target)
        if rt == 0x01:  # BGEZ
            return BranchInfo(kind="cond", cond_expr=f"(ctx.s64({rs}) >= 0)", target=rel_target)
        if rt == 0x02:  # BLTZL
            return BranchInfo(kind="cond_likely", cond_expr=f"(ctx.s64({rs}) < 0)", target=rel_target)
        if rt == 0x03:  # BGEZL
            return BranchInfo(kind="cond_likely", cond_expr=f"(ctx.s64({rs}) >= 0)", target=rel_target)
        if rt == 0x10:  # BLTZAL
            return BranchInfo(kind="cond", cond_expr=f"(ctx.s64({rs}) < 0)", target=rel_target, link=True)
        if rt == 0x11:  # BGEZAL
            return BranchInfo(kind="cond", cond_expr=f"(ctx.s64({rs}) >= 0)", target=rel_target, link=True)
        if rt == 0x12:  # BLTZALL
            return BranchInfo(kind="cond_likely", cond_expr=f"(ctx.s64({rs}) < 0)", target=rel_target, link=True)
        if rt == 0x13:  # BGEZALL
            return BranchInfo(kind="cond_likely", cond_expr=f"(ctx.s64({rs}) >= 0)", target=rel_target, link=True)
        return None
    if op == 0x10 and rs == 0x08:  # COP0 BC0 (CPCOND0: DMA/hardware always ready in HLE)
        if rt == 0x00:  # BC0F
            return BranchInfo(kind="cond", cond_expr="(false)", target=rel_target)
        if rt == 0x01:  # BC0T
            return BranchInfo(kind="cond", cond_expr="(true)", target=rel_target)
        if rt == 0x02:  # BC0FL
            return BranchInfo(kind="cond_likely", cond_expr="(false)", target=rel_target)
        if rt == 0x03:  # BC0TL
            return BranchInfo(kind="cond_likely", cond_expr="(true)", target=rel_target)
    if op == 0x11 and rs == 0x08:  # COP1 BC1
        if rt == 0x00:  # BC1F
            return BranchInfo(kind="cond", cond_expr="(!ctx.fpu_cond())", target=rel_target)
        if rt == 0x01:  # BC1T
            return BranchInfo(kind="cond", cond_expr="(ctx.fpu_cond())", target=rel_target)
        if rt == 0x02:  # BC1FL
            return BranchInfo(kind="cond_likely", cond_expr="(!ctx.fpu_cond())", target=rel_target)
        if rt == 0x03:  # BC1TL
            return BranchInfo(kind="cond_likely", cond_expr="(ctx.fpu_cond())", target=rel_target)
    return None


def emit_non_branch(pc: int, w: int, stats: Dict[str, int]) -> str:
    """Emit a single C++ statement for a non-branch MIPS III / R5900 instruction."""
    if w == 0:
        stats["implemented"] += 1
        return "/* nop */"

    op = (w >> 26) & 0x3F
    rs = (w >> 21) & 0x1F
    rt = (w >> 16) & 0x1F
    rd = (w >> 11) & 0x1F
    sa = (w >> 6) & 0x1F
    fn = w & 0x3F
    uimm = w & 0xFFFF
    simm = _s16(uimm)

    def ok(stmt: str) -> str:
        stats["implemented"] += 1
        return stmt

    def unimpl(name: str) -> str:
        stats["unimplemented"] += 1
        return f'UNIMPLEMENTED_OP(ctx, {_fmt_hex(pc)}, {_fmt_hex(w)}, "{name}");'

    if op == 0x00:  # SPECIAL
        if fn == 0x00:  # SLL
            return ok(f"ctx.set_u32({rd}, ctx.u32({rt}) << {sa});")
        if fn == 0x02:  # SRL
            return ok(f"ctx.set_u32({rd}, ctx.u32({rt}) >> {sa});")
        if fn == 0x03:  # SRA
            return ok(f"ctx.set_s32({rd}, ctx.s32({rt}) >> {sa});")
        if fn == 0x04:  # SLLV
            return ok(f"ctx.set_u32({rd}, ctx.u32({rt}) << (ctx.u32({rs}) & 31u));")
        if fn == 0x06:  # SRLV
            return ok(f"ctx.set_u32({rd}, ctx.u32({rt}) >> (ctx.u32({rs}) & 31u));")
        if fn == 0x07:  # SRAV
            return ok(f"ctx.set_s32({rd}, ctx.s32({rt}) >> (ctx.u32({rs}) & 31u));")
        if fn == 0x0A:  # MOVZ
            return ok(f"if (ctx.u64({rt}) == 0) ctx.set_u64({rd}, ctx.u64({rs}));")
        if fn == 0x0B:  # MOVN
            return ok(f"if (ctx.u64({rt}) != 0) ctx.set_u64({rd}, ctx.u64({rs}));")
        if fn == 0x0C:  # SYSCALL
            return ok(f"bfe::handle_syscall(ctx, {_fmt_hex(pc)});")
        if fn == 0x0D:  # BREAK
            code = (w >> 6) & 0xFFFFF
            return ok(f"bfe::handle_break(ctx, {_fmt_hex(pc)}, 0x{code:05x}u);")
        if fn == 0x0F:  # SYNC
            return ok("/* sync */")
        if fn == 0x10:  # MFHI
            return ok(f"ctx.set_u64({rd}, ctx.hi.d[0]);")
        if fn == 0x11:  # MTHI
            return ok(f"ctx.hi.d[0] = ctx.u64({rs});")
        if fn == 0x12:  # MFLO
            return ok(f"ctx.set_u64({rd}, ctx.lo.d[0]);")
        if fn == 0x13:  # MTLO
            return ok(f"ctx.lo.d[0] = ctx.u64({rs});")
        if fn == 0x14:  # DSLLV
            return ok(f"ctx.set_u64({rd}, ctx.u64({rt}) << (ctx.u32({rs}) & 63u));")
        if fn == 0x16:  # DSRLV
            return ok(f"ctx.set_u64({rd}, ctx.u64({rt}) >> (ctx.u32({rs}) & 63u));")
        if fn == 0x17:  # DSRAV
            return ok(f"ctx.set_s64({rd}, ctx.s64({rt}) >> (ctx.u32({rs}) & 63u));")
        if fn == 0x18:  # MULT (R5900 3-operand form writes rd too)
            return ok(f"bfe::mips_mult(ctx, ctx.s32({rs}), ctx.s32({rt}), {rd});")
        if fn == 0x19:  # MULTU
            return ok(f"bfe::mips_multu(ctx, ctx.u32({rs}), ctx.u32({rt}), {rd});")
        if fn == 0x1A:  # DIV
            return ok(f"bfe::mips_div(ctx, ctx.s32({rs}), ctx.s32({rt}));")
        if fn == 0x1B:  # DIVU
            return ok(f"bfe::mips_divu(ctx, ctx.u32({rs}), ctx.u32({rt}));")
        if fn in (0x20, 0x21):  # ADD / ADDU
            return ok(f"ctx.set_u32({rd}, ctx.u32({rs}) + ctx.u32({rt}));")
        if fn in (0x22, 0x23):  # SUB / SUBU
            return ok(f"ctx.set_u32({rd}, ctx.u32({rs}) - ctx.u32({rt}));")
        if fn == 0x24:  # AND
            return ok(f"ctx.set_u64({rd}, ctx.u64({rs}) & ctx.u64({rt}));")
        if fn == 0x25:  # OR
            return ok(f"ctx.set_u64({rd}, ctx.u64({rs}) | ctx.u64({rt}));")
        if fn == 0x26:  # XOR
            return ok(f"ctx.set_u64({rd}, ctx.u64({rs}) ^ ctx.u64({rt}));")
        if fn == 0x27:  # NOR
            return ok(f"ctx.set_u64({rd}, ~(ctx.u64({rs}) | ctx.u64({rt})));")
        if fn == 0x28:  # MFSA
            return ok(f"ctx.set_u64({rd}, ctx.sa);")
        if fn == 0x29:  # MTSA
            return ok(f"ctx.sa = ctx.u32({rs}) & 0x7Fu;")
        if fn == 0x2A:  # SLT
            return ok(f"ctx.set_u64({rd}, (ctx.s64({rs}) < ctx.s64({rt})) ? 1ull : 0ull);")
        if fn == 0x2B:  # SLTU
            return ok(f"ctx.set_u64({rd}, (ctx.u64({rs}) < ctx.u64({rt})) ? 1ull : 0ull);")
        if fn in (0x2C, 0x2D):  # DADD / DADDU
            return ok(f"ctx.set_u64({rd}, ctx.u64({rs}) + ctx.u64({rt}));")
        if fn in (0x2E, 0x2F):  # DSUB / DSUBU
            return ok(f"ctx.set_u64({rd}, ctx.u64({rs}) - ctx.u64({rt}));")
        if fn == 0x38:  # DSLL
            return ok(f"ctx.set_u64({rd}, ctx.u64({rt}) << {sa});")
        if fn == 0x3A:  # DSRL
            return ok(f"ctx.set_u64({rd}, ctx.u64({rt}) >> {sa});")
        if fn == 0x3B:  # DSRA
            return ok(f"ctx.set_s64({rd}, ctx.s64({rt}) >> {sa});")
        if fn == 0x3C:  # DSLL32
            return ok(f"ctx.set_u64({rd}, ctx.u64({rt}) << {sa + 32});")
        if fn == 0x3E:  # DSRL32
            return ok(f"ctx.set_u64({rd}, ctx.u64({rt}) >> {sa + 32});")
        if fn == 0x3F:  # DSRA32
            return ok(f"ctx.set_s64({rd}, ctx.s64({rt}) >> {sa + 32});")
        return unimpl(f"SPECIAL_0x{fn:02x}")

    if op == 0x01:  # REGIMM non-branch (MTSAB / MTSAH)
        if rt == 0x18:  # MTSAB
            return ok(f"ctx.sa = ((ctx.u32({rs}) ^ {uimm}u) & 0xFu) << 3;")
        if rt == 0x19:  # MTSAH
            return ok(f"ctx.sa = ((ctx.u32({rs}) ^ {uimm}u) & 0x7u) << 4;")
        return unimpl(f"REGIMM_0x{rt:02x}")

    # Immediate ALU
    if op in (0x08, 0x09):  # ADDI / ADDIU
        return ok(f"ctx.set_u32({rt}, ctx.u32({rs}) + static_cast<uint32_t>({simm}));")
    if op == 0x0A:  # SLTI
        return ok(f"ctx.set_u64({rt}, (ctx.s64({rs}) < {simm}ll) ? 1ull : 0ull);")
    if op == 0x0B:  # SLTIU
        return ok(f"ctx.set_u64({rt}, (ctx.u64({rs}) < static_cast<uint64_t>(static_cast<int64_t>({simm}))) ? 1ull : 0ull);")
    if op == 0x0C:  # ANDI
        return ok(f"ctx.set_u64({rt}, ctx.u64({rs}) & 0x{uimm:04x}ull);")
    if op == 0x0D:  # ORI
        return ok(f"ctx.set_u64({rt}, ctx.u64({rs}) | 0x{uimm:04x}ull);")
    if op == 0x0E:  # XORI
        return ok(f"ctx.set_u64({rt}, ctx.u64({rs}) ^ 0x{uimm:04x}ull);")
    if op == 0x0F:  # LUI
        return ok(f"ctx.set_u32({rt}, 0x{(uimm << 16):08x}u);")
    if op in (0x18, 0x19):  # DADDI / DADDIU
        return ok(f"ctx.set_u64({rt}, ctx.u64({rs}) + static_cast<uint64_t>(static_cast<int64_t>({simm})));")

    # Loads & Stores (use branchless *_ram for $sp/$gp, and single-branch ee_r*/ee_w* otherwise)
    ea = f"ctx.u32({rs})" if simm == 0 else f"(ctx.u32({rs}) + static_cast<uint32_t>({simm}))"
    is_ram_base = (rs in (28, 29))
    def rcall(bits: str) -> str:
        if is_ram_base:
            return f"bfe::ee_r{bits}_ram(_ram, {ea})"
        return f"bfe::ee_r{bits}(_ram, _mem, {ea})"
    def wcall(bits: str, val_expr: str) -> str:
        if is_ram_base:
            return f"bfe::ee_w{bits}_ram(_ram, {ea}, {val_expr});"
        return f"bfe::ee_w{bits}(_ram, _mem, {ea}, {val_expr});"

    if op == 0x1A:  # LDL
        return ok(f"ctx.set_u64({rt}, _mem->ldl({ea}, ctx.u64({rt})));")
    if op == 0x1B:  # LDR
        return ok(f"ctx.set_u64({rt}, _mem->ldr({ea}, ctx.u64({rt})));")
    if op == 0x1E:  # LQ (128-bit load)
        return ok(f"ctx.set_q({rt}, {rcall('128')});")
    if op == 0x1F:  # SQ (128-bit store)
        return ok(wcall('128', f"ctx.r[{rt}]"))
    if op == 0x20:  # LB
        return ok(f"ctx.set_s32({rt}, static_cast<int8_t>({rcall('8')}));")
    if op == 0x21:  # LH
        return ok(f"ctx.set_s32({rt}, static_cast<int16_t>({rcall('16')}));")
    if op == 0x22:  # LWL
        return ok(f"ctx.set_u32({rt}, _mem->lwl({ea}, ctx.u32({rt})));")
    if op == 0x23:  # LW
        return ok(f"ctx.set_u32({rt}, {rcall('32')});")
    if op == 0x24:  # LBU
        return ok(f"ctx.set_u64({rt}, {rcall('8')});")
    if op == 0x25:  # LHU
        return ok(f"ctx.set_u64({rt}, {rcall('16')});")
    if op == 0x26:  # LWR
        return ok(f"ctx.set_u32({rt}, _mem->lwr({ea}, ctx.u32({rt})));")
    if op == 0x27:  # LWU
        return ok(f"ctx.set_u64({rt}, {rcall('32')});")
    if op == 0x28:  # SB
        return ok(wcall('8', f"static_cast<uint8_t>(ctx.u32({rt}))"))
    if op == 0x29:  # SH
        return ok(wcall('16', f"static_cast<uint16_t>(ctx.u32({rt}))"))
    if op == 0x2A:  # SWL
        return ok(f"_mem->swl({ea}, ctx.u32({rt}));")
    if op == 0x2B:  # SW
        return ok(wcall('32', f"ctx.u32({rt})"))
    if op == 0x2C:  # SDL
        return ok(f"_mem->sdl({ea}, ctx.u64({rt}));")
    if op == 0x2D:  # SDR
        return ok(f"_mem->sdr({ea}, ctx.u64({rt}));")
    if op == 0x2E:  # SWR
        return ok(f"_mem->swr({ea}, ctx.u32({rt}));")
    if op == 0x2F:  # CACHE
        return ok("/* cache */")
    if op == 0x31:  # LWC1
        return ok(f"ctx.f[{rt}].u = {rcall('32')};")
    if op == 0x33:  # PREF
        return ok("/* pref */")
    if op == 0x37:  # LD
        return ok(f"ctx.set_u64({rt}, {rcall('64')});")
    if op == 0x39:  # SWC1
        return ok(wcall('32', f"ctx.f[{rt}].u"))
    if op == 0x3F:  # SD
        return ok(wcall('64', f"ctx.u64({rt})"))

    # COP0 (EI / DI / MFC0 / MTC0)
    if op == 0x10:
        if w == 0x42000038:  # EI
            return ok("ctx.cop0_status |= 0x00010000u;")
        if w == 0x42000039:  # DI
            return ok("ctx.cop0_status &= ~0x00010000u;")
        if rs == 0x00:  # MFC0
            if rd == 12:
                return ok(f"ctx.set_u32({rt}, ctx.cop0_status);")
            if rd == 9:
                return ok(f"ctx.cop0_count += 100u; ctx.set_u32({rt}, ctx.cop0_count);")
            return ok(f"ctx.set_u32({rt}, 0u);")
        if rs == 0x04:  # MTC0
            if rd == 12:
                return ok(f"ctx.cop0_status = ctx.u32({rt});")
            if rd == 9:
                return ok(f"ctx.cop0_count = ctx.u32({rt});")
            return ok("/* mtc0 */")
        return unimpl(f"COP0_0x{rs:02x}")

    # COP1 (FPU single precision)
    if op == 0x11:
        fs = rd
        ft = rt
        fd = sa
        if rs == 0x00:  # MFC1
            return ok(f"ctx.set_u32({rt}, ctx.f[{fs}].u);")
        if rs == 0x02:  # CFC1
            if fs == 0:
                return ok(f"ctx.set_u32({rt}, ctx.fcr0);")
            return ok(f"ctx.set_u32({rt}, ctx.fcr31);")
        if rs == 0x04:  # MTC1
            return ok(f"ctx.f[{fs}].u = ctx.u32({rt});")
        if rs == 0x06:  # CTC1
            return ok(f"if ({fs} == 31) ctx.fcr31 = ctx.u32({rt});")
        if rs == 0x10:  # S format
            if fn == 0x00:  # ADD.S
                return ok(f"ctx.f[{fd}].f = ctx.f[{fs}].f + ctx.f[{ft}].f;")
            if fn == 0x01:  # SUB.S
                return ok(f"ctx.f[{fd}].f = ctx.f[{fs}].f - ctx.f[{ft}].f;")
            if fn == 0x02:  # MUL.S
                return ok(f"ctx.f[{fd}].f = ctx.f[{fs}].f * ctx.f[{ft}].f;")
            if fn == 0x03:  # DIV.S
                return ok(f"ctx.f[{fd}].f = ctx.f[{fs}].f / ctx.f[{ft}].f;")
            if fn == 0x04:  # SQRT.S
                return ok(f"ctx.f[{fd}].f = std::sqrt(std::fabs(ctx.f[{ft}].f));")
            if fn == 0x05:  # ABS.S
                return ok(f"ctx.f[{fd}].f = std::fabs(ctx.f[{fs}].f);")
            if fn == 0x06:  # MOV.S
                return ok(f"ctx.f[{fd}].u = ctx.f[{fs}].u;")
            if fn == 0x07:  # NEG.S
                return ok(f"ctx.f[{fd}].f = -ctx.f[{fs}].f;")
            if fn == 0x16:  # RSQRT.S
                return ok(f"ctx.f[{fd}].f = ctx.f[{fs}].f / std::sqrt(std::fabs(ctx.f[{ft}].f));")
            if fn == 0x18:  # ADDA.S
                return ok(f"ctx.f_acc.f = ctx.f[{fs}].f + ctx.f[{ft}].f;")
            if fn == 0x19:  # SUBA.S
                return ok(f"ctx.f_acc.f = ctx.f[{fs}].f - ctx.f[{ft}].f;")
            if fn == 0x1A:  # MULA.S
                return ok(f"ctx.f_acc.f = ctx.f[{fs}].f * ctx.f[{ft}].f;")
            if fn == 0x1C:  # MADD.S
                return ok(f"ctx.f[{fd}].f = ctx.f_acc.f + ctx.f[{fs}].f * ctx.f[{ft}].f;")
            if fn == 0x1D:  # MSUB.S
                return ok(f"ctx.f[{fd}].f = ctx.f_acc.f - ctx.f[{fs}].f * ctx.f[{ft}].f;")
            if fn == 0x1E:  # MADDA.S
                return ok(f"ctx.f_acc.f = ctx.f_acc.f + ctx.f[{fs}].f * ctx.f[{ft}].f;")
            if fn == 0x1F:  # MSUBA.S
                return ok(f"ctx.f_acc.f = ctx.f_acc.f - ctx.f[{fs}].f * ctx.f[{ft}].f;")
            if fn == 0x24:  # CVT.W.S
                return ok(f"ctx.f[{fd}].s = static_cast<int32_t>(ctx.f[{fs}].f);")
            if fn == 0x28:  # MAX.S
                return ok(f"ctx.f[{fd}].f = (ctx.f[{fs}].f > ctx.f[{ft}].f) ? ctx.f[{fs}].f : ctx.f[{ft}].f;")
            if fn == 0x29:  # MIN.S
                return ok(f"ctx.f[{fd}].f = (ctx.f[{fs}].f < ctx.f[{ft}].f) ? ctx.f[{fs}].f : ctx.f[{ft}].f;")
            if fn == 0x30:  # C.F.S
                return ok("ctx.set_fpu_cond(false);")
            if fn == 0x32:  # C.EQ.S
                return ok(f"ctx.set_fpu_cond(ctx.f[{fs}].f == ctx.f[{ft}].f);")
            if fn == 0x34:  # C.LT.S
                return ok(f"ctx.set_fpu_cond(ctx.f[{fs}].f < ctx.f[{ft}].f);")
            if fn == 0x36:  # C.LE.S
                return ok(f"ctx.set_fpu_cond(ctx.f[{fs}].f <= ctx.f[{ft}].f);")
        if rs == 0x14 and fn == 0x20:  # CVT.S.W
            return ok(f"ctx.f[{fd}].f = static_cast<float>(ctx.f[{fs}].s);")
        return unimpl(f"COP1_rs0x{rs:02x}_fn0x{fn:02x}")

    # MMI (opcode 0x1C) - implement common R5900 scalar/register-clear/SIMD ops, stub the rest
    if op == 0x1C:
        if fn == 0x00:  # MADD
            return ok(
                f"{{ int64_t acc = (static_cast<int64_t>(ctx.hi.sw[0]) << 32) | ctx.lo.w[0]; "
                f"acc += static_cast<int64_t>(ctx.s32({rs})) * static_cast<int64_t>(ctx.s32({rt})); "
                f"int32_t lo32 = static_cast<int32_t>(acc & 0xFFFFFFFFll); "
                f"int32_t hi32 = static_cast<int32_t>((acc >> 32) & 0xFFFFFFFFll); "
                f"ctx.lo.sd[0] = lo32; ctx.hi.sd[0] = hi32; if ({rd} != 0) ctx.set_s32({rd}, lo32); }}"
            )
        if fn == 0x01:  # MADDU
            return ok(
                f"{{ uint64_t acc = (static_cast<uint64_t>(ctx.hi.w[0]) << 32) | ctx.lo.w[0]; "
                f"acc += static_cast<uint64_t>(ctx.u32({rs})) * static_cast<uint64_t>(ctx.u32({rt})); "
                f"int32_t lo32 = static_cast<int32_t>(static_cast<uint32_t>(acc)); "
                f"int32_t hi32 = static_cast<int32_t>(static_cast<uint32_t>(acc >> 32)); "
                f"ctx.lo.sd[0] = lo32; ctx.hi.sd[0] = hi32; if ({rd} != 0) ctx.set_s32({rd}, lo32); }}"
            )
        if fn == 0x08 and sa == 0x00:  # PADDW
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 4; ++_k) "
                f"ctx.r[{rd}].w[_k] = ctx.r[{rs}].w[_k] + ctx.r[{rt}].w[_k]; }}"
            )
        if fn == 0x28 and sa == 0x10:  # PADDUW (used by crt0 to zero 128-bit GPRs)
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 4; ++_k) {{ "
                f"uint64_t _s = static_cast<uint64_t>(ctx.r[{rs}].w[_k]) + static_cast<uint64_t>(ctx.r[{rt}].w[_k]); "
                f"ctx.r[{rd}].w[_k] = (_s > 0xFFFFFFFFull) ? 0xFFFFFFFFu : static_cast<uint32_t>(_s); }} }}"
            )
        if fn == 0x10:  # MFHI1
            return ok(f"ctx.set_u64({rd}, ctx.hi.d[1]);")
        if fn == 0x11:  # MTHI1
            return ok(f"ctx.hi.d[1] = ctx.u64({rs});")
        if fn == 0x12:  # MFLO1
            return ok(f"ctx.set_u64({rd}, ctx.lo.d[1]);")
        if fn == 0x13:  # MTLO1
            return ok(f"ctx.lo.d[1] = ctx.u64({rs});")
        if fn == 0x18:  # MULT1
            return ok(f"bfe::mips_mult1(ctx, ctx.s32({rs}), ctx.s32({rt}), {rd});")
        if fn == 0x19:  # MULTU1
            return ok(f"bfe::mips_multu1(ctx, ctx.u32({rs}), ctx.u32({rt}), {rd});")
        if fn == 0x1A:  # DIV1
            return ok(f"bfe::mips_div1(ctx, ctx.s32({rs}), ctx.s32({rt}));")
        if fn == 0x1B:  # DIVU1
            return ok(f"bfe::mips_divu1(ctx, ctx.u32({rs}), ctx.u32({rt}));")
        if fn == 0x29 and sa == 0x12:  # POR (used by crt0 to zero 128-bit GPRs)
            return ok(
                f"if ({rd} != 0) {{ ctx.r[{rd}].d[0] = ctx.r[{rs}].d[0] | ctx.r[{rt}].d[0]; "
                f"ctx.r[{rd}].d[1] = ctx.r[{rs}].d[1] | ctx.r[{rt}].d[1]; }}"
            )
        if fn == 0x09 and sa == 0x12:  # PAND
            return ok(
                f"if ({rd} != 0) {{ ctx.r[{rd}].d[0] = ctx.r[{rs}].d[0] & ctx.r[{rt}].d[0]; "
                f"ctx.r[{rd}].d[1] = ctx.r[{rs}].d[1] & ctx.r[{rt}].d[1]; }}"
            )
        if fn == 0x09 and sa == 0x13:  # PXOR
            return ok(
                f"if ({rd} != 0) {{ ctx.r[{rd}].d[0] = ctx.r[{rs}].d[0] ^ ctx.r[{rt}].d[0]; "
                f"ctx.r[{rd}].d[1] = ctx.r[{rs}].d[1] ^ ctx.r[{rt}].d[1]; }}"
            )
        if fn == 0x29 and sa == 0x13:  # PNOR
            return ok(
                f"if ({rd} != 0) {{ ctx.r[{rd}].d[0] = ~(ctx.r[{rs}].d[0] | ctx.r[{rt}].d[0]); "
                f"ctx.r[{rd}].d[1] = ~(ctx.r[{rs}].d[1] | ctx.r[{rt}].d[1]); }}"
            )
        if fn == 0x09 and sa == 0x0E:  # PCPYLD
            return ok(
                f"if ({rd} != 0) {{ uint64_t lo = ctx.u64({rt}); uint64_t hi = ctx.u64({rs}); "
                f"ctx.r[{rd}].d[0] = lo; ctx.r[{rd}].d[1] = hi; }}"
            )
        if fn == 0x29 and sa == 0x0E:  # PCPYUD
            return ok(
                f"if ({rd} != 0) {{ uint64_t lo = ctx.r[{rs}].d[1]; uint64_t hi = ctx.r[{rt}].d[1]; "
                f"ctx.r[{rd}].d[0] = lo; ctx.r[{rd}].d[1] = hi; }}"
            )
        if fn == 0x29 and sa == 0x1B:  # PCPYH (broadcast halfword 0 -> 0..3, halfword 4 -> 4..7)
            return ok(
                f"if ({rd} != 0) {{ uint16_t h0 = ctx.r[{rt}].h[0], h4 = ctx.r[{rt}].h[4]; "
                f"for (int _k = 0; _k < 4; ++_k) {{ ctx.r[{rd}].h[_k] = h0; ctx.r[{rd}].h[_k+4] = h4; }} }}"
            )
        if fn == 0x28 and sa == 0x1B:  # QFSRV (quadword funnel shift right variable by ctx.sa bits)
            return ok(
                f"if ({rd} != 0) {{ bfe::Gpr128 _lo = ctx.r[{rt}], _hi = ctx.r[{rs}]; uint32_t _s = ctx.sa & 127u; "
                f"if (_s == 0) {{ ctx.r[{rd}] = _lo; }} else if (_s < 64u) {{ "
                f"ctx.r[{rd}].d[0] = (_lo.d[0] >> _s) | (_lo.d[1] << (64u - _s)); "
                f"ctx.r[{rd}].d[1] = (_lo.d[1] >> _s) | (_hi.d[0] << (64u - _s)); }} else if (_s == 64u) {{ "
                f"ctx.r[{rd}].d[0] = _lo.d[1]; ctx.r[{rd}].d[1] = _hi.d[0]; }} else {{ uint32_t _s2 = _s - 64u; "
                f"ctx.r[{rd}].d[0] = (_lo.d[1] >> _s2) | (_hi.d[0] << (64u - _s2)); "
                f"ctx.r[{rd}].d[1] = (_hi.d[0] >> _s2) | (_hi.d[1] << (64u - _s2)); }} }}"
            )
        if fn == 0x08 and sa == 0x1A:  # PEXTLB
            return ok(
                f"if ({rd} != 0) {{ bfe::Gpr128 _a = ctx.r[{rs}], _b = ctx.r[{rt}]; "
                f"for (int _k = 0; _k < 8; ++_k) {{ ctx.r[{rd}].b[_k*2] = _b.b[_k]; ctx.r[{rd}].b[_k*2+1] = _a.b[_k]; }} }}"
            )
        if fn == 0x28 and sa == 0x1A:  # PEXTUB
            return ok(
                f"if ({rd} != 0) {{ bfe::Gpr128 _a = ctx.r[{rs}], _b = ctx.r[{rt}]; "
                f"for (int _k = 0; _k < 8; ++_k) {{ ctx.r[{rd}].b[_k*2] = _b.b[_k+8]; ctx.r[{rd}].b[_k*2+1] = _a.b[_k+8]; }} }}"
            )
        if fn == 0x08 and sa == 0x16:  # PEXTLH
            return ok(
                f"if ({rd} != 0) {{ bfe::Gpr128 _a = ctx.r[{rs}], _b = ctx.r[{rt}]; "
                f"for (int _k = 0; _k < 4; ++_k) {{ ctx.r[{rd}].h[_k*2] = _b.h[_k]; ctx.r[{rd}].h[_k*2+1] = _a.h[_k]; }} }}"
            )
        if fn == 0x28 and sa == 0x16:  # PEXTUH
            return ok(
                f"if ({rd} != 0) {{ bfe::Gpr128 _a = ctx.r[{rs}], _b = ctx.r[{rt}]; "
                f"for (int _k = 0; _k < 4; ++_k) {{ ctx.r[{rd}].h[_k*2] = _b.h[_k+4]; ctx.r[{rd}].h[_k*2+1] = _a.h[_k+4]; }} }}"
            )
        if fn == 0x08 and sa == 0x12:  # PEXTLW
            return ok(
                f"if ({rd} != 0) {{ bfe::Gpr128 _a = ctx.r[{rs}], _b = ctx.r[{rt}]; "
                f"ctx.r[{rd}].w[0]=_b.w[0]; ctx.r[{rd}].w[1]=_a.w[0]; ctx.r[{rd}].w[2]=_b.w[1]; ctx.r[{rd}].w[3]=_a.w[1]; }}"
            )
        if fn == 0x28 and sa == 0x12:  # PEXTUW
            return ok(
                f"if ({rd} != 0) {{ bfe::Gpr128 _a = ctx.r[{rs}], _b = ctx.r[{rt}]; "
                f"ctx.r[{rd}].w[0]=_b.w[2]; ctx.r[{rd}].w[1]=_a.w[2]; ctx.r[{rd}].w[2]=_b.w[3]; ctx.r[{rd}].w[3]=_a.w[3]; }}"
            )
        if fn == 0x08 and sa == 0x1B:  # PPACB
            return ok(
                f"if ({rd} != 0) {{ bfe::Gpr128 _a = ctx.r[{rs}], _b = ctx.r[{rt}]; "
                f"for (int _k = 0; _k < 8; ++_k) {{ ctx.r[{rd}].b[_k] = _b.b[_k*2]; ctx.r[{rd}].b[_k+8] = _a.b[_k*2]; }} }}"
            )
        if fn == 0x08 and sa == 0x17:  # PPACH
            return ok(
                f"if ({rd} != 0) {{ bfe::Gpr128 _a = ctx.r[{rs}], _b = ctx.r[{rt}]; "
                f"for (int _k = 0; _k < 4; ++_k) {{ ctx.r[{rd}].h[_k] = _b.h[_k*2]; ctx.r[{rd}].h[_k+4] = _a.h[_k*2]; }} }}"
            )
        if fn == 0x08 and sa == 0x13:  # PPACW
            return ok(
                f"if ({rd} != 0) {{ bfe::Gpr128 _a = ctx.r[{rs}], _b = ctx.r[{rt}]; "
                f"ctx.r[{rd}].w[0]=_b.w[0]; ctx.r[{rd}].w[1]=_b.w[2]; ctx.r[{rd}].w[2]=_a.w[0]; ctx.r[{rd}].w[3]=_a.w[2]; }}"
            )
        if fn == 0x08 and sa == 0x00:  # PADDW
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 4; ++_k) ctx.r[{rd}].w[_k] = ctx.r[{rs}].w[_k] + ctx.r[{rt}].w[_k]; }}"
            )
        if fn == 0x08 and sa == 0x01:  # PSUBW
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 4; ++_k) ctx.r[{rd}].w[_k] = ctx.r[{rs}].w[_k] - ctx.r[{rt}].w[_k]; }}"
            )
        if fn == 0x08 and sa == 0x02:  # PCGTW
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 4; ++_k) ctx.r[{rd}].w[_k] = (static_cast<int32_t>(ctx.r[{rs}].w[_k]) > static_cast<int32_t>(ctx.r[{rt}].w[_k])) ? 0xFFFFFFFFu : 0u; }}"
            )
        if fn == 0x08 and sa == 0x04:  # PADDH
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 8; ++_k) ctx.r[{rd}].h[_k] = ctx.r[{rs}].h[_k] + ctx.r[{rt}].h[_k]; }}"
            )
        if fn == 0x08 and sa == 0x05:  # PSUBH
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 8; ++_k) ctx.r[{rd}].h[_k] = ctx.r[{rs}].h[_k] - ctx.r[{rt}].h[_k]; }}"
            )
        if fn == 0x08 and sa == 0x06:  # PCGTH
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 8; ++_k) ctx.r[{rd}].h[_k] = (ctx.r[{rs}].sh[_k] > ctx.r[{rt}].sh[_k]) ? 0xFFFFu : 0u; }}"
            )
        if fn == 0x08 and sa == 0x08:  # PADDB
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 16; ++_k) ctx.r[{rd}].b[_k] = ctx.r[{rs}].b[_k] + ctx.r[{rt}].b[_k]; }}"
            )
        if fn == 0x08 and sa == 0x09:  # PSUBB
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 16; ++_k) ctx.r[{rd}].b[_k] = ctx.r[{rs}].b[_k] - ctx.r[{rt}].b[_k]; }}"
            )
        if fn == 0x08 and sa == 0x0A:  # PCGTB
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 16; ++_k) ctx.r[{rd}].b[_k] = (static_cast<int8_t>(ctx.r[{rs}].b[_k]) > static_cast<int8_t>(ctx.r[{rt}].b[_k])) ? 0xFFu : 0u; }}"
            )
        if fn == 0x28 and sa == 0x02:  # PCEQW
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 4; ++_k) ctx.r[{rd}].w[_k] = (ctx.r[{rs}].w[_k] == ctx.r[{rt}].w[_k]) ? 0xFFFFFFFFu : 0u; }}"
            )
        if fn == 0x28 and sa == 0x06:  # PCEQH
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 8; ++_k) ctx.r[{rd}].h[_k] = (ctx.r[{rs}].h[_k] == ctx.r[{rt}].h[_k]) ? 0xFFFFu : 0u; }}"
            )
        if fn == 0x28 and sa == 0x0A:  # PCEQB
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 16; ++_k) ctx.r[{rd}].b[_k] = (ctx.r[{rs}].b[_k] == ctx.r[{rt}].b[_k]) ? 0xFFu : 0u; }}"
            )
        if fn == 0x34:  # PSLLH
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 8; ++_k) ctx.r[{rd}].h[_k] = static_cast<uint16_t>(ctx.r[{rt}].h[_k] << ({sa} & 15)); }}"
            )
        if fn == 0x36:  # PSRLH
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 8; ++_k) ctx.r[{rd}].h[_k] = static_cast<uint16_t>(ctx.r[{rt}].h[_k] >> ({sa} & 15)); }}"
            )
        if fn == 0x37:  # PSRAH
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 8; ++_k) ctx.r[{rd}].sh[_k] = static_cast<int16_t>(ctx.r[{rt}].sh[_k] >> ({sa} & 15)); }}"
            )
        if fn == 0x3C:  # PSLLW
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 4; ++_k) ctx.r[{rd}].w[_k] = ctx.r[{rt}].w[_k] << ({sa} & 31); }}"
            )
        if fn == 0x3E:  # PSRLW
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 4; ++_k) ctx.r[{rd}].w[_k] = ctx.r[{rt}].w[_k] >> ({sa} & 31); }}"
            )
        if fn == 0x3F:  # PSRAW
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 4; ++_k) ctx.r[{rd}].w[_k] = static_cast<uint32_t>(static_cast<int32_t>(ctx.r[{rt}].w[_k]) >> ({sa} & 31)); }}"
            )
        if fn == 0x08 and sa == 0x07:  # PMAXH
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 8; ++_k) ctx.r[{rd}].sh[_k] = (ctx.r[{rs}].sh[_k] > ctx.r[{rt}].sh[_k]) ? ctx.r[{rs}].sh[_k] : ctx.r[{rt}].sh[_k]; }}"
            )
        if fn == 0x28 and sa == 0x07:  # PMINH
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 8; ++_k) ctx.r[{rd}].sh[_k] = (ctx.r[{rs}].sh[_k] < ctx.r[{rt}].sh[_k]) ? ctx.r[{rs}].sh[_k] : ctx.r[{rt}].sh[_k]; }}"
            )
        if fn == 0x09 and sa == 0x11:  # PMULTH
            return ok(
                f"{{ int32_t _p[8]; for (int _k = 0; _k < 8; ++_k) _p[_k] = static_cast<int32_t>(ctx.r[{rs}].sh[_k]) * static_cast<int32_t>(ctx.r[{rt}].sh[_k]); "
                f"ctx.lo.w[0]=static_cast<uint32_t>(_p[0]); ctx.lo.w[1]=static_cast<uint32_t>(_p[1]); "
                f"ctx.hi.w[0]=static_cast<uint32_t>(_p[2]); ctx.hi.w[1]=static_cast<uint32_t>(_p[3]); "
                f"ctx.lo.w[2]=static_cast<uint32_t>(_p[4]); ctx.lo.w[3]=static_cast<uint32_t>(_p[5]); "
                f"ctx.hi.w[2]=static_cast<uint32_t>(_p[6]); ctx.hi.w[3]=static_cast<uint32_t>(_p[7]); "
                f"if ({rd} != 0) {{ ctx.r[{rd}].w[0]=static_cast<uint32_t>(_p[0]); ctx.r[{rd}].w[1]=static_cast<uint32_t>(_p[2]); "
                f"ctx.r[{rd}].w[2]=static_cast<uint32_t>(_p[4]); ctx.r[{rd}].w[3]=static_cast<uint32_t>(_p[6]); }} }}"
            )
        if fn == 0x30 and sa == 0x00:  # PMFHL.LW
            return ok(
                f"if ({rd} != 0) {{ ctx.r[{rd}].w[0]=ctx.lo.w[0]; ctx.r[{rd}].w[1]=ctx.hi.w[0]; "
                f"ctx.r[{rd}].w[2]=ctx.lo.w[2]; ctx.r[{rd}].w[3]=ctx.hi.w[2]; }}"
            )
        if fn == 0x04:  # PLZCW
            return ok(
                f"if ({rd} != 0) {{ for (int _k = 0; _k < 2; ++_k) {{ uint32_t _v = ctx.r[{rs}].w[_k]; "
                f"uint32_t _x = (_v & 0x80000000u) ? ~_v : _v; uint32_t _c = 0; "
                f"for (int _b = 30; _b >= 0; --_b) {{ if (_x & (1u << _b)) break; ++_c; }} ctx.r[{rd}].w[_k] = _c; }} }}"
            )
        return unimpl(f"MMI_fn0x{fn:02x}_sa0x{sa:02x}")

    if op == 0x12:  # COP2 (VU0 Macro Mode)
        return ok(f"bfe::vu0_exec(ctx, {_fmt_hex(w)});")
    if op == 0x36:  # LQC2
        return ok(
            f"if ({rt} != 0) {{ bfe::Gpr128 _q = bfe::ee_r128(_ram, _mem, {ea}); "
            f"ctx.vf[{rt}].x = bfe::float_from_bits(_q.w[0]); ctx.vf[{rt}].y = bfe::float_from_bits(_q.w[1]); "
            f"ctx.vf[{rt}].z = bfe::float_from_bits(_q.w[2]); ctx.vf[{rt}].w = bfe::float_from_bits(_q.w[3]); }}"
        )
    if op == 0x3E:  # SQC2
        return ok(
            f"{{ bfe::Gpr128 _q{{}}; _q.w[0] = bfe::bits_from_float(ctx.vf[{rt}].x); "
            f"_q.w[1] = bfe::bits_from_float(ctx.vf[{rt}].y); _q.w[2] = bfe::bits_from_float(ctx.vf[{rt}].z); "
            f"_q.w[3] = bfe::bits_from_float(ctx.vf[{rt}].w); bfe::ee_w128(_ram, _mem, {ea}, _q); }}"
        )

    return unimpl(f"OP_0x{op:02x}")


def emit_function_cpp(
    func_name: str,
    start_addr: int,
    insns: List[int],
    known_funcs: Set[int],
    stats: Dict[str, int],
    jump_table_targets: Optional[Set[int]] = None,
) -> str:
    """Emit complete C++ function body for a contiguous instruction slice."""
    end_addr = start_addr + len(insns) * 4

    # First pass: collect local branch targets inside [start_addr, end_addr)
    local_labels: Set[int] = set()
    has_indirect_jr = False
    for i, w in enumerate(insns):
        pc = start_addr + i * 4
        br = decode_branch(pc, w)
        if br:
            if br.kind == "jr" and br.rs != 31:
                has_indirect_jr = True
            if br.target is not None and start_addr <= br.target < end_addr and br.kind != "jal":
                local_labels.add(br.target)

    # If function contains `jr $reg` ($reg != $ra), include any .rodata jump-table targets inside this function
    local_jtab: List[int] = []
    if has_indirect_jr and jump_table_targets:
        local_jtab = sorted(a for a in jump_table_targets if start_addr < a < end_addr)
        local_labels.update(local_jtab)

    # Emit HLE hook guard ONLY for actually registered HLE hook addresses (~103 functions).
    # Eliminates try_invoke_hle() overhead & unlocks ThinLTO inlining across ~3,470 H3D/libc/libgcc functions.
    hle_addrs = _get_hle_hook_addrs()
    needs_hle_guard = (start_addr in hle_addrs) if hle_addrs else (start_addr >= 0x001E0000)
    lines: List[str] = [
        f"void {func_name}(bfe::CpuContext& ctx) {{",
    ]
    if needs_hle_guard:
        lines.append(f"    if (bfe::try_invoke_hle(ctx, {_fmt_hex(start_addr)})) return;")
    lines.append("    bfe::EeMemory* const _mem = ctx.mem;")
    lines.append("    uint8_t* const __restrict _ram = _mem->main_ram();")
    lines.append("    (void)_mem; (void)_ram;")

    def emit_jump_to(target: int, is_call: bool) -> str:
        if is_call:
            if target in known_funcs:
                return f"func_{target:08x}(ctx);"
            return f"bfe::dispatch_indirect_call(ctx, {_fmt_hex(target)});"
        if start_addr <= target < end_addr:
            return f"goto L_{target:08x};"
        if target in known_funcs:
            return f"func_{target:08x}(ctx); return;"
        return f"bfe::dispatch_indirect_call(ctx, {_fmt_hex(target)}); return;"

    i = 0
    n = len(insns)
    while i < n:
        pc = start_addr + i * 4
        w = insns[i]
        if pc in local_labels:
            lines.append(f"L_{pc:08x}:")

        br = decode_branch(pc, w)
        if br is None:
            lines.append("    " + emit_non_branch(pc, w, stats))
            i += 1
            continue

        # Branch or jump instruction: fetch delay slot if present
        stats["implemented"] += 1
        has_delay = (i + 1) < n
        delay_pc = pc + 4
        delay_stmt = emit_non_branch(delay_pc, insns[i + 1], stats) if has_delay else "/* end-of-func delay */"

        if br.kind == "cond":
            lines.append("    {")
            lines.append(f"        bool _taken = {br.cond_expr};")
            if br.link:
                lines.append(f"        ctx.set_u32(31, {_fmt_hex(pc + 8)});")
            lines.append(f"        {delay_stmt}")
            lines.append(f"        if (_taken) {{ {emit_jump_to(br.target, is_call=br.link)} }}")
            lines.append("    }")
        elif br.kind == "cond_likely":
            lines.append("    {")
            lines.append(f"        bool _taken = {br.cond_expr};")
            lines.append("        if (_taken) {")
            if br.link:
                lines.append(f"            ctx.set_u32(31, {_fmt_hex(pc + 8)});")
            lines.append(f"            {delay_stmt}")
            lines.append(f"            {emit_jump_to(br.target, is_call=br.link)}")
            lines.append("        }")
            lines.append("    }")
        elif br.kind == "j":
            lines.append(f"    {delay_stmt}")
            lines.append(f"    {emit_jump_to(br.target, is_call=False)}")
        elif br.kind == "jal":
            lines.append(f"    ctx.set_u32(31, {_fmt_hex(pc + 8)});")
            lines.append(f"    {delay_stmt}")
            lines.append(f"    {emit_jump_to(br.target, is_call=True)}")
        elif br.kind == "jr":
            lines.append("    {")
            lines.append(f"        uint32_t _tgt = ctx.u32({br.rs});")
            lines.append(f"        {delay_stmt}")
            if br.rs == 31:
                lines.append("        (void)_tgt; return;")
            elif local_jtab:
                lines.append("        switch (_tgt) {")
                for jt in local_jtab:
                    lines.append(f"            case {_fmt_hex(jt)}: goto L_{jt:08x};")
                lines.append("            default: bfe::dispatch_indirect_call(ctx, _tgt); return;")
                lines.append("        }")
            else:
                lines.append("        bfe::dispatch_indirect_call(ctx, _tgt); return;")
            lines.append("    }")
        elif br.kind == "jalr":
            lines.append("    {")
            lines.append(f"        uint32_t _tgt = ctx.u32({br.rs});")
            lines.append(f"        ctx.set_u32({br.rd}, {_fmt_hex(pc + 8)});")
            lines.append(f"        {delay_stmt}")
            lines.append("        bfe::dispatch_indirect_call(ctx, _tgt);")
            lines.append("    }")

        # If the delay slot itself is targeted by another branch in the same function,
        # also emit a standalone label for it (skipped by normal fallthrough).
        if has_delay and delay_pc in local_labels:
            skip_lbl = f"L_after_{delay_pc:08x}"
            lines.append(f"    goto {skip_lbl};")
            lines.append(f"L_{delay_pc:08x}:")
            lines.append(f"    {delay_stmt}")
            lines.append(f"{skip_lbl}:;")

        i += 2 if has_delay else 1

    # If the function does not end with an unconditional terminator (jr/j), fall through
    # into the immediately following function (handles GCC prologue scheduling before `addiu sp, -N`).
    if end_addr in known_funcs and n > 0:
        last_br = decode_branch(end_addr - 8, insns[-2]) if n >= 2 else None
        if not (last_br and last_br.kind in ("j", "jr")):
            lines.append(f"    func_{end_addr:08x}(ctx);")

    lines.append("}")
    return "\n".join(lines)
