#pragma once

#include "cpu_context.h"
#include <cstdint>
#include <string>
#include <vector>

namespace bfe {

class GsState;
class Vif1Vu1;
class IInput;
class AudioMixer;
class DiscFs;
class AppUiController;
class TouchController;
enum class SceneMode : int;

struct HleConfig {
    std::string disc_root = "assets/disc";
    std::string save_root = "saves";
    uint64_t    max_vsync = 10;
    bool        trace_syscalls = false;
    bool        trace_hle = false;
    bool        auto_input = false;
    std::string dump_png_dir;
    uint64_t    dump_every = 30;
    GsState*    gs = nullptr;
    Vif1Vu1*    vif = nullptr;
    IInput*     input = nullptr;
    AudioMixer* audio = nullptr;
    DiscFs*     disc_fs = nullptr;
    AppUiController* ui = nullptr;
    TouchController* touch = nullptr;
};

struct HleStats {
    uint64_t vsync_count = 0;
    uint64_t syscall_count = 0;
    uint64_t hle_call_count = 0;
    std::vector<std::string> files_opened;
};

// Initialize HLE subsystems and register all PS2 SDK / H3D / CRI ADX hooks
void hle_init(const HleConfig& cfg);

// Access HLE runtime stats
const HleStats& hle_get_stats();

// Notify VSync event; captures PNG if configured and stops cleanly at max_vsync
void hle_notify_vsync(int extra_vsyncs = 0);

// Check if headless run reached target VSync count
bool hle_should_stop();

// Print summary of opened files, VSync count, and GS/VIF1 stats
void hle_print_summary();

// Expanded-column (64 tiles / 1024px) battle tilemap renderer replacing func_001c2038
void hle_battle_draw_map(CpuContext& ctx);

// Center battle "OPEN COMBAT" start banner & scrolling text bars in 848px widescreen
void hle_battle_open_combat_sprite(CpuContext& ctx);
void hle_battle_open_combat_create(CpuContext& ctx);

// Notify runtime that func_001c2038 is rendering a full-height (480px) battle map
// while in_battle == 0 (ADV embedded event battle), immediately engaging true widescreen.
void hle_notify_event_battle_map_drawn(EeMemory* mem);
bool hle_is_event_battle_active();

// Detect current game scene from guest EE memory (tracks ADV story continuity across
// transient script states like fade/wait/window-open/close so 16:9 never flickers to 4:3).
void detect_game_scene(EeMemory* mem, SceneMode& out_mode, bool& out_backlog);
void reset_scene_detector_state();

// Synchronize DisplayConfig & battle widescreen state immediately before the first DMA
// draw kick of a frame so scene transitions (e.g. closing menu/backlog) apply with 0-frame lag.
void hle_sync_display_config_before_draw(EeMemory* mem);

} // namespace bfe
