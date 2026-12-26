// The GPU's FIFO pointers, PGRAPH status and PFB tile/compression registers (nv2a_query.h, spec/oxos_internal/52 §4.16). Fixed read-only registers only;
// the NV2A is at 0xFD000000 (shared/screen_capture/display_registers.cpp, mapped by the kernel).
#include "nv2a_query.h"
#include "ring_access.h"
#include <screen_capture/screen_capture.h>

namespace nv2a_query {

using ring_access::CopyArguments;
using ring_access::TakeWord;

namespace {

constexpr ULONG TILES = 8;
constexpr ULONG TILE_BASE = 0x100240, TILE_STRIDE = 0x10; // NV_PFB_TILE, TLIMIT, TSIZE at +0, +4, +8 (16 bytes per tile)
constexpr ULONG ZCOMP_BASE = 0x100300, ZCOMP_OFFSET = 0x100324, PFB_CFG0 = 0x100200, PFB_CFG1 = 0x100204;
constexpr char QUERY[] = "OXOS-NV2A?";
constexpr ULONG QUERY_LENGTH = sizeof(QUERY) - 1;
constexpr char USAGE[] = "OXOS-NV2A error usage: OXOS-NV2A? [tiles]";

uint32_t Error(uint8_t *Out, uint32_t Size) {
    int n = snprintf((char *)Out, Size, "%s", USAGE);
    return n > 0 && (uint32_t)n < Size ? (uint32_t)n : 0;
}

} // namespace

uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size) {
    if (Length < QUERY_LENGTH || memcmp(Query, QUERY, QUERY_LENGTH) != 0 || (Length > QUERY_LENGTH && Query[QUERY_LENGTH] != ' '))
        return 0;
    bool tiles = false;
    if (Length > QUERY_LENGTH) {
        char text[32], word[16], junk[4];
        if (!CopyArguments(Query + QUERY_LENGTH, Length - QUERY_LENGTH, text, sizeof(text)))
            return Error(Out, Size);
        const char *at = text;
        if (!TakeWord(at, word, sizeof(word)) || strcasecmp(word, "tiles") != 0 || TakeWord(at, junk, sizeof(junk)))
            return Error(Out, Size);
        tiles = true;
    }
    oxos::screen_capture::GPU_STATE state;
    oxos::screen_capture::ReadGpuState(state);
    ULONG tscLow, tscHigh;
    __asm__ volatile("rdtsc" : "=a"(tscLow), "=d"(tscHigh));
    int n = snprintf((char *)Out, Size, "OXOS-NV2A tsc=%08lx%08lx put=%08lx get=%08lx status=%08lx idle=%lu", tscHigh, tscLow, state.Put, state.Get,
                     state.Status, state.Idle ? 1UL : 0UL);
    if (n <= 0 || (uint32_t)n >= Size)
        return 0;
    if (tiles) {
        for (ULONG i = 0; i < TILES; i++) {
            ULONG base = TILE_BASE + i * TILE_STRIDE;
            int m = snprintf((char *)Out + n, Size - (uint32_t)n, " tile%lu=%08lx,%08lx,%08lx", i, oxos::screen_capture::ReadGpuRegister(base),
                             oxos::screen_capture::ReadGpuRegister(base + 4), oxos::screen_capture::ReadGpuRegister(base + 8));
            if (m <= 0 || (uint32_t)(n + m) >= Size)
                return 0;
            n += m;
        }
        for (ULONG i = 0; i < TILES; i++) {
            int m = snprintf((char *)Out + n, Size - (uint32_t)n, " zcomp%lu=%08lx", i, oxos::screen_capture::ReadGpuRegister(ZCOMP_BASE + i * 4));
            if (m <= 0 || (uint32_t)(n + m) >= Size)
                return 0;
            n += m;
        }
        int m = snprintf((char *)Out + n, Size - (uint32_t)n, " zoffset=%08lx cfg0=%08lx cfg1=%08lx", oxos::screen_capture::ReadGpuRegister(ZCOMP_OFFSET),
                         oxos::screen_capture::ReadGpuRegister(PFB_CFG0), oxos::screen_capture::ReadGpuRegister(PFB_CFG1));
        if (m <= 0 || (uint32_t)(n + m) >= Size)
            return 0;
        n += m;
    }
    return (uint32_t)n;
}

} // namespace nv2a_query
