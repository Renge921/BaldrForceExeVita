#include "recomp_runtime.h"
#include "hle.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace bfe {

// Shared HLE state defined in hle_ps2sdk.cpp
extern HleConfig g_hle_cfg;
extern HleStats  g_hle_stats;

namespace {

struct SemaState {
    int32_t count = 0;
    int32_t max_count = 1;
};

struct ThreadState {
    uint32_t entry = 0;
    uint32_t stack = 0;
    int32_t  priority = 16;
    int32_t  status = 1; // THS_RUN
};

struct IntcHandlerEntry {
    int32_t  id = 0;
    uint32_t cause = 0;
    uint32_t handler = 0;
};

int32_t g_next_sema_id = 1;
int32_t g_next_thread_id = 2; // 1 = main thread
int32_t g_next_intc_id = 1;
int32_t g_next_dmac_id = 1;
uint32_t g_sif_regs[32] = {};
uint32_t g_gs_imr = 0;

std::unordered_map<int32_t, SemaState> g_semas;
std::unordered_map<int32_t, ThreadState> g_threads;
std::vector<IntcHandlerEntry> g_intc_handlers;

} // namespace

void hle_reset_kernel_state() {
    g_next_sema_id = 1;
    g_next_thread_id = 2;
    g_next_intc_id = 1;
    g_next_dmac_id = 1;
    g_semas.clear();
    g_threads.clear();
    g_intc_handlers.clear();
    std::memset(g_sif_regs, 0, sizeof(g_sif_regs));
    // Mark SIF ready (SIF_INIT | SIF_BOOTEND | SIF_CMDINIT)
    g_sif_regs[4] = 0x00070000u;
    g_gs_imr = 0;
}

void hle_fire_vblank_intc(CpuContext& ctx) {
    if (g_intc_handlers.empty() || !ctx.mem) return;
    // Snapshot list in case a handler modifies handlers
    auto handlers = g_intc_handlers;
    for (const auto& h : handlers) {
        if ((h.cause == 2u || h.cause == 3u) && h.handler != 0) {
            // Run interrupt handler with isolated register state and dedicated IRQ stack frame
            CpuContext irq_ctx = ctx;
            irq_ctx.set_u32(4, h.cause);
            irq_ctx.set_u32(29, ctx.u32(29) - 256u);
            dispatch_indirect_call(irq_ctx, h.handler);
        }
    }
}

