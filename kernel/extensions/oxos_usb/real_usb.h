// oxos_usb's own driver for the real USB0 (spec/oxos_internal/50 §7), polled from the virtual controller's frame DPC: hubs (an original controller is one,
// as is the 1.0 console's internal hub) and a pad on each console port: original pads relayed as they are, wired Xbox One / Series (GIP),
// Xbox 360 / XInput and DualSense pads turned into original pad reports; and memory units, whose transfers it relays for the title.
#pragma once
#include <oxos_sdk.h>

namespace real_usb {

constexpr ULONG PLAYERS = 4;
constexpr ULONG UNITS = PLAYERS * 2;     // memory units: player * 2 + slot
constexpr ULONG UNIT_DATA_MAX = 96;      // the most a control request to a unit returns (a storage device's configuration: 32 to 85 bytes)
constexpr ULONG CC_STALL = 4, CC_NOT_RESPONDING = 5; // OHCI condition codes a request to a unit ends with
constexpr ULONG CC_RUNNING = 0xFF;       // no condition code: the request has not ended

bool Start(volatile UCHAR *Registers, bool InternalHub); // the real controller reset and run on the extension's own page (Registers: its mapping);
                                                        // InternalHub: a 1.0 console, whose console ports are those of the hub on root port 1
void Stop();                                            // the controller reset, the page freed
void Poll();                                            // one step: the frame DPC calls it every millisecond
bool HasPad(ULONG Player);                              // a pad runs on the player's console port
bool GetDukeReport(ULONG Player, UCHAR Report[20]);     // its state as an original pad report (neutral until its first input); false: no pad
void SetRumble(ULONG Player, USHORT Left, USHORT Right); // the original pad's two motors (left: the strong one), to the pad

// Memory units (spec/oxos_internal/50 §7.1). The virtual controller calls these from its frame with interrupts off.
bool HasUnit(ULONG Unit, bool &Direct);                       // the unit is plugged in; Direct: straight on the console port, else in the controller's slot
void StartUnitRequest(ULONG Unit, const UCHAR Setup[8]);      // the title's control request (no data to the unit) goes to it
void CancelUnitRequest(ULONG Unit);                           // the title gave it up
void ResetUnit(ULONG Unit);                                   // the title reset the unit's port: its transfers given up, the real port reset too if it was used
ULONG UnitRequestResult(ULONG Unit, const UCHAR *&Data, ULONG &Length); // its condition code, 0 with what it returned; CC_RUNNING before
// One of the title's bulk endpoints to the unit: Ed, its ED's four dwords (HeadP changed as TDs end), DoneQueue: the title's done queue, added to.
void ServeUnitPipe(ULONG Unit, ULONG *Ed, ULONG &DoneQueue);
void EndUnitFrame();                                          // after the bulk list: endpoints no longer in it are taken back
void CancelUnit(ULONG Unit);                                  // the unit's bulk transfers given up; the title's memory is not touched any more

} // namespace real_usb
