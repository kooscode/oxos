// The GPU's FIFO pointers, PGRAPH status and (with `tiles`) the PFB tile and compression registers, read over the discovery port while the title runs
// (nv2a_query.cpp, spec/oxos_internal/52 §4.16).
#pragma once
#include <oxos_sdk.h>

namespace nv2a_query {

// Discovery port query "OXOS-NV2A? [tiles]". Writes the reply into Out (Size bytes) and returns its length; 0 for any other query.
uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size);

} // namespace nv2a_query