void handle_syscall(CpuContext& ctx, uint32_t pc) {
    int32_t raw_num = ctx.s32(3); // $v1
    uint32_t num = static_cast<uint32_t>(raw_num < 0 ? -raw_num : raw_num) & 0xFFu;
    ++g_hle_stats.syscall_count;

    uint32_t a0 = ctx.u32(4);
    uint32_t a1 = ctx.u32(5);
    uint32_t a2 = ctx.u32(6);
    uint32_t a3 = ctx.u32(7);

    if (g_hle_cfg.trace_syscalls) {
        std::printf("[SYSCALL] 0x%02X (%d) pc=0x%08X a0=0x%08X a1=0x%08X a2=0x%08X a3=0x%08X\n",
                    num, raw_num, pc, a0, a1, a2, a3);
    }

    switch (num) {
        case 0x02: // SetGsCrt(interlace, mode, ffmd)
            ctx.set_s32(2, 0);
            break;

        case 0x04: // Exit(status)
            std::printf("[SYSCALL] Exit(%d) at PC=0x%08X\n", static_cast<int32_t>(a0), pc);
            ctx.halted = true;
            std::exit(static_cast<int>(a0));
            break;

        case 0x10: { // AddIntcHandler / AddIntcHandler2(cause, handler, next, arg)
            int32_t id = g_next_intc_id++;
            if (a1 != 0) {
                g_intc_handlers.push_back({ id, a0, a1 });
            }
            ctx.set_s32(2, id);
            break;
        }
        case 0x11: { // RemoveIntcHandler(cause, id)
            g_intc_handlers.erase(
                std::remove_if(g_intc_handlers.begin(), g_intc_handlers.end(),
                               [&](const IntcHandlerEntry& e) {
                                   return e.cause == a0 && e.id == static_cast<int32_t>(a1);
                               }),
                g_intc_handlers.end());
            ctx.set_s32(2, 0);
            break;
        }
        case 0x12: // AddDmacHandler / AddDmacHandler2
            ctx.set_s32(2, g_next_dmac_id++);
            break;
        case 0x13: // RemoveDmacHandler
            ctx.set_s32(2, 0);
            break;
        case 0x14: // EnableIntc
        case 0x15: // DisableIntc
        case 0x16: // EnableDmac
        case 0x17: // DisableDmac
            ctx.set_s32(2, 1);
            break;

        case 0x20: { // CreateThread(ee_thread_t* param)
            int32_t tid = g_next_thread_id++;
            ThreadState st{};
            if (ctx.mem && a0 != 0) {
                st.entry    = ctx.mem->read32(a0 + 4);
                st.stack    = ctx.mem->read32(a0 + 8);
                st.priority = static_cast<int32_t>(ctx.mem->read32(a0 + 20));
            }
            g_threads[tid] = st;
            ctx.set_s32(2, tid);
            break;
        }
        case 0x21: // DeleteThread
        case 0x22: // StartThread
        case 0x23: // ExitThread
        case 0x24: // ExitDeleteThread
        case 0x25: // TerminateThread
        case 0x29: // ChangeThreadPriority
        case 0x2B: // RotateThreadReadyQueue
        case 0x32: // SleepThread
        case 0x33: // WakeupThread
        case 0x34: // iWakeupThread
            ctx.set_s32(2, 0);
            break;

        case 0x2F: // GetThreadId
            ctx.set_s32(2, 1);
            break;

        case 0x30: // ReferThreadStatus(tid, info)
            if (ctx.mem && a1 != 0) {
                for (uint32_t i = 0; i < 48; i += 4) ctx.mem->write32(a1 + i, 0);
                ctx.mem->write32(a1 + 0, 1);  // status = THS_RUN
                ctx.mem->write32(a1 + 20, 16); // current_priority
            }
            ctx.set_s32(2, 1);
            break;

        case 0x3C: { // SetupThread(gp, stack, stack_size, args, root_func) -> returns initial $sp
            uint32_t sp_top = (a1 == 0xFFFFFFFFu || a1 == 0) ? 0x01FF0000u : (a1 + a2);
            ctx.set_u32(2, sp_top);
            break;
        }
        case 0x3D: { // SetupHeap(heap_start, heap_size) -> returns heap base
            uint32_t heap_base = (a0 != 0) ? a0 : 0x005C612Cu;
            ctx.set_u32(2, heap_base);
            break;
        }
        case 0x3E: // EndOfHeap() -> returns top of heap (~25 MB available)
            ctx.set_u32(2, 0x01F00000u);
            break;

        case 0x40: { // CreateSema(ee_sema_t* param)
            int32_t sid = g_next_sema_id++;
            SemaState s{};
            if (ctx.mem && a0 != 0) {
                s.count     = static_cast<int32_t>(ctx.mem->read32(a0 + 4));
                s.max_count = static_cast<int32_t>(ctx.mem->read32(a0 + 8));
            }
            g_semas[sid] = s;
            ctx.set_s32(2, sid);
            break;
        }
        case 0x41: // DeleteSema
            g_semas.erase(static_cast<int32_t>(a0));
            ctx.set_s32(2, 0);
            break;
        case 0x42: // SignalSema
        case 0x43: { // iSignalSema
            auto it = g_semas.find(static_cast<int32_t>(a0));
            if (it != g_semas.end()) it->second.count++;
            ctx.set_s32(2, 0);
            break;
        }
        case 0x44: { // WaitSema (non-blocking in single-threaded headless HLE)
            auto it = g_semas.find(static_cast<int32_t>(a0));
            if (it != g_semas.end() && it->second.count > 0) it->second.count--;
            ctx.set_s32(2, static_cast<int32_t>(a0));
            break;
        }
        case 0x45: // PollSema
        case 0x46: { // iPollSema
            auto it = g_semas.find(static_cast<int32_t>(a0));
            if (it != g_semas.end() && it->second.count > 0) {
                it->second.count--;
                ctx.set_s32(2, static_cast<int32_t>(a0));
            } else {
                ctx.set_s32(2, -1);
            }
            break;
        }
        case 0x47: { // ReferSemaStatus
            auto it = g_semas.find(static_cast<int32_t>(a0));
            if (ctx.mem && a1 != 0 && it != g_semas.end()) {
                ctx.mem->write32(a1 + 0, static_cast<uint32_t>(it->second.count));
                ctx.mem->write32(a1 + 4, static_cast<uint32_t>(it->second.max_count));
            }
            ctx.set_s32(2, static_cast<int32_t>(a0));
            break;
        }

        case 0x4B: { // GetOsdConfigParam(u32* param)
            // Return version=0 so sceScfGetTimeZone()==540 and sceScfGetSummerTime()==0,
            // making sceScfGetLocalTimefromRTC() add 0 minutes to the local time returned by sceCdReadClock().
            if (ctx.mem && a0 != 0) {
                ctx.mem->write32(a0, 0u);
            }
            ctx.set_s32(2, 0);
            break;
        }

        case 0x64: // FlushCache
            ctx.set_s32(2, 0);
            break;

        case 0x6F: { // GetOsdConfigParam2(void* param, int size, int offset)
            if (ctx.mem && a0 != 0 && a1 > 0 && a1 <= 256u) {
                for (uint32_t i = 0; i < a1; ++i) {
                    ctx.mem->write8(a0 + i, 0u);
                }
            }
            ctx.set_s32(2, 0);
            break;
        }

        case 0x70: // GsGetIMR
            ctx.set_u32(2, g_gs_imr);
            break;
        case 0x71: // GsPutIMR
            ctx.set_u32(2, g_gs_imr);
            g_gs_imr = a0;
            break;
        case 0x73: // SetVSyncFlag
            ctx.set_s32(2, 0);
            break;
        case 0x76: // SifDmaStat -> 0 (transfer complete)
            ctx.set_s32(2, 0);
            break;
        case 0x77: // SifSetDma -> non-zero transfer id
            ctx.set_s32(2, 1);
            break;
        case 0x78: // SifSetDChain
            ctx.set_s32(2, 0);
            break;
        case 0x79: // SifSetReg(reg, val)
            if (a0 < 32) g_sif_regs[a0] = a1;
            ctx.set_s32(2, 1);
            break;
        case 0x7A: // SifGetReg(reg)
            ctx.set_u32(2, (a0 < 32) ? g_sif_regs[a0] : 0u);
            break;

        default:
            ctx.set_s32(2, 0);
            break;
    }
}

} // namespace bfe
