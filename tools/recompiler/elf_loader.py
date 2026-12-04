"""Minimal ELF32 (MIPS R5900 Little-Endian) loader with zero external dependencies."""

from dataclasses import dataclass
import struct
from typing import Dict


@dataclass
class ElfSection:
    name: str
    sh_type: int
    sh_flags: int
    vaddr: int
    offset: int
    size: int
    data: bytes


class Elf32Binary:
    def __init__(self, path: str):
        with open(path, "rb") as f:
            raw = f.read()

        if raw[:4] != b"\x7fELF":
            raise ValueError(f"Not an ELF file: {path}")
        if raw[4] != 1 or raw[5] != 1:
            raise ValueError(f"Expected ELF32 little-endian: {path}")

        (
            _e_type,
            e_machine,
            _e_version,
            self.entry_point,
            _e_phoff,
            e_shoff,
            self.flags,
            _e_ehsize,
            _e_phentsize,
            _e_phnum,
            e_shentsize,
            e_shnum,
            e_shstrndx,
        ) = struct.unpack_from("<HHIIIIIHHHHHH", raw, 16)

        if e_machine != 8:  # EM_MIPS
            raise ValueError(f"Expected EM_MIPS (8), got {e_machine}")

        # Read section header string table first
        shstr_off = e_shoff + e_shstrndx * e_shentsize
        _, _, _, _, strtab_file_off, strtab_size = struct.unpack_from("<IIIIII", raw, shstr_off)
        shstrtab = raw[strtab_file_off : strtab_file_off + strtab_size]

        self.sections: Dict[str, ElfSection] = {}
        for i in range(e_shnum):
            off = e_shoff + i * e_shentsize
            sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size = struct.unpack_from("<IIIIII", raw, off)
            end = shstrtab.find(b"\x00", sh_name)
            name = shstrtab[sh_name:end].decode("ascii", errors="replace") if end != -1 else ""
            data = raw[sh_offset : sh_offset + sh_size] if sh_type != 8 else b""  # SHT_NOBITS = 8
            if name:
                self.sections[name] = ElfSection(
                    name=name,
                    sh_type=sh_type,
                    sh_flags=sh_flags,
                    vaddr=sh_addr,
                    offset=sh_offset,
                    size=sh_size,
                    data=data,
                )

    def get_section(self, name: str) -> ElfSection:
        if name not in self.sections:
            raise KeyError(f"Section {name} not found in ELF")
        return self.sections[name]
