#include "cpu_context.h"
#include "memory.h"
#include "disc_fs.h"
#include "app_config.h"
#include "weapon_chart.h"
#include "gs_state.h"
#include "vif1_vu1.h"
#include "renderer.h"
#include "png_writer.h"
#include "input.h"
#include "touch_controller.h"
#include "audio_mixer.h"
#include "recomp_runtime.h"
#include "hle.h"
#if defined(__vita__)
#include "../vita/vita_platform.h"
#include <psp2/kernel/processmgr.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);

#if defined(__vita__)
    bfe::vita_platform_init();
    bool info_only = false;
    bool run_game = true;
    bool headless = false;
    std::string renderer_mode = "gxm";
    std::string dump_wav_path;
    int out_width = 960;
    int out_height = 544;
    std::string elf_path = "ux0:/data/baldrforce/SLPM_659.04";
    bfe::HleConfig hle_cfg;
    hle_cfg.disc_root = "ux0:/data/baldrforce";
    hle_cfg.save_root = "ux0:/data/baldrforce/saves";
    hle_cfg.max_vsync = 0; // Unlimited on Vita
#else
    bool info_only = false;
    bool run_game = false;
    bool headless = true;
    std::string renderer_mode = "auto";
    std::string dump_wav_path;
    int out_width = 0;
    int out_height = 0;
    std::string elf_path = "assets/disc/SLPM_659.04";
    bfe::HleConfig hle_cfg;
