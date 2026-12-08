// The network stack (spec/oxos_internal/31_upload_server.md §2): the network card polled (card.cpp, on network_card.h), IPv4 with ARP, ping and DHCP
// (ip.cpp), and a small TCP server (tcp.cpp). Everything runs in the caller's thread: PollNetwork handles what has arrived and what is due. It allocates
// nothing and makes no kernel call: the caller passes its memory, its MAC address and a clock (NETWORK_SETTINGS). Built into the kernel (boot-only: the File
// Manager's upload server, before the first title) and into kernel extensions.
#pragma once
#include <c_library.h>

namespace oxos::network {

enum NETWORK_STATE : uint32_t {
    NetNoLink, // no cable, or no link partner yet
    NetAsking, // the link is up; DHCP is asking for an address
    NetLeased, // an address from DHCP
    NetFixed,  // no DHCP answer within 30 s: the fixed address
    NetTaken,  // someone else reprogrammed the card (a title's own driver): the stack leaves it alone until StopNetwork
};

// What the stack runs with. The memory stays the caller's: the stack uses it from StartNetwork until StopNetwork.
struct NETWORK_SETTINGS {
    uint8_t Mac[6];               // the station address
    uint8_t FixedIp[4];           // the address used when DHCP does not answer within 30 s
    uint16_t TcpPort;             // the TCP server's port
    const char *HostName;         // DHCP's host name option (up to 63 characters)
    uint32_t (*Milliseconds)();   // a millisecond clock
    uint8_t *Descriptors;         // one 4 KB page, uncached: the card's receive then transmit descriptors
    uint32_t DescriptorsPhysical; // its physical address
    uint8_t *Frames;              // (ReceiveCount + TransmitCount) * NIC_BUFFER bytes, physically contiguous: the frame buffers
    uint32_t FramesPhysical;      // their physical address
    uint32_t ReceiveCount;        // receive descriptors (and buffers), at most 256
    uint32_t TransmitCount;       // transmit descriptors (and buffers), at most 256
    uint8_t *Tcp;                 // TcpMemorySize(TcpConnections) bytes: the connections' state (it may outlive the stack: Resume)
    uint8_t *TcpBuffers;          // TcpConnections * (TcpReceiveSize + TcpSendSize) bytes: their buffers
    uint32_t TcpConnections;      // connections at a time
    uint32_t TcpReceiveSize;      // each connection's receive buffer, at most 0xFFFF (the window's limit without scaling)
    uint32_t TcpSendSize;         // each connection's send buffer
    uint32_t TcpIdleMs;           // a connection with nothing heard for this long is reset; 0: never
    uint8_t KnownIp[4];           // not 0.0.0.0: this address from the start, without DHCP (a static address, or the one a resumed stack had)
    bool Resume;                  // Tcp holds the connections of an earlier start (with all their data sent): they carry on, their buffers emptied
    // A title sharing the card (spec/oxos_internal/52 §6.1): with TitleFrame set, the card's station address is TitleMac; frames to TitleMac go to
    // TitleFrame alone, broadcast and multicast frames to TitleFrame and the stack, frames to Mac to the stack alone, others nowhere.
    uint8_t TitleMac[6];
    void (*TitleFrame)(const uint8_t *Frame, uint32_t Length, bool Group); // a whole frame (header included); Group: broadcast or multicast
    // A query on UDP QueryPort (sent to our address or to 255.255.255.255): AnswerQuery writes the answer into Answer (up to Size bytes) and returns its
    // length, 0 for none; the answer goes back to the sender's address and port (oxos_gdb's discovery, spec/oxos_internal/52 §4.5). Null: no queries.
    uint16_t QueryPort;
    uint32_t (*AnswerQuery)(const uint8_t *Query, uint32_t Length, uint8_t *Answer, uint32_t Size);
};

// The bytes NETWORK_SETTINGS::Tcp needs for Connections connections: TCP_CONNECTION_SIZE each, a fixed size so callers can keep them in a structure of
// their own (a kernel extension's state page).
constexpr size_t TCP_CONNECTION_SIZE = 96;
constexpr size_t TcpMemorySize(uint32_t Connections) {
    return Connections * TCP_CONNECTION_SIZE;
}

bool StartNetwork(const NETWORK_SETTINGS &Settings); // starts the card when there is a link (else PollNetwork tries again); false with bad settings
void StopNetwork();                                  // the card stopped (no more DMA into the caller's memory), the connections dropped
bool PollNetwork();                                  // received frames, retransmissions, DHCP, the link: call often; true when frames arrived
NETWORK_STATE NetworkState();
void IpAddressText(char *Text, size_t Size); // "192.168.1.91" ("" without an address)
bool GetIpAddress(uint8_t Ip[4]);            // the address, when there is one

// --- Frames of a title sharing the card (NETWORK_SETTINGS::TitleFrame)

bool CanSendRawFrame();                                // a transmit buffer is free now
bool SendRawFrame(const void *Frame, uint32_t Length); // a whole Ethernet frame (header filled in, at most 1514 bytes), copied; false: no buffer free
uint32_t RawFramesInFlight();                          // frames handed to the card it has not sent yet
void SetTitleMac(const uint8_t Mac[6]);                // a new station address for the title
// Extensions only (the kernel's stack never swaps): the card restarted on other frame buffers (NETWORK_SETTINGS::Frames), the link, address and connections
// kept; the old buffers are the caller's to free once this returns (the card no longer uses them), the new ones stay the stack's even when it returns false
// (no link within 2 s: PollNetwork starts the card on them later).
bool ReplaceFrameBuffers(uint8_t *Frames, uint32_t FramesPhysical, uint32_t ReceiveCount, uint32_t TransmitCount);

// --- TCP (tcp.cpp): a server on NETWORK_SETTINGS::TcpPort. A connection is named by an id that stays unique after the connection ends, so a stale id is
// refused rather than reaching a new one.

int32_t AcceptTcp();                                        // a connection established since the last call, else -1
bool IsTcpOpen(int32_t Id);                                 // still connected (not reset or closed)
uint32_t ReceiveTcp(int32_t Id, void *Buffer, uint32_t Size); // bytes received so far, up to Size
bool TcpPeerClosed(int32_t Id);                             // the peer has sent everything (FIN) and it has been read
bool GetTcpPeerAddress(int32_t Id, uint8_t Ip[4]);          // the peer's address, while the connection is open
uint32_t SendTcp(int32_t Id, const void *Data, uint32_t Size); // bytes queued (fewer while the send buffer is full)
bool TcpAllSent(int32_t Id);                                // everything queued has been acknowledged
void CloseTcp(int32_t Id);                                  // FIN after the queued data; the connection then ends

} // namespace oxos::network
