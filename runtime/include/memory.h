#pragma once

#include "cpu_context.h"
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

namespace bfe {

class GsState;
class Vif1Vu1;

class EeMemory {
public:
    static constexpr size_t MAIN_RAM_SIZE   = 32u * 1024u * 1024u; // 32 MB
    static constexpr size_t SCRATCHPAD_SIZE = 16u * 1024u;         // 16 KB

    static constexpr uint32_t SCRATCHPAD_BASE = 0x70000000u;
    static constexpr uint32_t SCRATCHPAD_END  = SCRATCHPAD_BASE + SCRATCHPAD_SIZE;

    EeMemory();
    ~EeMemory();

    void reset();

    // Load PS2 ELF32 PT_LOAD segments into Main RAM; outputs entry point
    bool load_elf(const std::string& elf_path, uint32_t* out_entry = nullptr);
    bool load_elf_memory(const uint8_t* data, size_t size, const std::string& label,
                         uint32_t* out_entry = nullptr);

    // Translate EE virtual address to host pointer (returns nullptr for MMIO / unmapped)
    uint8_t* translate(uint32_t addr);
    const uint8_t* translate(uint32_t addr) const;

    // Read a NUL-terminated C string from guest memory safely
    std::string read_cstr(uint32_t addr, size_t max_len = 512) const;

    // Little-endian typed reads (inline fast path for cached Main RAM [0..32MB))
    inline uint8_t read8(uint32_t addr) const {
        if (__builtin_expect(addr < MAIN_RAM_SIZE, 1)) {
            return ram_ptr_[addr];
        }
        return read8_slow(addr);
    }
    inline uint16_t read16(uint32_t addr) const {
        if (__builtin_expect(addr <= MAIN_RAM_SIZE - 2u, 1)) {
            uint16_t v;
            std::memcpy(&v, ram_ptr_ + addr, sizeof(v));
            return v;
        }
        return read16_slow(addr);
    }
    inline uint32_t read32(uint32_t addr) const {
        if (__builtin_expect(addr <= MAIN_RAM_SIZE - 4u, 1)) {
            uint32_t v;
            std::memcpy(&v, ram_ptr_ + addr, sizeof(v));
            return v;
        }
        return read32_slow(addr);
    }
    inline uint64_t read64(uint32_t addr) const {
        if (__builtin_expect(addr <= MAIN_RAM_SIZE - 8u, 1)) {
            uint64_t v;
            std::memcpy(&v, ram_ptr_ + addr, sizeof(v));
            return v;
        }
        return read64_slow(addr);
    }
    inline Gpr128 read128(uint32_t addr) const {
        uint32_t aligned = addr & ~0xFu;
        if (__builtin_expect(aligned <= MAIN_RAM_SIZE - 16u, 1)) {
            Gpr128 v;
            std::memcpy(&v, ram_ptr_ + aligned, sizeof(v));
            return v;
        }
        return read128_slow(aligned);
    }

    // Little-endian typed writes (inline fast path for cached Main RAM [0..32MB))
    inline void write8(uint32_t addr, uint8_t val) {
        if (__builtin_expect(addr < MAIN_RAM_SIZE, 1)) {
            ram_ptr_[addr] = val;
            return;
        }
        write8_slow(addr, val);
    }
    inline void write16(uint32_t addr, uint16_t val) {
        if (__builtin_expect(addr <= MAIN_RAM_SIZE - 2u, 1)) {
            std::memcpy(ram_ptr_ + addr, &val, sizeof(val));
            return;
        }
        write16_slow(addr, val);
    }
    inline void write32(uint32_t addr, uint32_t val) {
        if (__builtin_expect(addr <= MAIN_RAM_SIZE - 4u, 1)) {
            std::memcpy(ram_ptr_ + addr, &val, sizeof(val));
            return;
        }
        write32_slow(addr, val);
    }
    inline void write64(uint32_t addr, uint64_t val) {
        if (__builtin_expect(addr <= MAIN_RAM_SIZE - 8u, 1)) {
            std::memcpy(ram_ptr_ + addr, &val, sizeof(val));
            return;
        }
        write64_slow(addr, val);
    }
    inline void write128(uint32_t addr, const Gpr128& val) {
        uint32_t aligned = addr & ~0xFu;
        if (__builtin_expect(aligned <= MAIN_RAM_SIZE - 16u, 1)) {
            std::memcpy(ram_ptr_ + aligned, &val, sizeof(val));
            return;
        }
        write128_slow(aligned, val);
    }

    // Unaligned MIPS load/store helpers (little-endian)
    uint32_t lwl(uint32_t addr, uint32_t reg_val) const;
    uint32_t lwr(uint32_t addr, uint32_t reg_val) const;
    void     swl(uint32_t addr, uint32_t reg_val);
    void     swr(uint32_t addr, uint32_t reg_val);
    uint64_t ldl(uint32_t addr, uint64_t reg_val) const;
    uint64_t ldr(uint32_t addr, uint64_t reg_val) const;
    void     sdl(uint32_t addr, uint64_t reg_val);
    void     sdr(uint32_t addr, uint64_t reg_val);

    uint8_t* main_ram() { return ram_ptr_; }
    const uint8_t* main_ram() const { return ram_ptr_; }
    uint8_t* scratchpad() { return scratchpad_.data(); }

    void attach_graphics(GsState* gs, Vif1Vu1* vif) { gs_ = gs; vif_ = vif; }

    // VSync / GS_CSR polling tracking
    uint64_t vsync_polls() const { return vsync_polls_; }

    // Out-of-line slow paths (Scratchpad, Uncached/KSEG0/KSEG1 mirrors, MMIO)
    uint8_t  read8_slow(uint32_t addr) const;
    uint16_t read16_slow(uint32_t addr) const;
    uint32_t read32_slow(uint32_t addr) const;
    uint64_t read64_slow(uint32_t addr) const;
    Gpr128   read128_slow(uint32_t aligned) const;
    void     write8_slow(uint32_t addr, uint8_t val);
    void     write16_slow(uint32_t addr, uint16_t val);
    void     write32_slow(uint32_t addr, uint32_t val);
    void     write64_slow(uint32_t addr, uint64_t val);
    void     write128_slow(uint32_t aligned, const Gpr128& val);

private:
    std::vector<uint8_t> ram_;
    uint8_t* ram_ptr_ = nullptr;
#if defined(__vita__)
    int vita_ram_uid_ = -1;
#endif
    std::vector<uint8_t> scratchpad_;
    GsState* gs_ = nullptr;
    Vif1Vu1* vif_ = nullptr;
    mutable uint64_t vsync_polls_ = 0;
    mutable uint32_t gs_csr_ = 0x00000008u; // VSINT bit set

    uint32_t read_mmio32(uint32_t addr) const;
    void     write_mmio32(uint32_t addr, uint32_t val);
};

} // namespace bfe
