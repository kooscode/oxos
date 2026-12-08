// Remote pads (spec/oxos_internal/50 §8.4): original pad reports a PC sends through the debugger (oxos_gdb's OXOS-PAD, spec/oxos_internal/52 §4.7), for a
// title driven with nobody at the console. A player's remote pad plugs in that player's virtual controller like a real pad; with a real pad there too the two
// reports are merged. Reports come through the exported oxos_usb_remote_pad, from oxos_gdb's network DPC; a remote pad unplugs when none came for
// REMOTE_TIMEOUT_MS.
#pragma once
#include <oxos_sdk.h>

namespace remote_pad {

constexpr ULONG REMOTE_TIMEOUT_MS = 5000;

// A remote pad runs for the player (a report came within REMOTE_TIMEOUT_MS).
bool HasPad(ULONG Player);
// Report (20 bytes, an original pad report) with the player's remote pad merged in: digital buttons OR'd, analog buttons the larger, each stick the remote
// one when it is off centre. Real: Report holds the real pad's report; else it is the remote pad's alone. False when the player has no remote pad.
bool MergeReport(ULONG Player, UCHAR Report[20], bool Real);

} // namespace remote_pad
