"""Function boundary detection for stripped MIPS R5900 ELF binaries."""

from dataclasses import dataclass
import struct
from typing import List, Set

from elf_loader import Elf32Binary


@dataclass
class FunctionSymbol:
    addr: int
    size: int
    name: str


def _is_prologue(word: int) -> bool:
    op = (word >> 26) & 0x3F
    rs = (word >> 21) & 0x1F
    rt = (word >> 16) & 0x1F
    imm = word & 0xFFFF
    # addiu $sp, $sp, -N
    return op == 0x09 and rs == 29 and rt == 29 and (imm & 0x8000) != 0


def find_functions(elf: Elf32Binary) -> List[FunctionSymbol]:
    text_sec = elf.get_section(".text")
    text_va = text_sec.vaddr
    text_end = text_va + text_sec.size
    n_insns = text_sec.size // 4
    insns = struct.unpack(f"<{n_insns}I", text_sec.data)

    starts: Set[int] = set()

    # 1. Start of .text and entry point
    starts.add(text_va)
    if text_va <= elf.entry_point < text_end:
        starts.add(elf.entry_point)

    # 2. .ctors / .dtors entries
    for sec_name in (".ctors", ".dtors"):
        if sec_name in elf.sections:
            sec = elf.sections[sec_name]
            for (ptr,) in struct.iter_unpack("<I", sec.data):
                if text_va <= ptr < text_end and (ptr & 3) == 0:
                    starts.add(ptr)

    # 3. Direct JAL targets, tail-call J targets, and stack-frame prologues
    for i, w in enumerate(insns):
        pc = text_va + i * 4
        op = (w >> 26) & 0x3F
        if op == 0x03:  # JAL
            tgt = (pc & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
            if text_va <= tgt < text_end:
                starts.add(tgt)
        elif op == 0x02:  # J (detect tail calls: delay slot restores $sp or target is far / after jr $ra)
            tgt = (pc & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
            if text_va <= tgt < text_end:
                is_tail = False
                if i + 1 < n_insns:
                    dw = insns[i + 1]
                    dop = (dw >> 26) & 0x3F
                    drs = (dw >> 21) & 0x1F
                    drt = (dw >> 16) & 0x1F
                    dimm = dw & 0xFFFF
                    # addiu $sp, $sp, +N (epilogue stack restore in delay slot)
                    if dop == 0x09 and drs == 29 and drt == 29 and (dimm & 0x8000) == 0:
                        is_tail = True
                tidx = (tgt - text_va) // 4
                if tidx >= 2 and insns[tidx - 2] == 0x03E00008:
                    is_tail = True
                if tidx >= 1 and insns[tidx - 1] == 0x00000000:
                    is_tail = True
                if tidx >= 2 and ((insns[tidx - 2] >> 26) & 0x3F) == 0x04 and ((insns[tidx - 2] >> 16) & 0x3FF) == 0:
                    # Preceded by unconditional `b` + delay slot
                    is_tail = True
                if is_tail:
                    starts.add(tgt)
        if _is_prologue(w):
            # Avoid splitting inside a delay slot of a preceding branch
            if i == 0 or not _is_branch_or_jump(insns[i - 1]):
                starts.add(pc)

    # 4. Function pointers / vtable entries in .data and .rodata
    for sec_name in (".data", ".rodata"):
        if sec_name not in elf.sections:
            continue
        sec = elf.sections[sec_name]
        aligned_len = (len(sec.data) // 4) * 4
        for (ptr,) in struct.iter_unpack("<I", sec.data[:aligned_len]):
            if text_va <= ptr < text_end and (ptr & 3) == 0:
                idx = (ptr - text_va) // 4
                # Accept if it looks like a function start:
                # prologue, leaf getter (`jr $ra`), or follows `jr $ra`/`j`/nop padding
                if _is_prologue(insns[idx]) or insns[idx] == 0x03E00008:
                    starts.add(ptr)
                elif idx >= 2 and (insns[idx - 2] == 0x03E00008 or ((insns[idx - 2] >> 26) & 0x3F) == 0x02):
                    starts.add(ptr)
                elif idx >= 1 and insns[idx - 1] == 0x00000000 and insns[idx] != 0x00000000:
                    starts.add(ptr)
                elif sec_name == ".data":
                    # .data pointers to .text are almost exclusively C++ vtable entries / callbacks
                    starts.add(ptr)

    # Collect .rodata pointers to .text (used to avoid splitting switch jump-table targets)
    rodata_text_ptrs: Set[int] = set()
    if ".rodata" in elf.sections:
        ro_sec = elf.sections[".rodata"]
        ro_aligned = (len(ro_sec.data) // 4) * 4
        for (ptr,) in struct.iter_unpack("<I", ro_sec.data[:ro_aligned]):
            if text_va <= ptr < text_end and (ptr & 3) == 0:
                rodata_text_ptrs.add(ptr)

    # 5. Instructions immediately following `jr $ra; <delay>; [nop*]`, unconditional `b; <delay>; [nop*]`,
    #    or `j; <delay>; [nop*]`. Any internal label is filtered out in step 6 by relative-branch spans
    #    and by excluding .rodata switch jump-table targets.
    i = 0
    while i < n_insns - 2:
        w0 = insns[i]
        is_ret = (w0 == 0x03E00008)  # jr $ra
        is_uncond_b = ((w0 & 0xFFFF0000) == 0x10000000)  # b target
        is_j = (((w0 >> 26) & 0x3F) == 0x02)  # j target
        if is_ret or is_uncond_b or is_j:
            j = i + 2
            while j < n_insns and insns[j] == 0x00000000:
                j += 1
            if j < n_insns:
                cand = text_va + j * 4
                if cand not in rodata_text_ptrs:
                    starts.add(cand)
            i = j
            continue
        i += 1

    # 5b. Function pointers constructed via lui + addiu/ori when preceded by a function boundary (ret/b/j/eret/nop)
    for i, w in enumerate(insns):
        if ((w >> 26) & 0x3F) != 0x0F:  # lui
            continue
        imm_hi = w & 0xFFFF
        rt = (w >> 16) & 0x1F
        for j in range(i + 1, min(i + 12, n_insns)):
            w2 = insns[j]
            op2 = (w2 >> 26) & 0x3F
            rs2 = (w2 >> 21) & 0x1F
            addr = None
            if op2 == 0x09 and rs2 == rt:  # addiu
                lo = w2 & 0xFFFF
                slo = lo - 0x10000 if (lo & 0x8000) else lo
                addr = ((imm_hi << 16) + slo) & 0xFFFFFFFF
            elif op2 == 0x0D and rs2 == rt:  # ori
                addr = ((imm_hi << 16) | (w2 & 0xFFFF)) & 0xFFFFFFFF
            if addr is not None and text_va <= addr < text_end and (addr & 3) == 0:
                idx = (addr - text_va) // 4
                if idx >= 1 and (
                    insns[idx - 1] == 0x00000000
                    or insns[idx - 1] == 0x42000018  # eret
                    or (idx >= 2 and (insns[idx - 2] == 0x03E00008 or ((insns[idx - 2] >> 26) & 0x3F) == 0x02))
                ):
                    if addr not in rodata_text_ptrs:
                        starts.add(addr)
            rd2 = (w2 >> 11) & 0x1F
            rt2 = (w2 >> 16) & 0x1F
            if (op2 == 0 and rd2 == rt) or (op2 != 0 and op2 not in (0x28, 0x29, 0x2B, 0x3F, 0x04, 0x05) and rt2 == rt):
                break

    # 6. Merge false splits: any relative branch (BEQ/BNE/BGTZ/BLEZ/BLTZ/BGEZ/BC1*)
    #    stays within a single function, so no function start can lie strictly inside
    #    the span (min(pc, target), max(pc, target)] of a relative branch.
    protected_intervals = []
    for i, w in enumerate(insns):
        op = (w >> 26) & 0x3F
        rs = (w >> 21) & 0x1F
        rt = (w >> 16) & 0x1F
        is_rel_branch = (
            op in (0x04, 0x05, 0x06, 0x07, 0x14, 0x15, 0x16, 0x17)
            or (op == 0x01 and rt in (0x00, 0x01, 0x02, 0x03))
            or (op == 0x11 and rs == 0x08 and rt in (0x00, 0x01, 0x02, 0x03))
        )
        if not is_rel_branch:
            continue
        pc = text_va + i * 4
        imm = w & 0xFFFF
        simm = imm - 0x10000 if (imm & 0x8000) else imm
        tgt = (pc + 4 + (simm << 2)) & 0xFFFFFFFF
        if text_va <= tgt < text_end and abs(tgt - pc) < 0x10000:
            lo = min(pc, tgt)
            hi = max(pc, tgt)
            if hi > lo:
                protected_intervals.append((lo, hi))

    # Merge overlapping intervals so we can filter starts in O(N log N)
    protected_intervals.sort()
    merged = []
    for lo, hi in protected_intervals:
        if merged and lo <= merged[-1][1]:
            if hi > merged[-1][1]:
                merged[-1] = (merged[-1][0], hi)
        else:
            merged.append((lo, hi))

    # Keep essential starts (entry point, .text start, direct JAL targets)
    jal_targets: Set[int] = {text_va, elf.entry_point}
    for i, w in enumerate(insns):
        if ((w >> 26) & 0x3F) == 0x03:
            tgt = ((text_va + i * 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
            if text_va <= tgt < text_end:
                jal_targets.add(tgt)

    filtered_starts: List[int] = []
    mi = 0
    for addr in sorted(starts):
        while mi < len(merged) and merged[mi][1] < addr:
            mi += 1
        # If addr lies inside (lo, hi] of a relative branch and is not a JAL target, it's an internal label
        if mi < len(merged) and merged[mi][0] < addr <= merged[mi][1] and addr not in jal_targets:
            continue
        filtered_starts.append(addr)

    sorted_starts = filtered_starts
    symbols: List[FunctionSymbol] = []
    for idx, addr in enumerate(sorted_starts):
        end = sorted_starts[idx + 1] if idx + 1 < len(sorted_starts) else text_end
        size = end - addr
        if size <= 0:
            continue
        symbols.append(FunctionSymbol(addr=addr, size=size, name=f"func_{addr:08x}"))

    return symbols


def _is_branch_or_jump(w: int) -> bool:
    op = (w >> 26) & 0x3F
    fn = w & 0x3F
    if op in (0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x14, 0x15, 0x16, 0x17):
        return True
    if op == 0x00 and fn in (0x08, 0x09):
        return True
    if op == 0x11 and ((w >> 21) & 0x1F) == 0x08:  # BC1
        return True
    return False


def write_symbols_txt(symbols: List[FunctionSymbol], out_path: str) -> None:
    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# address size name\n")
        for sym in symbols:
            f.write(f"0x{sym.addr:08x} 0x{sym.size:06x} {sym.name}\n")
