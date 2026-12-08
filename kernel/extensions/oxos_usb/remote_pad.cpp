// Remote pads (remote_pad.h, spec/oxos_internal/50 §8.4).
#include "remote_pad.h"

namespace remote_pad {

namespace {

constexpr ULONG PLAYERS = 4;
constexpr ULONG REPORT_BYTES = 20;

UCHAR Reports[PLAYERS][REPORT_BYTES]; // each player's last remote report
volatile ULONG ReceivedAt[PLAYERS];   // KeTickCount when it came, 0: none (or unplugged)

ULONG DisableInterrupts() {
    ULONG flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags)::"memory");
    return flags;
}

void RestoreInterrupts(ULONG Flags) {
    __asm__ volatile("pushl %0; popfl" ::"r"(Flags) : "memory", "cc");
}

} // namespace

bool HasPad(ULONG Player) {
    ULONG at = ReceivedAt[Player];
    return at && KeTickCount - at < REMOTE_TIMEOUT_MS;
}

bool MergeReport(ULONG Player, UCHAR Report[20], bool Real) {
    if (!HasPad(Player))
        return false;
    ULONG flags = DisableInterrupts();
    const UCHAR *remote = Reports[Player];
    if (!Real) {
        memcpy(Report, remote, REPORT_BYTES);
    } else {
        Report[2] |= remote[2];
        for (ULONG i = 4; i < 12; i++) {
            if (remote[i] > Report[i])
                Report[i] = remote[i];
        }
        for (ULONG i = 12; i < REPORT_BYTES; i += 4) { // a stick's X and Y together
            if (remote[i] | remote[i + 1] | remote[i + 2] | remote[i + 3])
                memcpy(Report + i, remote + i, 4);
        }
    }
    RestoreInterrupts(flags);
    return true;
}

} // namespace remote_pad

// For oxos_gdb (found in this image's export table): Player 0-3; Report an original pad report (20 bytes, its first two bytes 0x00 0x14), or null to
// unplug the player's remote pad at once. Any IRQL. FALSE for a bad player.
extern "C" __declspec(dllexport) BOOLEAN oxos_usb_remote_pad(ULONG Player, const UCHAR *Report) {
    using namespace remote_pad;
    if (Player >= PLAYERS)
        return FALSE;
    ULONG flags = DisableInterrupts();
    if (Report) {
        memcpy(Reports[Player], Report, REPORT_BYTES);
        Reports[Player][0] = 0x00;
        Reports[Player][1] = REPORT_BYTES;
        ULONG now = KeTickCount;
        ReceivedAt[Player] = now ? now : 1;
    } else {
        ReceivedAt[Player] = 0;
    }
    RestoreInterrupts(flags);
    return TRUE;
}
