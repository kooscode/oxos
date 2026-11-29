// Multicast DNS for the network stack (RFC 6762): a question for Settings.HostName + ".local" (A or ANY) gets our IPv4 address, so a PC finds the console by
// name (gdb's `target extended-remote oxos-9eccb7.local:2159`, spec/oxos_internal/52 §4.1) without a DNS server. Answers only: no probing, no announcements,
// no other record types.
#include <network/network_internal.h>

#if defined(OXOS_KERNEL) && defined(_WIN32) // the kernel: boot-only code (card.cpp)
#pragma code_seg(".xkb")
#pragma const_seg(".xka$y")
#endif

namespace oxos::network {

namespace {

constexpr uint16_t MDNS_PORT = 5353, TYPE_A = 1, TYPE_ANY = 255, CLASS_IN = 1;
constexpr uint32_t ANSWER_TTL = 120;                                   // seconds a PC keeps the answer
constexpr uint8_t MDNS_IP[4] = {224, 0, 0, 251};
constexpr uint8_t MDNS_MAC[6] = {0x01, 0x00, 0x5E, 0x00, 0x00, 0xFB}; // 224.0.0.251's group address

// Whether the name at Message + Offset (labels, no compression in the question) is Settings.HostName + ".local", any case; Offset moves past it.
bool IsOurName(const uint8_t *Message, uint32_t Length, uint32_t &Offset) {
    const char *host = Settings.HostName;
    size_t hostLength = strnlen(host, 63);
    bool match = true;
    for (int label = 0; Offset < Length; label++) {
        uint8_t n = Message[Offset++];
        if (n == 0)
            return match && label == 2;
        if ((n & 0xC0) || Offset + n > Length) // a pointer, or a label past the end: not ours
            return false;
        const char *want = label == 0 ? host : "local";
        size_t wantLength = label == 0 ? hostLength : 5;
        if (label > 1 || n != wantLength || strncasecmp((const char *)Message + Offset, want, n) != 0)
            match = false;
        Offset += n;
    }
    return false;
}

} // namespace

void MdnsReceived(const uint8_t *SourceMac, const uint8_t *SourceIp, uint16_t SourcePort, const uint8_t *Message, uint32_t Length) {
    if (Length < 12 || (Message[2] & 0x80) || !Settings.HostName || !Settings.HostName[0]) // too short, a response, or no name
        return;
    uint32_t questions = LoadBigEndian16(Message + 4), offset = 12;
    bool asked = false, unicast = SourcePort != MDNS_PORT; // a one-shot (legacy) query: the answer goes back to its port, with its id
    for (uint32_t q = 0; q < questions && offset < Length && !asked; q++) {
        bool ours = IsOurName(Message, Length, offset);
        if (offset + 4 > Length)
            return;
        uint16_t type = LoadBigEndian16(Message + offset), klass = LoadBigEndian16(Message + offset + 2);
        offset += 4;
        if (ours && (type == TYPE_A || type == TYPE_ANY) && (klass & 0x7FFF) == CLASS_IN) {
            asked = true;
            unicast = unicast || (klass & 0x8000); // the QU bit: a unicast answer is wanted
        }
    }
    if (!asked)
        return;
    uint8_t *u = IpPayload();
    if (!u)
        return;
    uint8_t *m = u + 8;
    memset(m, 0, 12);
    if (SourcePort != MDNS_PORT)
        memcpy(m, Message, 2); // a legacy query's id
    m[2] = 0x84;               // a response, authoritative
    StoreBigEndian16(m + 6, 1); // one answer
    uint32_t n = 12;
    size_t hostLength = strnlen(Settings.HostName, 63);
    m[n++] = (uint8_t)hostLength;
    memcpy(m + n, Settings.HostName, hostLength);
    n += hostLength;
    m[n++] = 5;
    memcpy(m + n, "local", 5);
    n += 5;
    m[n++] = 0;
    StoreBigEndian16(m + n, TYPE_A);
    StoreBigEndian16(m + n + 2, CLASS_IN | (SourcePort == MDNS_PORT ? 0x8000 : 0)); // the cache-flush bit: this is the only answer
    StoreBigEndian32(m + n + 4, ANSWER_TTL);
    StoreBigEndian16(m + n + 8, 4);
    memcpy(m + n + 10, IpAddress, 4);
    n += 14;
    StoreBigEndian16(u, MDNS_PORT);
    StoreBigEndian16(u + 2, unicast ? SourcePort : MDNS_PORT);
    StoreBigEndian16(u + 4, (uint16_t)(8 + n));
    StoreBigEndian16(u + 6, 0); // no UDP checksum
    if (unicast)
        SendIp(SourceMac, SourceIp, NET_UDP, 8 + n, 255);
    else
        SendIp(MDNS_MAC, MDNS_IP, NET_UDP, 8 + n, 255);
}

} // namespace oxos::network
