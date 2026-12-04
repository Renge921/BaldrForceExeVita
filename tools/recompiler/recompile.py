#!/usr/bin/env python3
"""Static recompiler CLI: PS2 MIPS R5900 ELF -> C++ translation units + symbols.txt."""

import argparse
import os
import struct
import time
from typing import Dict, List, Set

from elf_loader import Elf32Binary
from func_finder import FunctionSymbol, find_functions, write_symbols_txt
from r5900_emitter import emit_function_cpp


def _write_if_changed(path: str, content: str) -> None:
    if os.path.exists(path):
        with open(path, "r", encoding="utf-8") as f:
            if f.read() == content:
                return
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(content)


def emit_test_snippets(out_dir: str) -> None:
    """Emit small hand-crafted MIPS R5900 machine-code functions through the real recompiler
    so tests/cpu_tests.cpp can verify end-to-end recompiled code execution."""

    # Helper encoders for MIPS R5900 instructions
    def R(rs, rt, rd, sa, fn):
        return (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | fn

    def I(op, rs, rt, imm):
        return (op << 26) | (rs << 21) | (rt << 16) | (imm & 0xFFFF)

    # Snippet 1: Delay slot modifies branch register ($a0 = $4), loop sum 1..N
    #   a0 = N, returns v0 = sum(1..N)
    #   v0 ($2) = 0
    #   loop:
    #     beq  $a0, $zero, done (+2)
    #     addu $v0, $v0, $a0     # delay slot executes BEFORE exit; wait: if a0==0, adding 0 is safe!
    #     b    loop (-3)         # beq $zero, $zero, loop
    #     addiu $a0, $a0, -1     # delay slot decrements a0!
    #   done:
    #     jr $ra
    #     nop
    snip_sum = [
        I(0x09, 0, 2, 0),            # idx 0: addiu $v0, $zero, 0
        I(0x04, 4, 0, 3),            # idx 1: beq   $a0, $zero, +3 (to idx 5: jr $ra)
        R(2, 4, 2, 0, 0x21),         # idx 2: addu  $v0, $v0, $a0  (delay slot)
        I(0x04, 0, 0, -3),           # idx 3: beq   $zero, $zero, -3 (back to idx 1)
        I(0x09, 4, 4, -1),           # idx 4: addiu $a0, $a0, -1   (delay slot)
        R(31, 0, 0, 0, 0x08),        # idx 5: jr    $ra
        0,                           # idx 6: nop
    ]

    # Snippet 2: Delay slot mutates the compared register AFTER condition evaluation
    #   a0 = 5, a1 = 5
    #   beq  $a0, $a1, taken (+4 -> idx 5)  # evaluates 5 == 5 -> true
    #   addiu $a0, $zero, 99                # delay slot changes $a0 to 99 (must STILL take branch!)
    #   addiu $v0, $zero, 0                 # skipped
    #   jr $ra; nop
    #   taken (idx 5):
    #   addu $v0, $a0, $a1                  # 99 + 5 = 104
    #   jr $ra; nop
    snip_delay_eval = [
        I(0x04, 4, 5, 4),            # idx 0: beq   $a0, $a1, +4 (to idx 5)
        I(0x09, 0, 4, 99),           # idx 1: addiu $a0, $zero, 99 (delay slot)
        I(0x09, 0, 2, 0),            # idx 2: addiu $v0, $zero, 0 (not taken)
        R(31, 0, 0, 0, 0x08),        # idx 3: jr    $ra
        0,                           # idx 4: nop
        R(4, 5, 2, 0, 0x21),         # idx 5: addu  $v0, $a0, $a1 (taken)
        R(31, 0, 0, 0, 0x08),        # idx 6: jr    $ra
        0,                           # idx 7: nop
    ]

    # Snippet 3: Branch Likely (BEQL) nullifies delay slot when NOT taken
    #   a0 = 1, a1 = 2, v0 = 10
    #   beql $a0, $a1, taken (+4 -> idx 5)  # false -> delay slot MUST be skipped
    #   addiu $v0, $zero, 777               # nullified!
    #   addiu $v0, $v0, 5                   # v0 = 15
    #   jr $ra; nop
    #   taken (idx 5):
    #   addiu $v0, $v0, 100
    #   jr $ra; nop
    snip_beql = [
        I(0x14, 4, 5, 4),            # idx 0: beql  $a0, $a1, +4 (to idx 5)
        I(0x09, 0, 2, 777),          # idx 1: addiu $v0, $zero, 777 (delay slot - nullified if not taken)
        I(0x09, 2, 2, 5),            # idx 2: addiu $v0, $v0, 5
        R(31, 0, 0, 0, 0x08),        # idx 3: jr    $ra
        0,                           # idx 4: nop
        I(0x09, 2, 2, 100),          # idx 5: addiu $v0, $v0, 100
        R(31, 0, 0, 0, 0x08),        # idx 6: jr    $ra
        0,                           # idx 7: nop
    ]

    # Snippet 4: 128-bit LQ / SQ and PCPYLD
    #   a0 = dst_addr, a1 = lo64_val, a2 = hi64_val
    #   pcpyld $t0 ($8), $a2 ($6), $a1 ($5)  -> $t0.d[0] = a1, $t0.d[1] = a2
    #   sq $t0, 0($a0)
    #   lq $t1 ($9), 0($a0)
    #   jr $ra; nop
    snip_qword = [
        (0x1C << 26) | (6 << 21) | (5 << 16) | (8 << 11) | (0x0E << 6) | 0x09,  # pcpyld $t0, $a2, $a1
        I(0x1F, 4, 8, 0),            # sq $t0, 0($a0)
        I(0x1E, 4, 9, 0),            # lq $t1, 0($a0)
        R(31, 0, 0, 0, 0x08),        # jr $ra
        0,                           # nop
    ]

    # Snippet 5: FPU ADD.S / MUL.S / C.LT.S / BC1T
    #   f12 = a, f14 = b -> f0 = (a + b) * 2.0f, v0 = (f0 < 10.0f) ? 1 : 0
    #   add.s $f0, $f12, $f14
    #   add.s $f0, $f0, $f0
    #   c.lt.s $f0, $f16
    #   bc1t +2
    #   addiu $v0, $zero, 1
    #   addiu $v0, $zero, 0
    #   jr $ra; nop
    snip_fpu = [
        (0x11 << 26) | (0x10 << 21) | (14 << 16) | (12 << 11) | (0 << 6) | 0x00,  # add.s $f0, $f12, $f14
        (0x11 << 26) | (0x10 << 21) | (0 << 16) | (0 << 11) | (0 << 6) | 0x00,    # add.s $f0, $f0, $f0
        (0x11 << 26) | (0x10 << 21) | (16 << 16) | (0 << 11) | (0 << 6) | 0x34,   # c.lt.s $f0, $f16
        (0x11 << 26) | (0x08 << 21) | (0x01 << 16) | 2,                           # bc1t +2 (skip next)
        I(0x09, 0, 2, 1),            # addiu $v0, $zero, 1 (delay slot)
        I(0x09, 0, 2, 0),            # addiu $v0, $zero, 0 (not taken)
        R(31, 0, 0, 0, 0x08),        # jr $ra
        0,                           # nop
    ]

    snippets = [
        ("recomp_test_sum", 0x00800000, snip_sum),
        ("recomp_test_delay_eval", 0x00800100, snip_delay_eval),
        ("recomp_test_beql", 0x00800200, snip_beql),
        ("recomp_test_qword", 0x00800300, snip_qword),
        ("recomp_test_fpu", 0x00800400, snip_fpu),
    ]

    stats: Dict[str, int] = {"implemented": 0, "unimplemented": 0}
    hdr_lines = ["#pragma once", '#include "cpu_context.h"', ""]
    cpp_lines = ['#include "test_snippets.h"', '#include "recomp_runtime.h"', ""]

    for name, base, code in snippets:
        hdr_lines.append(f"void {name}(bfe::CpuContext& ctx);")
        cpp_lines.append(emit_function_cpp(name, base, code, set(), stats))
        cpp_lines.append("")

    with open(os.path.join(out_dir, "test_snippets.h"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(hdr_lines) + "\n")
    with open(os.path.join(out_dir, "test_snippets.cpp"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(cpp_lines) + "\n")


def recompile_elf(elf_path: str, out_dir: str, symbols_path: str, funcs_per_file: int) -> None:
    t0 = time.time()
    os.makedirs(out_dir, exist_ok=True)

    elf = Elf32Binary(elf_path)
    text_sec = elf.get_section(".text")
    text_va = text_sec.vaddr
    all_insns = struct.unpack(f"<{text_sec.size // 4}I", text_sec.data)

    symbols: List[FunctionSymbol] = find_functions(elf)
    write_symbols_txt(symbols, symbols_path)
    known_funcs: Set[int] = {s.addr for s in symbols}

    # Collect potential switch jump-table targets from .rodata
    text_end = text_va + text_sec.size
    jtab_targets: Set[int] = set()
    if ".rodata" in elf.sections:
        ro = elf.sections[".rodata"].data
        aligned = (len(ro) // 4) * 4
        for (ptr,) in struct.iter_unpack("<I", ro[:aligned]):
            if text_va <= ptr < text_end and (ptr & 3) == 0:
                jtab_targets.add(ptr)

    # Emit header declaring all recompiled functions
    hdr_path = os.path.join(out_dir, "recomp_funcs.h")
    with open(hdr_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("#pragma once\n")
        f.write('#include "cpu_context.h"\n\n')
        for sym in symbols:
            f.write(f"void {sym.name}(bfe::CpuContext& ctx);\n")

    # Emit function dispatch table
    table_path = os.path.join(out_dir, "func_table.cpp")
    with open(table_path, "w", encoding="utf-8", newline="\n") as f:
        f.write('#include "recomp_runtime.h"\n')
        f.write('#include "recomp_funcs.h"\n\n')
        f.write("namespace bfe {\n\n")
        f.write("static const FuncEntry kFuncTable[] = {\n")
        for sym in symbols:
            f.write(f'    {{ 0x{sym.addr:08x}u, &{sym.name}, "{sym.name}" }},\n')
        f.write("};\n\n")
        f.write("const FuncEntry* get_generated_func_table(size_t& out_count) {\n")
        f.write("    out_count = sizeof(kFuncTable) / sizeof(kFuncTable[0]);\n")
        f.write("    return kFuncTable;\n")
        f.write("}\n\n")
        f.write("} // namespace bfe\n")

    # Emit chunked .cpp translation units
    stats: Dict[str, int] = {"implemented": 0, "unimplemented": 0}
    generated_files: List[str] = ["func_table.cpp"]

    for chunk_idx in range(0, len(symbols), funcs_per_file):
        chunk = symbols[chunk_idx : chunk_idx + funcs_per_file]
        fname = f"funcs_{chunk_idx // funcs_per_file:03d}.cpp"
        generated_files.append(fname)
        fpath = os.path.join(out_dir, fname)

        parts = [
            '#include "recomp_runtime.h"',
            '#include "recomp_funcs.h"',
            "",
        ]
        for sym in chunk:
            start_i = (sym.addr - text_va) // 4
            end_i = start_i + (sym.size // 4)
            parts.append(
                emit_function_cpp(sym.name, sym.addr, list(all_insns[start_i:end_i]), known_funcs, stats, jtab_targets)
            )
            parts.append("")

        _write_if_changed(fpath, "\n".join(parts))

    # Remove stale funcs_*.cpp files if chunk count shrank
    existing_chunks = {f for f in os.listdir(out_dir) if f.startswith("funcs_") and f.endswith(".cpp")}
    for stale in existing_chunks - set(generated_files):
        os.remove(os.path.join(out_dir, stale))

    # Emit CMake manifest
    manifest_path = os.path.join(out_dir, "sources.cmake")
    with open(manifest_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(f"set(BFE_GENERATED_SOURCE_COUNT {len(generated_files)})\n")
        f.write("set(BFE_GENERATED_SOURCES\n")
        for gf in generated_files:
            f.write(f'    "${{CMAKE_CURRENT_LIST_DIR}}/{gf}"\n')
        f.write(")\n")

    # Emit recompiler self-test snippets
    emit_test_snippets(out_dir)

    total = stats["implemented"] + stats["unimplemented"]
    cov = (stats["implemented"] * 100.0 / total) if total else 0.0
    elapsed = time.time() - t0
    print(f"[recompiler] ELF: {elf_path}")
    print(f"[recompiler] Functions detected : {len(symbols):,} -> {symbols_path}")
    print(f"[recompiler] Translation units  : {len(generated_files)} files in {out_dir}/")
    print(f"[recompiler] Instruction stats  : {stats['implemented']:,} implemented / {stats['unimplemented']:,} stubbed ({cov:.2f}% coverage)")
    print(f"[recompiler] Completed in {elapsed:.2f}s")


def main() -> None:
    parser = argparse.ArgumentParser(description="PS2 MIPS R5900 -> C++ static recompiler")
    parser.add_argument("--elf", default="assets/disc/SLPM_659.04", help="Input PS2 ELF path")
    parser.add_argument("--out", default="generated", help="Output directory for generated C++")
    parser.add_argument("--symbols", default="symbols.txt", help="Output symbols.txt path")
    parser.add_argument("--funcs-per-file", type=int, default=250, help="Functions per .cpp chunk")
    args = parser.parse_args()

    recompile_elf(args.elf, args.out, args.symbols, args.funcs_per_file)


if __name__ == "__main__":
    main()
