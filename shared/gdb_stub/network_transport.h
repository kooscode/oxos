// The GDB stub's network transport (spec/oxos_internal/52 §4): gdb connects over TCP to the console's debug address, through the network stack
// (shared/network) driving the network card polled, so it works with interrupts off, from a trap, as the stub requires (spec/oxos_internal/51 §4). The
// caller (oxos_gdb.xos) supplies the stack's memory and addresses; this file keeps what must outlive a launch in its STATE.
#pragma once
#include <gdb_stub/gdb_stub.h>
#include <network/network_stack.h>

namespace oxos::gdb_stub::network_transport {

// "NET2": STATE::Magic once the transport has run with this layout. NET2 (2026-12-04): Ip is only ever a DHCP lease; a NET1 state may hold a static
// address that static_ip no longer asks for, so it is not resumed (one DHCP request after the update).
constexpr uint32_t STATE_MAGIC = 0x3254454E;
constexpr uint32_t CONNECTIONS = 2;          // gdb's connection, and room for a new one while an old one has not ended yet

// What carries the connection from one launch to the next: kept by the caller in memory that survives quick reboots (the extension's state page).
struct STATE {
    uint32_t Magic;                                                      // STATE_MAGIC: the rest is valid
    uint8_t Ip[4];                                                       // DHCP's address, used again without DHCP at the next launch; else 0.0.0.0
    int32_t Connection;                                                  // gdb's connection (-1: none)
    alignas(4) uint8_t Tcp[network::TcpMemorySize(CONNECTIONS)]; // the connections' state
};

// Starts the stack with Settings (memory, MAC, port, name, static address), resuming State's connection and address when it has them. False when the stack
// could not start (bad settings).
bool Start(STATE &State, network::NETWORK_SETTINGS &Settings);
// Sends what is queued (bounded), keeps the address and the connection in State and stops the card: before the launch ends.
void Stop();
// The transport, for the debug port's RegisterTransport.
const OXOS_DEBUG_TRANSPORT &Transport();
// Deferred polling, for a title sharing the card (spec/oxos_internal/52 §6.1): its frames must reach it at DISPATCH_LEVEL, from a DPC. With a Request
// function (the caller's: queue its DPC), the transport polls the card only while gdb has the target stopped (the title is frozen then: its frames are
// dropped) and otherwise asks for the DPC, whose routine calls Service. Inside runs under the stack's lock, after the poll (the title's completions).
void SetServiceRequest(void (*Request)());
void Service(void (*Inside)());
// Ended is called when gdb's connection ends without the stub having closed it: the peer closed or reset it, or a new connection replaced it (from inside
// the transport, under the stack's lock: it may only take note).
void SetConnectionEnded(void (*Ended)());
// The bytes a write takes now without waiting (0 without a connection, or while the stack is in use): debug text that does not fit is dropped.
uint32_t Room();
// gdb's address as text ("" without a connection).
void PeerAddressText(char *Text, size_t Size);
bool InService();  // Service is running: calls from inside it (the title's, from its callbacks) use the stack under Service's lock
bool LockStack();  // the stack for a caller outside Service (a title's thread); false while someone else has it
void UnlockStack();
// The debug address as text ("" until there is one).
void AddressText(char *Text, size_t Size);
// A millisecond clock from the ACPI PM timer, which runs with interrupts off (for NETWORK_SETTINGS::Milliseconds).
uint32_t Milliseconds();

} // namespace oxos::gdb_stub::network_transport
