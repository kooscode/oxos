// The network stack's internal interface between its files (shared/network/): card.cpp (the card's rings and frames), ip.cpp (Ethernet, ARP, IPv4, ICMP,
// DHCP) and tcp.cpp (TCP). spec/oxos_internal/31_upload_server.md §2.
#pragma once
#include <network/network_stack.h>
#include <network/network_card.h>

constexpr uint32_t NET_FRAME = 1514;             // the largest Ethernet frame (no FCS)
constexpr uint32_t NET_IP_HEADER = 20;           // no options
constexpr uint32_t NET_IP_PAYLOAD = NET_FRAME - 14 - NET_IP_HEADER;
constexpr uint8_t NET_ICMP = 1, NET_TCP = 6, NET_UDP = 17;

namespace oxos::network {

// Big-endian fields.
inline uint16_t LoadBigEndian16(const uint8_t *p) {
    return (uint16_t)(p[0] << 8 | p[1]);
}

inline uint32_t LoadBigEndian32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

inline void StoreBigEndian16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

inline void StoreBigEndian32(uint8_t *p, uint32_t v) {
    StoreBigEndian16(p, (uint16_t)(v >> 16));
    StoreBigEndian16(p + 2, (uint16_t)v);
}

extern NETWORK_SETTINGS Settings; // StartNetwork's (ip.cpp)

// --- card.cpp: frames in and out, polled. Each received frame goes to FrameReceived.

bool StartCard(uint32_t LinkWait); // rings filled, card started; false without a link within LinkWait us
void StopCard();
uint8_t *NextFrameBuffer(bool Wait = true); // the next transmit buffer to build a frame in; null while busy (after up to 2 ms with Wait)
void SendFrame(uint32_t Length); // sends the frame built in it
uint32_t ReceiveFrames();        // each received frame to FrameReceived; how many
bool IsCardOurs();               // the card still uses the stack's rings (no one else has set it up since StartCard)

// --- ip.cpp

extern uint8_t IpAddress[4];                        // our address (zeros until DHCP or the fixed address)
void FrameReceived(const uint8_t *Frame, uint32_t Length);
// The one's complement sum of Length bytes, added to Sum (not yet folded or inverted).
uint32_t Checksum(const uint8_t *Data, uint32_t Length, uint32_t Sum);
uint16_t FoldChecksum(uint32_t Sum); // folded and inverted: the checksum field
// An IPv4 packet, built in a transmit buffer: IpPayload gives the place for its payload (NET_IP_PAYLOAD bytes; null while the card is busy), then SendIp adds
// the headers and sends it.
uint8_t *IpPayload();
void SendIp(const uint8_t *DestinationMac, const uint8_t *DestinationIp, uint8_t Protocol, uint32_t Length, uint8_t TimeToLive = 64);

// --- mdns.cpp

// A UDP datagram to port 5353 (multicast 224.0.0.251, or to our address): questions for Settings.HostName + ".local" get our address.
void MdnsReceived(const uint8_t *SourceMac, const uint8_t *SourceIp, uint16_t SourcePort, const uint8_t *Message, uint32_t Length);

// --- tcp.cpp

bool StartTcp(); // the connections, in Settings.Tcp
void StopTcp();
void TcpReceived(const uint8_t *SourceMac, const uint8_t *SourceIp, const uint8_t *Segment, uint32_t Length);
void PollTcp();  // what is due: data to send, retransmissions, time-outs

} // namespace oxos::network
