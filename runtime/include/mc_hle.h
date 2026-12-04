#pragma once

#include "cpu_context.h"
#include <string>

namespace bfe {

// Initialize virtual PS2 Memory Card (backed by host directory, e.g. "saves")
void hle_mc_init(const std::string& save_root);

// Register all libmc HLE hooks (0x001fdea8..0x001ff4c8)
void hle_mc_register_hooks();

} // namespace bfe
