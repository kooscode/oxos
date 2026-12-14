// oxos_usb's own driver for the real USB0 (spec/oxos_internal/50 §7), polled from the virtual controller's frame DPC: hubs (an original controller is one,
// as is the 1.0 console's internal hub) and up to four pads, each its console port's player or, when that one has a pad, the next free one: original
// pads relayed as they are, wired Xbox One / Series (GIP), DualSense and wired Xbox 360 / XInput pads turned into original pad reports.
#pragma once
#include <oxos_sdk.h>

namespace real_usb {

constexpr ULONG PLAYERS = 4;

bool Start(volatile UCHAR *Registers, bool InternalHub); // the real controller reset and run on the extension's own page (Registers: its mapping);
                                                        // InternalHub: a 1.0 console, whose console ports are those of the hub on root port 1
void Stop();                                            // the controller reset, the page freed
void Poll();                                            // one step: the frame DPC calls it every millisecond
bool HasPad(ULONG Player);                              // a pad runs as the player
bool GetDukeReport(ULONG Player, UCHAR Report[20]);     // its state as an original pad report (neutral until its first input); false: no pad
void SetRumble(ULONG Player, USHORT Left, USHORT Right); // the original pad's two motors (left: the strong one), to the pad

} // namespace real_usb
