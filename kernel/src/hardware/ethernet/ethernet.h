// The network card (MCPX nForce Ethernet): the PHY exports titles call (phy.cpp). The card's driver is the network stack's (shared/network/network_card.h and
// card.cpp, also built into the 2BL's netboot).
#pragma once
#include <runtime/types.h>

// The Ethernet PHY over the card's MII management interface (phy.cpp).
XBAPI NTSTATUS NTAPI PhyInitialize(BOOLEAN ForceReset, PVOID Parameter2);
XBAPI ULONG NTAPI PhyGetLinkState(BOOLEAN Verify);
