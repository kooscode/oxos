// Ethernet, ARP, IPv4, ICMP echo and DHCP for the network stack, and its entry points (spec/oxos_internal/31_upload_server.md §2).
//
// Only what a server on the local network needs: ARP answers requests for our address (we never ask: every reply goes to the MAC address the request came from,
// a router's for a browser on another subnet), IPv4 without options or fragments, ping, and a DHCP client without renewals (the server runs for minutes).
#include <network/network_internal.h>

#if defined(OXOS_KERNEL) && defined(_WIN32) // the kernel: boot-only code (card.cpp)
#pragma code_seg(".xkb")
#pragma const_seg(".xka$y")
#endif

namespace oxos::network {

constexpr uint16_t ETHERTYPE_IP = 0x0800, ETHERTYPE_ARP = 0x0806;
constexpr uint16_t DHCP_SERVER_PORT = 67, DHCP_CLIENT_PORT = 68;
constexpr uint8_t DHCP_DISCOVER = 1, DHCP_OFFER = 2, DHCP_REQUEST = 3, DHCP_ACK = 5, DHCP_NAK = 6;
constexpr uint32_t DHCP_RETRY_MS = 4000, DHCP_GIVE_UP_MS = 30000;
constexpr uint32_t LINK_CHECK_MS = 2000;

static const uint8_t BroadcastMac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static const uint8_t BroadcastIp[4] = {255, 255, 255, 255};

// A query on Settings.QueryPort (Datagram: the UDP header and its data): Settings.AnswerQuery's answer back to the sender, from the same port.
static void QueryReceived(const uint8_t *SourceMac, const uint8_t *SourceIp, const uint8_t *Datagram, uint32_t Length) {
    uint8_t *u = IpPayload();
    if (!u)
        return;
    uint32_t n = Settings.AnswerQuery(Datagram + 8, Length - 8, u + 8, NET_IP_PAYLOAD - 8);
    if (!n)
        return;
    StoreBigEndian16(u, Settings.QueryPort);
    StoreBigEndian16(u + 2, LoadBigEndian16(Datagram));
    StoreBigEndian16(u + 4, (uint16_t)(8 + n));
    StoreBigEndian16(u + 6, 0); // no UDP checksum
    SendIp(SourceMac, SourceIp, NET_UDP, 8 + n);
}
NETWORK_SETTINGS Settings;
uint8_t IpAddress[4];
static NETWORK_STATE AddressState;
static uint8_t *BuildingFrame; // the transmit buffer the packet being built is in (IpPayload, SendIp)
static uint16_t NextIpId;      // the IP identification of the next packet

// DHCP: the transaction, the offered address and its server, what was last sent and when.
static uint32_t DhcpXid;
static uint8_t OfferedIp[4], DhcpServer[4];
static uint8_t DhcpSent;              // DHCP_DISCOVER or DHCP_REQUEST
static uint32_t DhcpSentMs, DhcpStartMs, LinkCheckMs;

// The stack has an address (from DHCP, the fixed one, or a known one).
static bool HasAddress() {
    return AddressState == NetLeased || AddressState == NetFixed;
}

// --- Checksums and sending

uint32_t Checksum(const uint8_t *Data, uint32_t Length, uint32_t Sum) {
    for (uint32_t i = 0; i + 1 < Length; i += 2)
        Sum += (uint32_t)Data[i] << 8 | Data[i + 1];
    if (Length & 1)
        Sum += (uint32_t)Data[Length - 1] << 8;
    return Sum;
}

uint16_t FoldChecksum(uint32_t Sum) {
    while (Sum >> 16)
        Sum = (Sum & 0xFFFF) + (Sum >> 16);
    return (uint16_t)~Sum;
}

uint8_t *IpPayload() {
    BuildingFrame = NextFrameBuffer();
    return BuildingFrame ? BuildingFrame + 14 + NET_IP_HEADER : nullptr;
}

void SendIp(const uint8_t *DestinationMac, const uint8_t *DestinationIp, uint8_t Protocol, uint32_t Length, uint8_t TimeToLive) {
    uint8_t *e = BuildingFrame, *h = BuildingFrame + 14;
    memcpy(e, DestinationMac, 6);
    memcpy(e + 6, Settings.Mac, 6);
    StoreBigEndian16(e + 12, ETHERTYPE_IP);
    memset(h, 0, NET_IP_HEADER);
    h[0] = 0x45; // IPv4, 20-byte header
    StoreBigEndian16(h + 2, (uint16_t)(NET_IP_HEADER + Length));
    StoreBigEndian16(h + 4, NextIpId++);
    StoreBigEndian16(h + 6, 0x4000); // don't fragment
    h[8] = TimeToLive;
    h[9] = Protocol;
    memcpy(h + 12, IpAddress, 4);
    memcpy(h + 16, DestinationIp, 4);
    StoreBigEndian16(h + 10, FoldChecksum(Checksum(h, NET_IP_HEADER, 0)));
    SendFrame(14 + NET_IP_HEADER + Length);
}

// --- ARP: a request for our address gets a reply

static void ArpReceived(const uint8_t *a, uint32_t Length) {
    bool request = Length >= 28 && LoadBigEndian16(a) == 1 && LoadBigEndian16(a + 2) == ETHERTYPE_IP && a[4] == 6 && a[5] == 4 && LoadBigEndian16(a + 6) == 1;
    if (!request || !HasAddress() || memcmp(a + 24, IpAddress, 4) != 0)
        return;
    uint8_t *reply = NextFrameBuffer();
    if (!reply)
        return;
    memcpy(reply, a + 8, 6); // to the asker
    memcpy(reply + 6, Settings.Mac, 6);
    StoreBigEndian16(reply + 12, ETHERTYPE_ARP);
    uint8_t *r = reply + 14;
    memcpy(r, a, 6);     // hardware and protocol types and sizes, as asked
    StoreBigEndian16(r + 6, 2); // reply
    memcpy(r + 8, Settings.Mac, 6);
    memcpy(r + 14, IpAddress, 4);
    memcpy(r + 18, a + 8, 10); // the asker's MAC and IP address
    SendFrame(14 + 28);
}

// --- ICMP: an echo request gets its echo reply

static void IcmpReceived(const uint8_t *SourceMac, const uint8_t *SourceIp, const uint8_t *m, uint32_t Length) {
    if (Length < 8 || m[0] != 8 || Length > NET_IP_PAYLOAD || FoldChecksum(Checksum(m, Length, 0)))
        return;
    uint8_t *r = IpPayload();
    if (!r)
        return;
    memcpy(r, m, Length);
    r[0] = 0; // echo reply
    StoreBigEndian16(r + 2, 0);
    StoreBigEndian16(r + 2, FoldChecksum(Checksum(r, Length, 0)));
    SendIp(SourceMac, SourceIp, NET_ICMP, Length);
}

// --- DHCP

// A DISCOVER or a REQUEST (for the offered address), broadcast from 0.0.0.0.
static void SendDhcp(uint8_t Type) {
    DhcpSent = Type;
    DhcpSentMs = Settings.Milliseconds();
    uint8_t *u = IpPayload();
    if (!u)
        return; // sent again after DHCP_RETRY_MS
    uint8_t *b = u + 8;
    uint32_t length = 236 + 4;
    memset(b, 0, 300);
    b[0] = 1; // a request
    b[1] = 1; // Ethernet
    b[2] = 6;
    StoreBigEndian32(b + 4, DhcpXid);
    StoreBigEndian16(b + 10, 0x8000); // answer by broadcast: we have no address yet
    memcpy(b + 28, Settings.Mac, 6);
    StoreBigEndian32(b + 236, 0x63825363); // the DHCP magic cookie
    uint8_t *o = b + length;
    auto option = [&](uint8_t code, const uint8_t *value, uint8_t size) {
        o[0] = code;
        o[1] = size;
        memcpy(o + 2, value, size);
        o += 2 + size;
    };
    option(53, &Type, 1);
    static const uint8_t wanted[] = {1, 3, 6}; // subnet mask, router, DNS servers
    option(55, wanted, sizeof(wanted));
    size_t name = strnlen(Settings.HostName, 63);
    if (name)
        option(12, (const uint8_t *)Settings.HostName, (uint8_t)name);
    if (Type == DHCP_REQUEST) {
        option(50, OfferedIp, 4);
        option(54, DhcpServer, 4);
    }
    *o++ = 255; // end
    length = (uint32_t)(o - b);
    if (length < 300) // BOOTP's minimum
        length = 300;
    StoreBigEndian16(u, DHCP_CLIENT_PORT);
    StoreBigEndian16(u + 2, DHCP_SERVER_PORT);
    StoreBigEndian16(u + 4, (uint16_t)(8 + length));
    StoreBigEndian16(u + 6, 0); // no UDP checksum
    uint8_t none[4] = {};
    memcpy(IpAddress, none, 4);
    SendIp(BroadcastMac, BroadcastIp, NET_UDP, 8 + length);
}

// The value of option Code in the options at o (Length bytes), or null.
static const uint8_t *DhcpOption(const uint8_t *o, uint32_t Length, uint8_t Code, uint8_t Size) {
    for (uint32_t i = 0; i < Length && o[i] != 255;) {
        if (o[i] == 0) { // padding
            i++;
            continue;
        }
        if (i + 1 >= Length || i + 2 + o[i + 1] > Length)
            return nullptr;
        if (o[i] == Code && o[i + 1] >= Size)
            return o + i + 2;
        i += 2 + o[i + 1];
    }
    return nullptr;
}

static void DhcpReceived(const uint8_t *b, uint32_t Length) {
    if (AddressState != NetAsking || Length < 240 || b[0] != 2 || LoadBigEndian32(b + 4) != DhcpXid || LoadBigEndian32(b + 236) != 0x63825363)
        return;
    const uint8_t *type = DhcpOption(b + 240, Length - 240, 53, 1);
    const uint8_t *server = DhcpOption(b + 240, Length - 240, 54, 4);
    if (!type)
        return;
    if (*type == DHCP_OFFER && DhcpSent == DHCP_DISCOVER && server) {
        memcpy(OfferedIp, b + 16, 4);
        memcpy(DhcpServer, server, 4);
        SendDhcp(DHCP_REQUEST);
    } else if (*type == DHCP_ACK && DhcpSent == DHCP_REQUEST) {
        memcpy(IpAddress, b + 16, 4);
        AddressState = NetLeased;
    } else if (*type == DHCP_NAK) {
        SendDhcp(DHCP_DISCOVER);
    }
}

// DHCP's timers: a lost DISCOVER or REQUEST is sent again; no answer in 30 s: the fixed address.
static void PollDhcp() {
    uint32_t now = Settings.Milliseconds();
    if (now - DhcpStartMs >= DHCP_GIVE_UP_MS) {
        memcpy(IpAddress, Settings.FixedIp, 4);
        AddressState = NetFixed;
    } else if (now - DhcpSentMs >= DHCP_RETRY_MS) {
        SendDhcp(DhcpSent == DHCP_REQUEST ? DHCP_REQUEST : DHCP_DISCOVER);
    }
}

// --- Frames in

void FrameReceived(const uint8_t *Frame, uint32_t Length) {
    if (Length < 14)
        return;
    if (Settings.TitleFrame) { // a title shares the card: its frames to it, the debugger's to the stack, broadcasts to both
        bool group = Frame[0] & 1;
        if (group || memcmp(Frame, Settings.TitleMac, 6) == 0)
            Settings.TitleFrame(Frame, Length, group);
        if (!group && memcmp(Frame, Settings.Mac, 6) != 0)
            return;
    }
    if (LoadBigEndian16(Frame + 12) == ETHERTYPE_ARP)
        return ArpReceived(Frame + 14, Length - 14);
    if (LoadBigEndian16(Frame + 12) != ETHERTYPE_IP || Length < 14 + NET_IP_HEADER)
        return;
    const uint8_t *h = Frame + 14;
    uint32_t headerLength = (h[0] & 0x0F) * 4, total = LoadBigEndian16(h + 2);
    // IPv4, a whole packet (no fragments), its header intact.
    if ((h[0] >> 4) != 4 || headerLength < NET_IP_HEADER || total < headerLength || 14 + total > Length || (LoadBigEndian16(h + 6) & 0x3FFF) ||
        FoldChecksum(Checksum(h, headerLength, 0)))
        return;
    bool forUs = HasAddress() && memcmp(h + 16, IpAddress, 4) == 0;
    bool broadcast = memcmp(h + 16, BroadcastIp, 4) == 0;
    const uint8_t *p = h + headerLength;
    uint32_t length = total - headerLength;
    // DHCP comes before we have an address.
    static const uint8_t mdnsGroup[4] = {224, 0, 0, 251};
    if (h[9] == NET_UDP && length >= 8 && LoadBigEndian16(p + 2) == DHCP_CLIENT_PORT)
        DhcpReceived(p + 8, length - 8);
    else if (h[9] == NET_UDP && length >= 8 && LoadBigEndian16(p + 2) == 5353 && HasAddress() && (forUs || memcmp(h + 16, mdnsGroup, 4) == 0))
        MdnsReceived(Frame + 6, h + 12, LoadBigEndian16(p), p + 8, length - 8);
    else if (h[9] == NET_UDP && length >= 8 && Settings.AnswerQuery && LoadBigEndian16(p + 2) == Settings.QueryPort && HasAddress() && (forUs || broadcast))
        QueryReceived(Frame + 6, h + 12, p, length);
    else if (h[9] == NET_ICMP && forUs)
        IcmpReceived(Frame + 6, h + 12, p, length);
    else if (h[9] == NET_TCP && forUs && !broadcast)
        TcpReceived(Frame + 6, h + 12, p, length);
}

// --- Entry points

// Starts the card; with a link, DHCP starts asking. Without one, PollNetwork tries again every LINK_CHECK_MS.
static void TryLink() {
    LinkCheckMs = Settings.Milliseconds();
    if (!StartCard(0))
        return;
    static const uint8_t none[4] = {};
    if (memcmp(Settings.KnownIp, none, 4) != 0) {
        memcpy(IpAddress, Settings.KnownIp, 4);
        AddressState = NetLeased;
        return;
    }
    AddressState = NetAsking;
    DhcpStartMs = Settings.Milliseconds();
    DhcpXid = DhcpStartMs ^ (uint32_t)Settings.Mac[5] << 24 ^ 0x4F584F53;
    SendDhcp(DHCP_DISCOVER);
}

bool StartNetwork(const NETWORK_SETTINGS &NewSettings) {
    if (!NewSettings.Milliseconds || !NewSettings.Descriptors || !NewSettings.Frames || !NewSettings.HostName || NewSettings.ReceiveCount - 1 > 255 ||
        NewSettings.TransmitCount - 1 > 255 || (NewSettings.ReceiveCount + NewSettings.TransmitCount) * sizeof(NIC_DESCRIPTOR) > 4096 ||
        NewSettings.TcpReceiveSize > 0xFFFF)
        return false;
    Settings = NewSettings;
    if (!StartTcp())
        return false;
    AddressState = NetNoLink;
    TryLink();
    return true;
}

void StopNetwork() {
    StopCard();
    StopTcp();
    AddressState = NetNoLink;
}

bool PollNetwork() {
    if (AddressState == NetNoLink) {
        if (Settings.Milliseconds() - LinkCheckMs >= LINK_CHECK_MS)
            TryLink();
        if (AddressState == NetNoLink)
            return false;
    }
    if (AddressState == NetTaken)
        return false;
    if (!IsCardOurs()) { // a title's own driver set the card up for itself: touching its registers now would disturb that driver
        AddressState = NetTaken;
        return false;
    }
    uint32_t frames = ReceiveFrames();
    if (AddressState == NetAsking)
        PollDhcp();
    PollTcp();
    return frames != 0;
}

NETWORK_STATE NetworkState() {
    return AddressState;
}

bool GetIpAddress(uint8_t Ip[4]) {
    if (!HasAddress())
        return false;
    memcpy(Ip, IpAddress, 4);
    return true;
}

void IpAddressText(char *Text, size_t Size) {
    if (!HasAddress()) {
        if (Size)
            Text[0] = 0;
        return;
    }
    snprintf(Text, Size, "%u.%u.%u.%u", IpAddress[0], IpAddress[1], IpAddress[2], IpAddress[3]);
}

} // namespace oxos::network
