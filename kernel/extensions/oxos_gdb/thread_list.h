// Thread list over the discovery port (thread_list.cpp, spec/oxos_internal/52 §4.12): each running thread with its state, priority, context switches,
// kernel time, wait reason, start routine and stack, while the title runs.
#pragma once
#include <oxos_sdk.h>

namespace thread_list {

// The kernel's debug port, from extension start: ListThreads, DescribeThread and IsAddressValid.
void Start(const OXOS_DEBUG_PORT &Port);
// Discovery port query "OXOS-THREADS? [FROM]" (FROM: the first thread wanted, default 0). Writes the reply into Out (Size bytes) and returns its length;
// 0 for any other query.
uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size);

} // namespace thread_list
