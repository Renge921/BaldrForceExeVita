#include "recomp_runtime.h"
#include "hle.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>

namespace bfe {

extern const FuncEntry* get_generated_func_table(size_t& out_count);

namespace {

// Fast flat lookup table covering .text [0x00100000, 0x00260000) in 4-byte steps
constexpr uint32_t kHleBase  = 0x00100000u;
constexpr uint32_t kHleEnd   = 0x00260000u;
constexpr size_t   kHleSlots = (kHleEnd - kHleBase) / 4u;

std::array<RecompFunc, kHleSlots> g_hle_flat{};
std::unordered_map<uint32_t, RecompFunc> g_hle_overflow;
bool g_hle_any = false;

// O(1) flat dispatch table for indirect calls (populated once on first lookup, no per-call barriers)
std::array<RecompFunc, kHleSlots> g_recomp_flat{};
bool g_recomp_flat_ready = false;

void ensure_recomp_flat_init() {
    if (__builtin_expect(g_recomp_flat_ready, 1)) return;
    size_t count = 0;
    const FuncEntry* table = get_generated_func_table(count);
    for (size_t i = 0; i < count; ++i) {
        uint32_t a = table[i].addr;
        if (a >= kHleBase && a < kHleEnd && (a & 3u) == 0) {
            g_recomp_flat[(a - kHleBase) >> 2] = table[i].fn;
        }
    }
    g_recomp_flat_ready = true;
}

} // namespace

void register_hle_hook(uint32_t addr, RecompFunc fn, const char* /*name*/) {
    g_hle_any = true;
    if (addr >= kHleBase && addr < kHleEnd && (addr & 3u) == 0) {
        g_hle_flat[(addr - kHleBase) >> 2] = fn;
    } else {
        g_hle_overflow[addr] = fn;
    }
}

void clear_hle_hooks() {
    g_hle_flat.fill(nullptr);
    g_hle_overflow.clear();
    g_hle_any = false;
}

bool try_invoke_hle(CpuContext& ctx, uint32_t addr) {
    if (!g_hle_any) return false;
    RecompFunc fn = nullptr;
    if (addr >= kHleBase && addr < kHleEnd && (addr & 3u) == 0) {
        fn = g_hle_flat[(addr - kHleBase) >> 2];
    } else if (!g_hle_overflow.empty()) {
        auto it = g_hle_overflow.find(addr);
        if (it != g_hle_overflow.end()) fn = it->second;
    }
    if (!fn) return false;
    fn(ctx);
    return true;
}

RecompFunc lookup_recomp_func(uint32_t addr) {
    ensure_recomp_flat_init();
    if (__builtin_expect(addr >= kHleBase && addr < kHleEnd && (addr & 3u) == 0, 1)) {
        return g_recomp_flat[(addr - kHleBase) >> 2];
    }
    size_t count = 0;
    const FuncEntry* table = get_generated_func_table(count);
    if (!table || count == 0) {
        return nullptr;
    }

    auto it = std::lower_bound(
        table, table + count, addr,
        [](const FuncEntry& e, uint32_t key) { return e.addr < key; });

    if (it != table + count && it->addr == addr) {
        return it->fn;
    }
    return nullptr;
}

size_t recomp_func_count() {
    size_t count = 0;
    get_generated_func_table(count);
    return count;
}

void dispatch_indirect_call(CpuContext& ctx, uint32_t target_addr) {
    if (try_invoke_hle(ctx, target_addr)) {
        return;
    }
    RecompFunc fn = lookup_recomp_func(target_addr);
    if (!fn) {
        std::fprintf(stderr,
                     "[FATAL] Unresolved indirect call to 0x%08X (ra=0x%08X, sp=0x%08X)\n",
                     target_addr, ctx.u32(31), ctx.u32(29));
        ctx.halted = true;
        std::abort();
    }
    fn(ctx);
}

void handle_break(CpuContext& ctx, uint32_t pc, uint32_t code) {
    std::fprintf(stderr, "[TRAP] BREAK (code=0x%05X) at PC=0x%08X (ra=0x%08X)\n",
                 code, pc, ctx.u32(31));
    ctx.halted = true;
    std::abort();
}

void handle_unimplemented_op(CpuContext& ctx, uint32_t pc, uint32_t raw_insn, const char* mnemonic) {
    std::fprintf(stderr,
                 "[UNIMPLEMENTED_OP] PC=0x%08X raw=0x%08X op=%s (ra=0x%08X, sp=0x%08X)\n",
                 pc, raw_insn, mnemonic ? mnemonic : "unknown", ctx.u32(31), ctx.u32(29));
    ctx.halted = true;
    std::abort();
}

} // namespace bfe
