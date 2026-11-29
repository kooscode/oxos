// The network card shared with a title (spec/oxos_internal/52 §6.1): while the debugger's network runs, the interface XDK titles' network library looks for
// in the processor block (KPRCB +0x24C, which titles reach through fs:[0x20]). A title that finds it never programs the card: it sends and receives whole
// Ethernet frames through it, with its own MAC address (the console's, bit 0 of the last byte clear), and the debugger keeps the card.
#pragma once
#include <oxos_sdk.h>

namespace title_network {

// Publishes the interface for this launch's title; TitleMac is the title's address (also the card's station address). Call after the network transport
// has started, before the title runs.
void Publish(const UCHAR TitleMac[6]);
// The title's frames (NETWORK_SETTINGS::TitleFrame): delivered to its receive callback when inside the transport's Service, dropped otherwise.
void FrameForTitle(const uint8_t *Frame, uint32_t Length, bool Group);
// Inside the transport's Service, after the poll: the title's sent frames completed, its "room again" callback.
void AfterPoll();
// The launch ends (before the title's own shutdown routines run): every frame it handed over is completed, the interface withdrawn; its methods do
// nothing from now on.
void Withdraw();
// A 3911/4361-era title asked for the card (method 0): the debugger's network has given it up for this launch.
bool CardReleased();
// What the title did with the card this launch, for the log: attached (method 2), frames handed to it and sent for it.
struct USE {
    bool Attached;
    ULONG FramesIn, FramesOut;
};
USE Use();

} // namespace title_network
