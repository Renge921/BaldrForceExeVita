#if defined(__vita__)

#include "vita_platform.h"

#include <kubridge.h>
#include <psp2/appmgr.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>

#include <cstdio>
#include <cstring>

// Reserve 96 MiB for newlib heap; PS2 32 MiB Main RAM and GXM buffers are allocated
// as dedicated SceKernelAllocMemBlock regions so they sit cleanly in extended memory
// (requires kubridge.skprx + CapUnlocker.skprx / ATTRIBUTE2=12).
extern "C" {
unsigned int _newlib_heap_size_user      = 96 * 1024 * 1024;
unsigned int _pthread_stack_default_user = 1024 * 1024;
unsigned int _sceUserMainThreadStackSize = 2 * 1024 * 1024;
}

namespace bfe {

void vita_report_memory() {
    SceAppMgrBudgetInfo budget{};
    budget.size = sizeof(budget);
    if (sceAppMgrGetBudgetInfo(&budget) >= 0 && budget.total_user_rw_mem > 0) {
        double used_main = static_cast<double>(
            (budget.total_user_rw_mem - budget.free_user_rw) +
            (budget.total_extra_mem   - budget.free_extra_mem)) / 1048576.0;
        double free_main = static_cast<double>(budget.free_user_rw + budget.free_extra_mem) / 1048576.0;
        double free_cdram = static_cast<double>(budget.free_cdram_mem) / 1048576.0;
        sceClibPrintf("[VITA] Memory budget: used=%.2f MiB free_main=%.2f MiB free_cdram=%.2f MiB\n",
                      used_main, free_main, free_cdram);
        return;
    }

    SceKernelFreeMemorySizeInfo info{};
    info.size = sizeof(info);
    if (sceKernelGetFreeMemorySize(&info) >= 0) {
        sceClibPrintf("[VITA] Free memory: user=%.2f MiB cdram=%.2f MiB phycont=%.2f MiB\n",
                      info.size_user / 1048576.0,
                      info.size_cdram / 1048576.0,
                      info.size_phycont / 1048576.0);
    }
}

void vita_platform_init() {
    // Boost CPU/GPU/bus clocks to maximum retail frequencies
    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);

    sceClibPrintf("[VITA] Clocks: ARM=%d Bus=%d GPU=%d Xbar=%d MHz\n",
                  scePowerGetArmClockFrequency(),
                  scePowerGetBusClockFrequency(),
                  scePowerGetGpuClockFrequency(),
                  scePowerGetGpuXbarClockFrequency());

    // Ensure data and save directories exist on ux0:
    sceIoMkdir("ux0:/data", 0777);
    sceIoMkdir("ux0:/data/baldrforce", 0777);
    sceIoMkdir("ux0:/data/baldrforce/saves", 0777);

    // Redirect stdout/stderr to a log file for real-hardware diagnostics
    if (std::freopen("ux0:/data/baldrforce/boot.log", "w", stdout)) {
        std::setvbuf(stdout, nullptr, _IONBF, 0);
    }
    if (std::freopen("ux0:/data/baldrforce/boot_err.log", "w", stderr)) {
        std::setvbuf(stderr, nullptr, _IONBF, 0);
    }

    // Probe Vita hardware model
    int model = sceKernelGetModel();
    sceClibPrintf("[VITA] Hardware model: 0x%X\n", unsigned(model));
    vita_report_memory();
}

void* vita_alloc_guest_ram(size_t bytes, int* out_uid) {
    // Round up to 1 MiB alignment
    uint32_t aligned = static_cast<uint32_t>((bytes + (1u << 20) - 1u) & ~((1u << 20) - 1u));
    SceUID uid = sceKernelAllocMemBlock("bfe_ee_ram", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, aligned, nullptr);
    if (uid < 0) {
        // Fallback via kubridge kernel allocator if standard user partition is tight
        SceKernelAllocMemBlockKernelOpt opt{};
        opt.size = sizeof(opt);
        uid = kuKernelAllocMemBlock("bfe_ee_ram_ku", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, aligned, &opt);
    }
    if (uid < 0) {
        sceClibPrintf("[VITA] Failed to allocate guest EE RAM (%u bytes): 0x%08X\n",
                      aligned, unsigned(uid));
        if (out_uid) *out_uid = -1;
        return nullptr;
    }

    void* base = nullptr;
    if (sceKernelGetMemBlockBase(uid, &base) < 0 || !base) {
        sceKernelFreeMemBlock(uid);
        if (out_uid) *out_uid = -1;
        return nullptr;
    }
    std::memset(base, 0, bytes);
    if (out_uid) *out_uid = uid;
    sceClibPrintf("[VITA] Allocated PS2 EE Main RAM (%u MiB) at %p (uid=0x%08X)\n",
                  aligned >> 20, base, unsigned(uid));
    return base;
}

void vita_free_guest_ram(int uid) {
    if (uid >= 0) {
        sceKernelFreeMemBlock(uid);
    }
}

} // namespace bfe

#endif // __vita__
