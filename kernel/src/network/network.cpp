// The kernel's network stack (network.h): the shared stack (shared/network/) with the kernel's memory, MAC address and clock. Boot-only.
#include <network/network.h>
#include <network/network_card.h>
#include <core/core.h>
#include <hardware/chipset/chipset.h>
#include <memory/memory.h>
#include <runtime/runtime.h>

namespace xk::network {

#pragma code_seg(".xkb")
#pragma const_seg(".xka$y")

// The rings: 64 receive buffers hold 64 full frames, more than the 64 KB a TCP sender may have in flight, so frames that arrive while the caller writes to the
// disk are not lost.
constexpr ULONG RX_COUNT = 64, TX_COUNT = 32;
constexpr ULONG FRAMES_SIZE = (RX_COUNT + TX_COUNT) * NIC_BUFFER;
constexpr ULONG TCP_RECEIVE = 0xFFFF, TCP_SEND = 0x10000; // per connection; the receive buffer: the largest window without scaling

static PUCHAR Descriptors; // one uncached page, or null while the stack is off
static PUCHAR Frames;      // the frame buffers
static PUCHAR Tcp;         // the connections and their buffers
static ULONG TcpSize;      // its size

static uint32_t Milliseconds() {
    return (uint32_t)(KeQueryInterruptTime() / 10000);
}

bool StartNetwork() {
    ULONG connections = (ULONG)oxos::network::TcpMemorySize(NET_TCP_CONNECTIONS);
    TcpSize = connections + NET_TCP_CONNECTIONS * (TCP_RECEIVE + TCP_SEND);
    Descriptors = (PUCHAR)MmAllocateContiguousMemoryEx(PAGE_SIZE, 0, 0x3FFFFFF, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    Frames = (PUCHAR)MmAllocateContiguousMemoryEx(FRAMES_SIZE, 0, 0x3FFFFFF, PAGE_SIZE, PAGE_READWRITE);
    Tcp = (PUCHAR)MmAllocateSystemMemory(TcpSize, PAGE_READWRITE);
    if (!Descriptors || !Frames || !Tcp) {
        StopNetwork();
        return false;
    }
    oxos::network::NETWORK_SETTINGS s = {};
    // The console's own address, so DHCP gives the server the address its titles get; a locally administered one when the EEPROM has none.
    ULONG type, length;
    static const UCHAR fallback[6] = {0x02, 0x58, 0x42, 0x4F, 0x58, 0x31};
    bool read = NT_SUCCESS(ExQueryNonVolatileSetting(0x101, &type, s.Mac, sizeof(s.Mac), &length));
    if (!read || !(s.Mac[0] | s.Mac[1] | s.Mac[2] | s.Mac[3] | s.Mac[4] | s.Mac[5]))
        memcpy(s.Mac, fallback, sizeof(s.Mac));
    static const UCHAR fixedIp[4] = {XK_NETBOOT_IP}; // make NETBOOT_IP=, the netboot address
    memcpy(s.FixedIp, fixedIp, 4);
    s.TcpPort = 80;
    s.HostName = "OXOS";
    s.Milliseconds = Milliseconds;
    s.Descriptors = Descriptors;
    s.DescriptorsPhysical = MmGetPhysicalAddress(Descriptors);
    s.Frames = Frames;
    s.FramesPhysical = MmGetPhysicalAddress(Frames);
    s.ReceiveCount = RX_COUNT;
    s.TransmitCount = TX_COUNT;
    s.Tcp = Tcp;
    s.TcpBuffers = Tcp + connections;
    s.TcpConnections = NET_TCP_CONNECTIONS;
    s.TcpReceiveSize = TCP_RECEIVE;
    s.TcpSendSize = TCP_SEND;
    s.TcpIdleMs = 30000; // a browser that went away
    if (!oxos::network::StartNetwork(s)) {
        StopNetwork();
        return false;
    }
    return true;
}

void StopNetwork() {
    oxos::network::StopNetwork();
    if (Descriptors)
        MmFreeContiguousMemory(Descriptors);
    if (Frames)
        MmFreeContiguousMemory(Frames);
    if (Tcp)
        MmFreeSystemMemory(Tcp, TcpSize);
    Descriptors = Frames = Tcp = nullptr;
}

} // namespace xk::network