#endif

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--info") == 0) {
            info_only = true;
        } else if (std::strcmp(argv[i], "--run") == 0) {
            run_game = true;
        } else if (std::strcmp(argv[i], "--window") == 0) {
            headless = false;
        } else if (std::strcmp(argv[i], "--native-res") == 0) {
            out_width = 960;
            out_height = 544;
        } else if (std::strcmp(argv[i], "--renderer") == 0 && i + 1 < argc) {
            renderer_mode = argv[++i];
        } else if (std::strcmp(argv[i], "--elf") == 0 && i + 1 < argc) {
            elf_path = argv[++i];
        } else if (std::strcmp(argv[i], "--disc") == 0 && i + 1 < argc) {
            hle_cfg.disc_root = argv[++i];
        } else if (std::strcmp(argv[i], "--save-dir") == 0 && i + 1 < argc) {
            hle_cfg.save_root = argv[++i];
        } else if (std::strcmp(argv[i], "--auto-input") == 0) {
            hle_cfg.auto_input = true;
        } else if (std::strcmp(argv[i], "--max-vsync") == 0 && i + 1 < argc) {
            hle_cfg.max_vsync = std::strtoull(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--dump-png") == 0 && i + 1 < argc) {
            hle_cfg.dump_png_dir = argv[++i];
        } else if (std::strcmp(argv[i], "--dump-every") == 0 && i + 1 < argc) {
            hle_cfg.dump_every = std::strtoull(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--dump-wav") == 0 && i + 1 < argc) {
            dump_wav_path = argv[++i];
        } else if (std::strcmp(argv[i], "--trace-syscalls") == 0) {
            hle_cfg.trace_syscalls = true;
        } else if (std::strcmp(argv[i], "--trace-hle") == 0) {
            hle_cfg.trace_hle = true;
        }
    }

    bfe::EeMemory mem;
    bfe::CpuContext ctx;
    ctx.reset();
    ctx.mem = &mem;

    size_t n_funcs = bfe::recomp_func_count();
    auto entry_fn = bfe::lookup_recomp_func(0x00100134u);
    auto main_fn  = bfe::lookup_recomp_func(0x00100590u);

#if defined(__vita__)
    std::printf("BALDR FORCE EXE Static Recompilation Runtime (PS Vita)\n");
#else
    std::printf("BALDR FORCE EXE Static Recompilation Runtime (Linux Host)\n");
#endif
    std::printf("  Recompiled functions registered : %lu\n", static_cast<unsigned long>(n_funcs));
    std::printf("  Entry (_start @ 0x00100134)     : %s\n", entry_fn ? "FOUND" : "MISSING");
    std::printf("  Main  (main   @ 0x00100590)     : %s\n", main_fn  ? "FOUND" : "MISSING");

    if (info_only || !run_game) {
        return (n_funcs > 0 && entry_fn && main_fn) ? 0 : 1;
    }

    // Initialize renderer via IRenderer abstraction
    std::unique_ptr<bfe::IRenderer> renderer;
#if defined(BFE_ENABLE_GXM) && BFE_ENABLE_GXM
    if (renderer_mode == "gxm" || renderer_mode == "auto") {
        renderer.reset(bfe::create_gxm_renderer());
        if (!renderer->init(640, 448, headless)) {
            std::printf("[GFX] GXM backend unavailable; falling back to SoftwareRenderer.\n");
            renderer.reset();
        }
    }
#endif
#if defined(BFE_ENABLE_GL) && BFE_ENABLE_GL
    if (!renderer && (renderer_mode == "gl" || (renderer_mode == "auto" && !headless))) {
        renderer.reset(bfe::create_gl_renderer());
        int gl_w = (out_width > 0) ? out_width : 960;
        int gl_h = (out_height > 0) ? out_height : 544;
        if (!renderer->init(gl_w, gl_h, headless)) {
            std::printf("[GFX] OpenGL backend unavailable; falling back to SoftwareRenderer.\n");
            renderer.reset();
        }
    }
#endif
    if (!renderer) {
        if (renderer_mode == "null") {
            renderer.reset(bfe::create_null_renderer());
        } else {
            renderer.reset(bfe::create_software_renderer());
        }
        int sw_w = (out_width > 0) ? out_width : 640;
        int sw_h = (out_height > 0) ? out_height : 448;
        renderer->init(sw_w, sw_h, headless);
    }
    std::printf("[GFX] Active IRenderer backend: %s (headless=%d)\n",
                renderer->backend_name(), headless ? 1 : 0);

    // Initialize UI controller (config.ini persistence, overlay menu, ADV 4:3/16:9, battle 16:9) & touch
    bfe::AppUiController ui_ctrl;
    bfe::TouchController touch_ctrl;
#if defined(__vita__)
    ui_ctrl.init("ux0:/data/baldrforce/config.ini", "ux0:/data/baldrforce/wallpaper.png");
#else
    ui_ctrl.init(hle_cfg.save_root + "/config.ini", "assets/wallpaper.png");
#endif
    {
        int wp_w = 0, wp_h = 0;
        std::vector<uint32_t> wp_rgba;
        if (!ui_ctrl.config().wallpaper_path.empty() &&
            bfe::read_rgba8_png(ui_ctrl.config().wallpaper_path, wp_w, wp_h, wp_rgba)) {
            std::printf("[GFX] Loaded custom wallpaper: %s (%dx%d)\n",
                        ui_ctrl.config().wallpaper_path.c_str(), wp_w, wp_h);
        } else {
            wp_w = 960;
            wp_h = 544;
            bfe::generate_default_wallpaper(wp_w, wp_h, wp_rgba);
            std::printf("[GFX] Generated default cyber-grid wallpaper (%dx%d)\n", wp_w, wp_h);
        }
        renderer->set_wallpaper(wp_w, wp_h, wp_rgba.data());
        renderer->set_display_config(ui_ctrl.display_config(), ui_ctrl.config());
    }

    // Initialize input via IInput abstraction
    std::unique_ptr<bfe::IInput> input;
#if defined(__vita__)
    input.reset(bfe::create_vita_input());
    if (!input->init()) input.reset();
#elif defined(BFE_ENABLE_GL) && BFE_ENABLE_GL
    if (!headless) {
        input.reset(bfe::create_sdl_input());
        if (!input->init()) input.reset();
    }
#endif
    if (!input) {
        input.reset(bfe::create_null_input());
        input->init();
    }
    std::printf("[INPUT] Active IInput backend: %s\n", input->backend_name());

    bfe::AudioMixer audio;
    audio.init(!headless, dump_wav_path);

    bfe::GsState gs;
    gs.set_renderer(renderer.get());

    bfe::Vif1Vu1 vif;
    vif.attach(&mem, &gs);
    vif.start_async_worker();
    mem.attach_graphics(&gs, &vif);

    bfe::DiscFs disc_fs;
    if (!disc_fs.mount(hle_cfg.disc_root)) {
#if !defined(__vita__)
        // Convenience fallback: allow placing an .iso directly under assets/
        if (hle_cfg.disc_root == "assets/disc") {
            disc_fs.mount("assets");
        }
#endif
    }

    hle_cfg.gs = &gs;
    hle_cfg.vif = &vif;
    hle_cfg.input = input.get();
    hle_cfg.audio = &audio;
    hle_cfg.disc_fs = &disc_fs;
    hle_cfg.ui = &ui_ctrl;
    hle_cfg.touch = &touch_ctrl;

    uint32_t entry_addr = 0;
    bool elf_loaded = false;
    {
        std::vector<uint8_t> elf_bytes;
        if (disc_fs.read_all("SLPM_659.04", elf_bytes)) {
            std::string src_label = disc_fs.has_iso()
                ? (disc_fs.iso_path() + "::SLPM_659.04")
                : (hle_cfg.disc_root + "/SLPM_659.04");
            elf_loaded = mem.load_elf_memory(elf_bytes.data(), elf_bytes.size(), src_label, &entry_addr);
        }
    }
    if (!elf_loaded && !elf_path.empty()) {
        elf_loaded = mem.load_elf(elf_path, &entry_addr);
    }
    if (!elf_loaded) {
        std::fprintf(stderr, "[FATAL] Failed to load SLPM_659.04 from '%s' (ISO or extracted files).\n",
                     hle_cfg.disc_root.c_str());
        return 1;
    }

    bfe::init_weapon_chart_assets(&disc_fs, &mem);
    bfe::hle_init(hle_cfg);

    auto start_fn = bfe::lookup_recomp_func(entry_addr);
    if (!start_fn) {
        std::fprintf(stderr, "[FATAL] Entry point 0x%08X not in function table\n", entry_addr);
        return 1;
    }

    std::printf("[BOOT] Entering _start @ 0x%08X (max_vsync=%llu)...\n",
                entry_addr, static_cast<unsigned long long>(hle_cfg.max_vsync));
    start_fn(ctx);

    bfe::hle_print_summary();
    audio.shutdown();
    renderer->shutdown();
#if defined(__vita__)
    sceKernelExitProcess(0);
#endif
    return 0;
}
