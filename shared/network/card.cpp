// The network card for the network stack (spec/oxos_internal/31_upload_server.md §2): its rings in the caller's memory (NETWORK_SETTINGS), frames in and out
// by polling, and the bring-up and shut-down network_card.h shares with the 2BL.
#include <network/network_stack.h>

// The kernel builds the stack as boot-only code, freed before the first title starts (spec/oxos_internal/18); kernel extensions keep it in their image. After
// the pragmas: the card's inline bring-up is boot-only code too (only the stack uses it).
#if defined(OXOS_KERNEL) && defined(_WIN32)
#pragma code_seg(".xkb")
#pragma const_seg(".xka$y")
#endif
#include <network/network_internal.h>

namespace oxos::network {

// The descriptors (ReceiveCount receive, then TransmitCount transmit) in the caller's uncached page: the card and the processor both change them. The frame
// buffers, NIC_BUFFER bytes for each descriptor, in ordinary cached memory: the MCPX's DMA keeps the processor's cache coherent, and an uncached buffer made
// every byte the stack reads a trip to RAM (the upload ran at a tenth of its speed).
static bool CardOn;            // the card has been started (StopCard resets it)
static uint32_t ReceiveHead;   // the next receive descriptor to look at
static uint32_t TransmitNext;  // the next transmit descriptor to use

static NIC_DESCRIPTOR *ReceiveDescriptor() {
    return (NIC_DESCRIPTOR *)Settings.Descriptors;
}

static NIC_DESCRIPTOR *TransmitDescriptor() {
    return ReceiveDescriptor() + Settings.ReceiveCount;
}

// Buffer n (receive buffers first, then transmit buffers) and its physical address.
static uint8_t *FrameBufferAt(uint32_t n) {
    return Settings.Frames + n * NIC_BUFFER;
}

static uint32_t FrameBufferPhysical(uint32_t n) {
    return Settings.FramesPhysical + n * NIC_BUFFER;
}

bool StartCard(uint32_t LinkWait) {
    memset(Settings.Descriptors, 0, 4096);
    for (uint32_t i = 0; i < Settings.ReceiveCount; i++)
        ReceiveDescriptor()[i] = {FrameBufferPhysical(i), (uint16_t)NIC_BUFFER, NIC_RX_AVAIL};
    ReceiveHead = TransmitNext = 0;
    uint32_t transmitRing = Settings.DescriptorsPhysical + Settings.ReceiveCount * sizeof(NIC_DESCRIPTOR);
    // With a title sharing the card, its address is the station address and the card takes every frame (network_card.h); FrameReceived routes them.
    bool shared = Settings.TitleFrame != nullptr;
    CardOn = ProgramCard(shared ? Settings.TitleMac : Settings.Mac, Settings.DescriptorsPhysical, Settings.ReceiveCount, transmitRing, Settings.TransmitCount,
                         LinkWait, shared);
    return CardOn;
}

void StopCard() {
    if (CardOn)
        ResetCard();
    CardOn = false;
}

#if !defined(OXOS_KERNEL)
bool ReplaceFrameBuffers(uint8_t *Frames, uint32_t FramesPhysical, uint32_t ReceiveCount, uint32_t TransmitCount) {
    constexpr uint32_t LINK_WAIT = 2000000; // the link is up: the wait only covers a cable pulled this moment
    StopCard();
    Settings.Frames = Frames;
    Settings.FramesPhysical = FramesPhysical;
    Settings.ReceiveCount = ReceiveCount;
    Settings.TransmitCount = TransmitCount;
    return StartCard(LINK_WAIT);
}
#endif

uint8_t *NextFrameBuffer(bool Wait) {
    NIC_DESCRIPTOR &d = TransmitDescriptor()[TransmitNext % Settings.TransmitCount];
    for (uint32_t t = CardTicks(); Wait && (d.Flags & NIC_TX_VALID) && WithinMicroseconds(t, 2000);) {
        // Wait for the card to finish with this descriptor, at most 2 ms.
    }
    return (d.Flags & NIC_TX_VALID) ? nullptr : FrameBufferAt(Settings.ReceiveCount + TransmitNext % Settings.TransmitCount);
}

void SendFrame(uint32_t Length) {
    uint32_t n = Settings.ReceiveCount + TransmitNext % Settings.TransmitCount;
    uint8_t *buffer = FrameBufferAt(n);
    for (; Length < 60; Length++) // the shortest Ethernet frame
        buffer[Length] = 0;
    QueueTransmit(TransmitDescriptor()[TransmitNext % Settings.TransmitCount], FrameBufferPhysical(n), Length);
    TransmitNext++;
}

bool CanSendRawFrame() {
    return CardOn && !(TransmitDescriptor()[TransmitNext % Settings.TransmitCount].Flags & NIC_TX_VALID);
}

bool SendRawFrame(const void *Frame, uint32_t Length) {
    uint8_t *buffer = CardOn && Length <= 1514 ? NextFrameBuffer(false) : nullptr;
    if (!buffer)
        return false;
    memcpy(buffer, Frame, Length);
    SendFrame(Length);
    return true;
}

uint32_t RawFramesInFlight() {
    uint32_t n = 0;
    for (uint32_t i = 0; CardOn && i < Settings.TransmitCount; i++) {
        if (TransmitDescriptor()[i].Flags & NIC_TX_VALID)
            n++;
    }
    return n;
}

void SetTitleMac(const uint8_t Mac[6]) {
    memcpy(Settings.TitleMac, Mac, 6);
    if (CardOn)
        SetStationAddress(Mac);
}

bool IsCardOurs() {
    return CardOn && CardRegister(NvRxRing) == Settings.DescriptorsPhysical;
}

uint32_t ReceiveFrames() {
    uint32_t n = 0;
    for (; n < Settings.ReceiveCount; n++) {
        NIC_DESCRIPTOR &d = ReceiveDescriptor()[ReceiveHead];
        if (d.Flags & NIC_RX_AVAIL)
            break;
        uint32_t length = d.Length & 0x3FFF;
        if ((d.Flags & NIC_RX_VALID) && !(d.Flags & NIC_RX_ERRORS) && length <= NIC_BUFFER)
            FrameReceived(FrameBufferAt(ReceiveHead), length);
        ReturnReceiveDescriptor(d);
        ReceiveHead = (ReceiveHead + 1) % Settings.ReceiveCount;
    }
    return n;
}

} // namespace oxos::network
