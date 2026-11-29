// The kernel's network stack (spec/oxos_internal/31_upload_server.md §2): the shared stack (shared/network/network_stack.h), started with the kernel's memory,
// MAC address and clock (network.cpp). Boot-only: the File Manager's upload server uses it before the first title starts.
#pragma once
#include <runtime/types.h>
#include <network/network_stack.h>

// TCP connections at a time.
constexpr ULONG NET_TCP_CONNECTIONS = 4;

namespace xk::network {

// The shared stack's calls (PollNetwork, NetworkState, AcceptTcp, ...) and states, under network:: as before.
using namespace oxos::network;

bool StartNetwork(); // the stack with the kernel's memory (64 receive and 32 transmit buffers, NET_TCP_CONNECTIONS of 64 KB each way); false without memory
void StopNetwork();  // the card stopped (no more DMA), the stack's memory freed

} // namespace xk::network
