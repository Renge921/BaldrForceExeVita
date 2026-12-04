#pragma once

#include <cstddef>
#include <cstdint>

namespace bfe {

#if defined(__vita__)
void  vita_platform_init();
void  vita_report_memory();
void* vita_alloc_guest_ram(size_t bytes, int* out_uid);
void  vita_free_guest_ram(int uid);
#endif

} // namespace bfe
