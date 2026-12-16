// The console's memory outside the title (memory_info.cpp, spec/oxos_internal/52 §4.15): one line of figures in 4 KB pages for XODK's memory map, from the
// kernel's statistics and extension list and the rings this extension holds.
#pragma once
#include <oxos_sdk.h>

namespace memory_info {

// Discovery port query "OXOS-MEMORY?": writes the reply into Out (Size bytes) and returns its length; 0 for any other query.
uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size);

} // namespace memory_info
