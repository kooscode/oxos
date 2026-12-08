// Remote pads (spec/oxos_internal/52 §4.7): "OXOS-PAD ..." on the discovery port sets a player's pad as a PC wants it, with nothing stopped, for titles
// driven with nobody at the console (XODK's `xodk pad`). The report goes to oxos_usb (spec/oxos_internal/50 §8.4), which plugs a virtual controller in
// for it in any title; without oxos_usb running the answer says so.
#pragma once
#include <oxos_sdk.h>

namespace remote_pad {

// A query on the discovery port: "OXOS-PAD port=N [off] [buttons=a+start+...] [a=0-255 ...] [lx=-32768-32767 ...]" answered in Out (Size bytes): the line
// "OXOS-PAD port=N ok", or "OXOS-PAD error ..." with the reason. 0 when Query is not one. From the network's DPC.
uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size);

} // namespace remote_pad
