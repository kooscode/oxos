// TCP for the network stack: a server on Settings.TcpPort with Settings.TcpConnections connections (spec/oxos_internal/31_upload_server.md §2).
//
// Kept simple, as one HTTP request per connection on the local network allows:
// - receiving: in-order data only. A segment past a gap is dropped and the expected one asked for again (a duplicate ACK). One ACK per connection after each
//   batch of received frames (PollTcp), not one per segment: a full window is some 45 segments, and an ACK each would queue behind the card's transmit ring.
//   The window is the receive buffer's free space, at most 64 KB less one byte (the field's limit): with a receive ring of 64 frames (the kernel's), a sender
//   never has more in flight than the card's ring holds.
// - sending: what is queued stays in the send buffer until acknowledged. Nothing acknowledged for 1 s: everything from the oldest unacknowledged byte is sent
//   again ("go back N"), 8 times at most, then the connection is reset.
// - ending: our FIN after the queued data; the connection ends once both sides' FINs are acknowledged, or 2 s after ours with no FIN from the peer. Nothing
//   heard for Settings.TcpIdleMs (the kernel's: 30 s): reset.
#include <network/network_internal.h>

#if defined(OXOS_KERNEL) && defined(_WIN32) // the kernel: boot-only code (card.cpp)
#pragma code_seg(".xkb")
#pragma const_seg(".xka$y")
#endif

