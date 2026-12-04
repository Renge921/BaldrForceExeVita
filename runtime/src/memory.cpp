#include "memory.h"
#include "gs_state.h"
#include "vif1_vu1.h"
#include "hle.h"
#if defined(__vita__)
#include "../vita/vita_platform.h"
#endif
#include <cstdio>
#include <cstring>
#include <fstream>

namespace bfe {

EeMemory::EeMemory()
    : scratchpad_(SCRATCHPAD_SIZE, 0) {
#if defined(__vita__)
    void* blk = vita_alloc_guest_ram(MAIN_RAM_SIZE + 4096u, &vita_ram_uid_);
    if (blk) {
        ram_ptr_ = static_cast<uint8_t*>(blk);
    } else {
        ram_.assign(MAIN_RAM_SIZE + 64u, 0);
        ram_ptr_ = ram_.data();
    }
#else
    ram_.assign(MAIN_RAM_SIZE + 64u, 0);
    ram_ptr_ = ram_.data();
#endif
}

EeMemory::~EeMemory() {
#if defined(__vita__)
    if (vita_ram_uid_ >= 0) {
        vita_free_guest_ram(vita_ram_uid_);
        vita_ram_uid_ = -1;
    }
#endif
}

void EeMemory::reset() {
    std::memset(ram_ptr_, 0, MAIN_RAM_SIZE);
    std::memset(scratchpad_.data(), 0, scratchpad_.size());
    vsync_polls_ = 0;
    gs_csr_ = 0x00000008u;
}

bool EeMemory::load_elf(const std::string& elf_path, uint32_t* out_entry) {
    std::ifstream ifs(elf_path, std::ios::binary);
    if (!ifs) {
        std::fprintf(stderr, "[ELF] Failed to open: %s\n", elf_path.c_str());
        return false;
    }

    std::vector<uint8_t> raw((std::istreambuf_iterator<char>(ifs)),
                              std::istreambuf_iterator<char>());
    return load_elf_memory(raw.data(), raw.size(), elf_path, out_entry);
}

bool EeMemory::load_elf_memory(const uint8_t* raw_data, size_t raw_size,
                               const std::string& label, uint32_t* out_entry) {
    if (!raw_data || raw_size < 52 || std::memcmp(raw_data, "\x7F" "ELF", 4) != 0) {
        std::fprintf(stderr, "[ELF] Invalid ELF header: %s\n", label.c_str());
        return false;
    }

    auto rd16 = [&](size_t off) {
        uint16_t v;
        std::memcpy(&v, raw_data + off, 2);
        return v;
    };
    auto rd32 = [&](size_t off) {
        uint32_t v;
        std::memcpy(&v, raw_data + off, 4);
        return v;
    };

    uint32_t entry = rd32(24);
    uint32_t phoff = rd32(28);
    uint16_t phentsize = rd16(42);
    uint16_t phnum = rd16(44);

    for (uint16_t i = 0; i < phnum; ++i) {
        size_t off = phoff + static_cast<size_t>(i) * phentsize;
        if (off + 32 > raw_size) break;
        uint32_t p_type   = rd32(off + 0);
        uint32_t p_offset = rd32(off + 4);
        uint32_t p_vaddr  = rd32(off + 8);
        uint32_t p_filesz = rd32(off + 16);
        uint32_t p_memsz  = rd32(off + 20);

        if (p_type != 1) continue; // PT_LOAD
        uint32_t phys = p_vaddr & 0x1FFFFFFFu;
        if (phys + p_memsz > MAIN_RAM_SIZE || p_offset + p_filesz > raw_size) {
            std::fprintf(stderr, "[ELF] Segment out of range: vaddr=0x%08X memsz=0x%X\n", p_vaddr, p_memsz);
            return false;
        }
        std::memcpy(ram_ptr_ + phys, raw_data + p_offset, p_filesz);
        if (p_memsz > p_filesz) {
            std::memset(ram_ptr_ + phys + p_filesz, 0, p_memsz - p_filesz);
        }
        std::printf("[ELF] Loaded PT_LOAD (%s): vaddr=0x%08X filesz=0x%X memsz=0x%X\n",
                    label.c_str(), p_vaddr, p_filesz, p_memsz);
    }

    if (out_entry) *out_entry = entry;
    return true;
}

uint8_t* EeMemory::translate(uint32_t addr) {
    if (addr >= SCRATCHPAD_BASE && addr < SCRATCHPAD_END) {
        return scratchpad_.data() + (addr - SCRATCHPAD_BASE);
    }
    // Cached RAM [0x00000000..0x02000000), Uncached [0x20000000..0x22000000),
    // Uncached Accelerated [0x30000000..0x32000000), KSEG0 [0x80000000..0x82000000), KSEG1 [0xA0000000..0xA2000000)
    if ((addr & 0xFE000000u) == 0x00000000u ||
        (addr & 0xFE000000u) == 0x20000000u ||
        (addr & 0xFE000000u) == 0x30000000u ||
        (addr & 0xFE000000u) == 0x80000000u ||
        (addr & 0xFE000000u) == 0xA0000000u) {
        return ram_ptr_ + (addr & 0x01FFFFFFu);
    }
    return nullptr;
}

const uint8_t* EeMemory::translate(uint32_t addr) const {
    return const_cast<EeMemory*>(this)->translate(addr);
}

std::string EeMemory::read_cstr(uint32_t addr, size_t max_len) const {
    if (addr == 0) return "";
    std::string out;
    out.reserve(64);
    for (size_t i = 0; i < max_len; ++i) {
        uint8_t c = read8(addr + static_cast<uint32_t>(i));
        if (c == 0) break;
        out.push_back(static_cast<char>(c));
    }
    return out;
}

uint32_t EeMemory::read_mmio32(uint32_t addr) const {
    uint32_t p = addr & 0x1FFFFFFFu;
    // GS CSR (0x12001000): report VBlank/FINISH ready so polling loops don't hang
    if (p == 0x12001000u) {
        ++vsync_polls_;
        uint32_t v = gs_csr_ | 0x0000000Au; // FINISH (bit 1) + VSINT (bit 3)
        // Toggle FIELD bit (bit 13) each poll
        gs_csr_ ^= (1u << 13);
        return v;
    }
    // DMAC channel 1 (VIF1), 2 (GIF), 8 (fromSPR), 9 (toSPR)
    if (vif_) {
        if (p >= 0x10009000u && p < 0x10009100u) return vif_->read_dma_reg(1, p - 0x10009000u);
        if (p >= 0x1000A000u && p < 0x1000A100u) return vif_->read_dma_reg(2, p - 0x1000A000u);
        if (p >= 0x1000D000u && p < 0x1000D100u) return vif_->read_dma_reg(8, p - 0x1000D000u);
        if (p >= 0x1000D400u && p < 0x1000D500u) return vif_->read_dma_reg(9, p - 0x1000D400u);
    }
    // Other DMAC channel control registers (CHCR): return 0 (STR=0, transfer complete)
    if (p >= 0x10008000u && p < 0x1000F000u) {
        return 0;
    }
    // VIF0/VIF1/GIF STAT: return 0 (idle)
    if (p == 0x10003820u || p == 0x10003C20u || p == 0x10003020u) {
        return 0;
    }
    // EE Timers (T0..T3 COUNT)
    if (p >= 0x10000000u && p < 0x10002000u) {
        static uint32_t timer_tick = 0;
        timer_tick += 1000;
        return timer_tick & 0xFFFFu;
    }
    return 0;
}

void EeMemory::write_mmio32(uint32_t addr, uint32_t val) {
    uint32_t p = addr & 0x1FFFFFFFu;
    if (vif_) {
        if (p >= 0x10009000u && p < 0x10009100u) {
            vif_->write_dma_reg(1, p - 0x10009000u, val);
            return;
        }
        if (p >= 0x1000A000u && p < 0x1000A100u) {
            vif_->write_dma_reg(2, p - 0x1000A000u, val);
            return;
        }
        if (p >= 0x1000D000u && p < 0x1000D100u) {
            vif_->write_dma_reg(8, p - 0x1000D000u, val);
            return;
        }
        if (p >= 0x1000D400u && p < 0x1000D500u) {
            vif_->write_dma_reg(9, p - 0x1000D400u, val);
            return;
        }
    }
    if (p == 0x12001000u) {
        // Writing 1 to bit 3 clears VSINT in real hardware; count as VSync sync event
        if (val & 0x08u) {
            hle_notify_vsync();
        }
        return;
    }
    if (gs_ && p >= 0x12000000u && p < 0x12001100u) {
        gs_->write_priv_reg(p - 0x12000000u, val);
        return;
    }
    (void)val;
}

uint8_t EeMemory::read8_slow(uint32_t addr) const {
    const uint8_t* p = translate(addr);
    if (!p) return static_cast<uint8_t>(read_mmio32(addr & ~3u) >> ((addr & 3u) * 8u));
    return *p;
}

uint16_t EeMemory::read16_slow(uint32_t addr) const {
    const uint8_t* p = translate(addr);
    if (!p) return static_cast<uint16_t>(read_mmio32(addr & ~3u) >> ((addr & 2u) * 8u));
    uint16_t v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

uint32_t EeMemory::read32_slow(uint32_t addr) const {
    const uint8_t* p = translate(addr);
    if (!p) return read_mmio32(addr);
    uint32_t v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

uint64_t EeMemory::read64_slow(uint32_t addr) const {
    const uint8_t* p = translate(addr);
    if (!p) {
        uint64_t lo = read_mmio32(addr);
        uint64_t hi = read_mmio32(addr + 4u);
        return lo | (hi << 32);
    }
    uint64_t v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

Gpr128 EeMemory::read128_slow(uint32_t aligned) const {
    const uint8_t* p = translate(aligned);
    Gpr128 v{};
    if (!p) {
        v.w[0] = read_mmio32(aligned);
        v.w[1] = read_mmio32(aligned + 4u);
        v.w[2] = read_mmio32(aligned + 8u);
        v.w[3] = read_mmio32(aligned + 12u);
        return v;
    }
    std::memcpy(&v, p, sizeof(v));
    return v;
}

void EeMemory::write8_slow(uint32_t addr, uint8_t val) {
    uint8_t* p = translate(addr);
    if (!p) {
        write_mmio32(addr & ~3u, val);
        return;
    }
    *p = val;
}

void EeMemory::write16_slow(uint32_t addr, uint16_t val) {
    uint8_t* p = translate(addr);
    if (!p) {
        write_mmio32(addr & ~3u, val);
        return;
    }
    std::memcpy(p, &val, sizeof(val));
}

void EeMemory::write32_slow(uint32_t addr, uint32_t val) {
    uint8_t* p = translate(addr);
    if (!p) {
        write_mmio32(addr, val);
        return;
    }
    std::memcpy(p, &val, sizeof(val));
}

void EeMemory::write64_slow(uint32_t addr, uint64_t val) {
    uint8_t* p = translate(addr);
    if (!p) {
        write_mmio32(addr, static_cast<uint32_t>(val));
        write_mmio32(addr + 4u, static_cast<uint32_t>(val >> 32));
        return;
    }
    std::memcpy(p, &val, sizeof(val));
}

void EeMemory::write128_slow(uint32_t aligned, const Gpr128& val) {
    uint8_t* p = translate(aligned);
    if (!p) {
        write_mmio32(aligned, val.w[0]);
        write_mmio32(aligned + 4u, val.w[1]);
        write_mmio32(aligned + 8u, val.w[2]);
        write_mmio32(aligned + 12u, val.w[3]);
        return;
    }
    std::memcpy(p, &val, sizeof(val));
}

uint32_t EeMemory::lwl(uint32_t addr, uint32_t reg_val) const {
    uint32_t aligned = addr & ~3u;
    uint32_t word = read32(aligned);
    uint32_t shift = (3u - (addr & 3u)) * 8u;
    uint32_t mask = (shift == 0) ? 0u : ((1u << shift) - 1u);
    return (reg_val & mask) | (word << shift);
}

uint32_t EeMemory::lwr(uint32_t addr, uint32_t reg_val) const {
    uint32_t aligned = addr & ~3u;
    uint32_t word = read32(aligned);
    uint32_t shift = (addr & 3u) * 8u;
    uint32_t mask = (shift == 0) ? 0u : (~0u << (32u - shift));
    return (reg_val & mask) | (word >> shift);
}

void EeMemory::swl(uint32_t addr, uint32_t reg_val) {
    uint32_t aligned = addr & ~3u;
    uint32_t word = read32(aligned);
    uint32_t shift = (3u - (addr & 3u)) * 8u;
    uint32_t mask = (shift == 0) ? 0u : (~0u << (32u - shift));
    write32(aligned, (word & mask) | (reg_val >> shift));
}

void EeMemory::swr(uint32_t addr, uint32_t reg_val) {
    uint32_t aligned = addr & ~3u;
    uint32_t word = read32(aligned);
    uint32_t shift = (addr & 3u) * 8u;
    uint32_t mask = (shift == 0) ? 0u : ((1u << shift) - 1u);
    write32(aligned, (word & mask) | (reg_val << shift));
}

uint64_t EeMemory::ldl(uint32_t addr, uint64_t reg_val) const {
    uint32_t aligned = addr & ~7u;
    uint64_t dword = read64(aligned);
    uint32_t shift = (7u - (addr & 7u)) * 8u;
    uint64_t mask = (shift == 0) ? 0ull : ((1ull << shift) - 1ull);
    return (reg_val & mask) | (dword << shift);
}

uint64_t EeMemory::ldr(uint32_t addr, uint64_t reg_val) const {
    uint32_t aligned = addr & ~7u;
    uint64_t dword = read64(aligned);
    uint32_t shift = (addr & 7u) * 8u;
    uint64_t mask = (shift == 0) ? 0ull : (~0ull << (64u - shift));
    return (reg_val & mask) | (dword >> shift);
}

void EeMemory::sdl(uint32_t addr, uint64_t reg_val) {
    uint32_t aligned = addr & ~7u;
    uint64_t dword = read64(aligned);
    uint32_t shift = (7u - (addr & 7u)) * 8u;
    uint64_t mask = (shift == 0) ? 0ull : (~0ull << (64u - shift));
    write64(aligned, (dword & mask) | (reg_val >> shift));
}

void EeMemory::sdr(uint32_t addr, uint64_t reg_val) {
    uint32_t aligned = addr & ~7u;
    uint64_t dword = read64(aligned);
    uint32_t shift = (addr & 7u) * 8u;
    uint64_t mask = (shift == 0) ? 0ull : ((1ull << shift) - 1ull);
    write64(aligned, (dword & mask) | (reg_val << shift));
}

} // namespace bfe
