// Non-stop memory reads and one-word writes over the discovery port (memory_read.cpp, spec/oxos_internal/52 §4.10). A PC reads the title's state while the
// title runs with the same address test as gdb's memory reads, and writes one aligned word of title memory, without stopping the title.
#pragma once
#include <oxos_sdk.h>

namespace memory_read {

// Discovery port queries (network DPC): "OXOS-MEM? ADDRESS LENGTH" reads up to 1,400 bytes, "OXOS-MEMW ADDRESS VALUE" writes one aligned word below
// 0x80000000 on a present, writable page. Writes the reply into Out (Size bytes) and returns its length; 0 for any other query.
uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size);

} // namespace memory_read