namespace oxos::network {

constexpr uint16_t MSS = 1460;
constexpr uint32_t RETRY_MS = 1000, RETRIES = 8, CLOSE_MS = 2000;
constexpr uint8_t FIN = 0x01, SYN = 0x02, RST = 0x04, PSH = 0x08, ACK = 0x10;

enum TCP_STATE : uint8_t { TcpFree, TcpSynReceived, TcpEstablished };

struct NETP_CONNECTION {
    TCP_STATE State;
    bool Accepted;    // handed to the caller (AcceptTcp)
    bool FinQueued;   // CloseTcp: a FIN follows the queued data
    bool FinSent;     // our FIN is in SndNxt
    bool PeerFin;     // the peer's FIN has arrived
    bool AckDue;      // data or a FIN arrived since our last segment: PollTcp acknowledges it
    uint8_t Generation; // part of the id: a new connection in this slot gets a new one
    uint8_t PeerMac[6], PeerIp[4];
    uint16_t PeerPort, PeerMss;
    uint32_t SndUna, SndNxt; // the oldest unacknowledged and the next sequence number we send
    uint32_t SndWindow;      // the peer's window
    uint32_t RcvNxt;         // the next sequence number we expect
    uint32_t Advertised;     // the window in our last segment
    uint8_t *Rx;            // Settings.TcpReceiveSize bytes: received, not yet read (a ring: RxStart, RxCount)
    uint32_t RxStart, RxCount;
    uint8_t *Tx;            // Settings.TcpSendSize bytes: from SndUna on, sent or not (TxCount bytes)
    uint32_t TxCount;
    uint32_t SentMs, Retries; // the oldest unacknowledged data's last sending, and how often it went again
    uint32_t HeardMs, FinAckedMs;
};

static NETP_CONNECTION *Connections; // Settings.TcpConnections of them, an array in Settings.Tcp

// --- Connections and ids

static int32_t ConnectionId(uint32_t Slot) {
    return (int32_t)(Slot | (uint32_t)Connections[Slot].Generation << 8);
}

// The open connection Id names, or null.
static NETP_CONNECTION *ConnectionOf(int32_t Id) {
    uint32_t slot = (uint32_t)Id & 0xFF;
    if (Id < 0 || slot >= Settings.TcpConnections || !Connections)
        return nullptr;
    NETP_CONNECTION *c = &Connections[slot];
    return c->State != TcpFree && c->Generation == (uint8_t)(Id >> 8) ? c : nullptr;
}

static void FreeConnection(NETP_CONNECTION *c) {
    c->State = TcpFree;
    c->Generation++;
}

static uint32_t ReceiveWindow(const NETP_CONNECTION *c) {
    return Settings.TcpReceiveSize - c->RxCount;
}

// Received bytes into the receive ring, and out of it, in at most two copies each (where the ring wraps).
static void RingPut(NETP_CONNECTION *c, const uint8_t *Data, uint32_t Length) {
    uint32_t size = Settings.TcpReceiveSize, tail = (c->RxStart + c->RxCount) % size, first = Length < size - tail ? Length : size - tail;
    memcpy(c->Rx + tail, Data, first);
    memcpy(c->Rx, Data + first, Length - first);
    c->RxCount += Length;
}

static void RingTake(NETP_CONNECTION *c, uint8_t *Out, uint32_t Length) {
    uint32_t first = Length < Settings.TcpReceiveSize - c->RxStart ? Length : Settings.TcpReceiveSize - c->RxStart;
    memcpy(Out, c->Rx + c->RxStart, first);
    memcpy(Out + first, c->Rx, Length - first);
    c->RxStart = (c->RxStart + Length) % Settings.TcpReceiveSize;
    c->RxCount -= Length;
}

static_assert(sizeof(NETP_CONNECTION) <= TCP_CONNECTION_SIZE, "TcpMemorySize covers a connection");

bool StartTcp() {
    Connections = (NETP_CONNECTION *)Settings.Tcp;
    if (!Connections || !Settings.TcpBuffers)
        return Settings.TcpConnections == 0;
    if (!Settings.Resume)
        memset(Connections, 0, Settings.TcpConnections * sizeof(NETP_CONNECTION));
    uint32_t now = Settings.Milliseconds();
    for (uint32_t i = 0; i < Settings.TcpConnections; i++) {
        NETP_CONNECTION *c = &Connections[i];
        c->Rx = Settings.TcpBuffers + i * (Settings.TcpReceiveSize + Settings.TcpSendSize);
        c->Tx = c->Rx + Settings.TcpReceiveSize;
        // A resumed connection: its buffers are new (empty; its sender flushed before the stack stopped), its timers start again on this clock, and what was
        // in flight but unacknowledged goes again from SndUna.
        c->RxStart = c->RxCount = c->TxCount = 0;
        c->SndNxt = c->SndUna;
        c->FinSent = false;
        c->HeardMs = c->SentMs = c->FinAckedMs = now;
        c->Retries = 0;
    }
    return true;
}

void StopTcp() {
    Connections = nullptr;
}

// --- Segments out

// One segment with Flags, sequence number Seq and Length bytes of Data, to the connection's peer (or, for a reset of an unknown connection, to the given peer).
static void SendSegment(const uint8_t *Mac, const uint8_t *Ip, uint16_t PeerPort, uint32_t Seq, uint32_t Ack, uint8_t Flags, uint32_t Window,
                        const uint8_t *Data, uint32_t Length) {
    uint8_t *t = IpPayload();
    if (!t)
        return; // the card is busy: the retransmission timer sends it again
    uint32_t header = (Flags & SYN) ? 24 : 20; // a SYN carries our MSS
    StoreBigEndian16(t, Settings.TcpPort);
    StoreBigEndian16(t + 2, PeerPort);
    StoreBigEndian32(t + 4, Seq);
    StoreBigEndian32(t + 8, Ack);
    t[12] = (uint8_t)(header / 4 << 4);
    t[13] = Flags;
    StoreBigEndian16(t + 14, (uint16_t)(Window > 0xFFFF ? 0xFFFF : Window));
    StoreBigEndian16(t + 16, 0);
    StoreBigEndian16(t + 18, 0);
    if (Flags & SYN) {
        t[20] = 2; // MSS option
        t[21] = 4;
        StoreBigEndian16(t + 22, MSS);
    }
    if (Length)
        memcpy(t + header, Data, Length);
    // The checksum covers a pseudo-header: both addresses, the protocol and the segment's length.
    uint8_t pseudo[12];
    memcpy(pseudo, IpAddress, 4);
    memcpy(pseudo + 4, Ip, 4);
    pseudo[8] = 0;
    pseudo[9] = NET_TCP;
    StoreBigEndian16(pseudo + 10, (uint16_t)(header + Length));
    StoreBigEndian16(t + 16, FoldChecksum(Checksum(t, header + Length, Checksum(pseudo, 12, 0))));
    SendIp(Mac, Ip, NET_TCP, header + Length);
}

static void SendOnConnection(NETP_CONNECTION *c, uint32_t Seq, uint8_t Flags, const uint8_t *Data, uint32_t Length) {
    c->Advertised = ReceiveWindow(c);
    c->AckDue = false; // every segment carries our ACK
    SendSegment(c->PeerMac, c->PeerIp, c->PeerPort, Seq, c->RcvNxt, Flags, c->Advertised, Data, Length);
}

static void SendAck(NETP_CONNECTION *c) {
    SendOnConnection(c, c->SndNxt, ACK, nullptr, 0);
}

static void ResetConnection(NETP_CONNECTION *c) {
    SendOnConnection(c, c->SndNxt, RST | ACK, nullptr, 0);
    FreeConnection(c);
}

// Sends what the peer's window allows of the queued data, then our FIN once everything has gone out.
static void TransmitConnection(NETP_CONNECTION *c) {
    if (c->State != TcpEstablished)
        return;
    uint32_t window = c->SndWindow ? c->SndWindow : 1; // a closed window gets a one-byte probe
    uint32_t mss = c->PeerMss < MSS ? c->PeerMss : MSS;
    uint32_t inFlight = c->SndNxt - c->SndUna - (c->FinSent ? 1 : 0);
    while (inFlight < c->TxCount && inFlight < window) {
        uint32_t n = c->TxCount - inFlight;
        if (n > mss)
            n = mss;
        if (n > window - inFlight)
            n = window - inFlight;
        if (inFlight == 0)
            c->SentMs = Settings.Milliseconds();
        SendOnConnection(c, c->SndNxt, ACK | PSH, c->Tx + inFlight, n);
        c->SndNxt += n;
        inFlight += n;
    }
    if (c->FinQueued && !c->FinSent && inFlight == c->TxCount) {
        if (c->SndNxt == c->SndUna)
            c->SentMs = Settings.Milliseconds();
        SendOnConnection(c, c->SndNxt, FIN | ACK, nullptr, 0);
        c->SndNxt++;
        c->FinSent = true;
    }
}

// --- Segments in

// A segment for a connection we do not have: a SYN opens one, anything but a reset is answered with a reset.
static void NewConnection(const uint8_t *Mac, const uint8_t *Ip, const uint8_t *t, uint32_t Length, uint32_t HeaderLength) {
    uint8_t flags = t[13];
    uint16_t port = LoadBigEndian16(t);
    uint32_t seq = LoadBigEndian32(t + 4);
    if (flags & RST)
        return;
    NETP_CONNECTION *c = nullptr;
    for (uint32_t i = 0; i < Settings.TcpConnections && !c; i++) {
        if (Connections[i].State == TcpFree)
            c = &Connections[i];
    }
    if (!(flags & SYN) || (flags & ACK) || !c || LoadBigEndian16(t + 2) != Settings.TcpPort) {
        uint32_t ack = (flags & ACK) ? LoadBigEndian32(t + 8) : 0;
        SendSegment(Mac, Ip, port, ack, seq + Length - HeaderLength + ((flags & SYN) ? 1 : 0), RST | ACK, 0, nullptr, 0);
        return;
    }
    uint8_t generation = c->Generation;
    uint8_t *rx = c->Rx, *tx = c->Tx;
    memset(c, 0, sizeof(*c));
    c->Generation = generation;
    c->Rx = rx;
    c->Tx = tx;
    c->State = TcpSynReceived;
    memcpy(c->PeerMac, Mac, 6);
    memcpy(c->PeerIp, Ip, 4);
    c->PeerPort = port;
    c->PeerMss = 536; // the default without the option
    for (uint32_t i = 20; i + 1 < HeaderLength;) { // options: MSS
        uint8_t kind = t[i];
        if (kind == 0)
            break;
        if (kind == 1) {
            i++;
            continue;
        }
        if (kind == 2 && t[i + 1] == 4 && i + 4 <= HeaderLength)
            c->PeerMss = LoadBigEndian16(t + i + 2);
        i += t[i + 1] ? t[i + 1] : 1;
    }
    c->RcvNxt = seq + 1;
    c->SndUna = c->SndNxt = Settings.Milliseconds() * 2654435761u; // the initial sequence number
    c->SndWindow = LoadBigEndian16(t + 14);
    c->HeardMs = c->SentMs = Settings.Milliseconds();
    SendOnConnection(c, c->SndNxt, SYN | ACK, nullptr, 0);
    c->SndNxt++;
}

// The acknowledgement in a segment: acknowledged data leaves the send buffer.
static void Acknowledged(NETP_CONNECTION *c, uint32_t Ack, uint32_t Window) {
    uint32_t acked = Ack - c->SndUna;
    if (acked == 0 || acked > c->SndNxt - c->SndUna) // nothing new, or more than we sent
        return;
    if (c->State == TcpSynReceived) { // our SYN, the first acknowledged byte
        c->State = TcpEstablished;
        acked--;
        c->SndUna++;
    }
    bool finAcked = c->FinSent && Ack == c->SndNxt;
    uint32_t data = acked - (finAcked ? 1 : 0);
    if (data > c->TxCount)
        data = c->TxCount;
    memmove(c->Tx, c->Tx + data, c->TxCount - data);
    c->TxCount -= data;
    c->SndUna = Ack;
    c->SndWindow = Window;
    c->Retries = 0;
    c->SentMs = Settings.Milliseconds();
    if (finAcked)
        c->FinAckedMs = Settings.Milliseconds();
}

void TcpReceived(const uint8_t *SourceMac, const uint8_t *SourceIp, const uint8_t *t, uint32_t Length) {
    if (!Connections || Length < 20)
        return;
    uint32_t headerLength = (t[12] >> 4) * 4;
    uint8_t pseudo[12];
    memcpy(pseudo, SourceIp, 4);
    memcpy(pseudo + 4, IpAddress, 4);
    pseudo[8] = 0;
    pseudo[9] = NET_TCP;
    StoreBigEndian16(pseudo + 10, (uint16_t)Length);
    if (headerLength < 20 || headerLength > Length || FoldChecksum(Checksum(t, Length, Checksum(pseudo, 12, 0))))
        return;
    uint16_t port = LoadBigEndian16(t);
    NETP_CONNECTION *c = nullptr;
    for (uint32_t i = 0; i < Settings.TcpConnections && !c; i++) {
        NETP_CONNECTION *k = &Connections[i];
        if (k->State != TcpFree && k->PeerPort == port && memcmp(k->PeerIp, SourceIp, 4) == 0)
            c = k;
    }
    if (!c)
        return NewConnection(SourceMac, SourceIp, t, Length, headerLength);
    uint8_t flags = t[13];
    uint32_t seq = LoadBigEndian32(t + 4), dataLength = Length - headerLength;
    c->HeardMs = Settings.Milliseconds();
    if (flags & RST) {
        FreeConnection(c);
        return;
    }
    if (flags & SYN) { // our SYN-ACK was lost: send it again
        if (c->State == TcpSynReceived)
            SendOnConnection(c, c->SndUna, SYN | ACK, nullptr, 0);
        return;
    }
    if (flags & ACK)
        Acknowledged(c, LoadBigEndian32(t + 8), LoadBigEndian16(t + 14));
    if (c->State != TcpEstablished)
        return;
    bool acknowledge = dataLength || (flags & FIN);
    if (seq == c->RcvNxt && dataLength) { // in order: as much as the buffer holds
        uint32_t n = dataLength < ReceiveWindow(c) ? dataLength : ReceiveWindow(c);
        RingPut(c, t + headerLength, n);
        c->RcvNxt += n;
        dataLength = n;
    }
    if ((flags & FIN) && seq + dataLength == c->RcvNxt && !c->PeerFin) {
        c->RcvNxt++;
        c->PeerFin = true;
    }
    if (acknowledge)
        c->AckDue = true; // a duplicate ACK when the segment was out of order
    TransmitConnection(c);
}

// --- Timers

void PollTcp() {
    if (!Connections)
        return;
    uint32_t now = Settings.Milliseconds();
    for (uint32_t i = 0; i < Settings.TcpConnections; i++) {
        NETP_CONNECTION *c = &Connections[i];
        if (c->State == TcpFree)
            continue;
        if (Settings.TcpIdleMs && now - c->HeardMs >= Settings.TcpIdleMs) {
            ResetConnection(c);
            continue;
        }
        bool finAcked = c->FinSent && c->SndUna == c->SndNxt;
        if (finAcked && (c->PeerFin || now - c->FinAckedMs >= CLOSE_MS)) {
            FreeConnection(c);
            continue;
        }
        if (c->SndUna != c->SndNxt && now - c->SentMs >= RETRY_MS) { // nothing acknowledged for a while
            if (++c->Retries > RETRIES) {
                ResetConnection(c);
                continue;
            }
            c->SentMs = now;
            if (c->State == TcpSynReceived) {
                SendOnConnection(c, c->SndUna, SYN | ACK, nullptr, 0);
                continue;
            }
            c->SndNxt = c->SndUna; // go back: everything from the oldest unacknowledged byte again
            c->FinSent = false;
        }
        TransmitConnection(c);
        if (c->AckDue) // nothing went out to carry it
            SendAck(c);
    }
}

// --- The caller's side

int32_t AcceptTcp() {
    for (uint32_t i = 0; Connections && i < Settings.TcpConnections; i++) {
        NETP_CONNECTION *c = &Connections[i];
        if (c->State == TcpEstablished && !c->Accepted) {
            c->Accepted = true;
            return ConnectionId(i);
        }
    }
    return -1;
}

bool IsTcpOpen(int32_t Id) {
    return ConnectionOf(Id) != nullptr;
}

uint32_t ReceiveTcp(int32_t Id, void * Buffer, uint32_t Size) {
    NETP_CONNECTION *c = ConnectionOf(Id);
    if (!c)
        return 0;
    uint32_t n = Size < c->RxCount ? Size : c->RxCount;
    RingTake(c, (uint8_t *)Buffer, n);
    // The window has grown by two segments or more since we last told the peer: tell it now (a window update), or it keeps sending into the smaller window it
    // knows, or waits for its own timer when that one had closed.
    if (n && ReceiveWindow(c) >= c->Advertised + 2 * MSS)
        SendAck(c);
    return n;
}

bool GetTcpPeerAddress(int32_t Id, uint8_t Ip[4]) {
    NETP_CONNECTION *c = ConnectionOf(Id);
    if (!c)
        return false;
    memcpy(Ip, c->PeerIp, 4);
    return true;
}

bool TcpPeerClosed(int32_t Id) {
    NETP_CONNECTION *c = ConnectionOf(Id);
    return !c || (c->PeerFin && !c->RxCount);
}

uint32_t SendTcp(int32_t Id, const void *Data, uint32_t Size) {
    NETP_CONNECTION *c = ConnectionOf(Id);
    if (!c || c->FinQueued)
        return 0;
    uint32_t n = Size < Settings.TcpSendSize - c->TxCount ? Size : Settings.TcpSendSize - c->TxCount;
    memcpy(c->Tx + c->TxCount, Data, n);
    c->TxCount += n;
    TransmitConnection(c);
    return n;
}

bool TcpAllSent(int32_t Id) {
    NETP_CONNECTION *c = ConnectionOf(Id);
    return !c || c->TxCount == 0;
}

void CloseTcp(int32_t Id) {
    NETP_CONNECTION *c = ConnectionOf(Id);
    if (!c)
        return;
    c->FinQueued = true;
    TransmitConnection(c);
}

} // namespace oxos::network
