// The network card shared with a title (title_network.h, spec/oxos_internal/52 §6.1). The interface object and its nine methods are what titles' network
// library expects (signature 0x58424436, version word 0x58424456, version 2); every method and every callback of the title is thiscall: the object in ECX,
// the arguments pushed right to left and removed by the callee.
//
// The title's frames reach it only at DISPATCH_LEVEL, from the debugger's DPC (the transport's Service): FrameForTitle hands them to its receive callback
// there and drops them anywhere else (the clock tick, gdb's stop loop: the title is frozen then). A frame the title sends is copied into a transmit buffer
// at once; its completion (callback 0) follows from the next DPC, so the title never sees a callback from inside its own call.
#include "title_network.h"
#include <gdb_stub/network_transport.h>

using namespace oxos;

namespace title_network {

namespace {

constexpr ULONG SIGNATURE = 0x58424436, VERSION_WORD = 0x58424456, VERSION = 2;
constexpr ULONG PRCB_INTERFACE = 0x24C;     // the processor block's slot titles read
constexpr ULONG KIND_UNICAST = 0x600, KIND_GROUP = 0x601;
constexpr ULONG COMPLETIONS = 64;           // sent frames whose completion is still to be given to the title
constexpr ULONG DRAIN_POLLS = 10000;        // method 8's bound: 10 000 x 50 us, the title's own
constexpr UCHAR DISPATCH_LEVEL = 2;

// The title's callback object: a pointer to its table of four thiscall functions (method 2's argument).
struct CLIENT {
    void *const *Table;
};
typedef void(__thiscall *COMPLETE_FUNCTION)(CLIENT *Self, void *Context);
typedef void(__thiscall *RECEIVE_FUNCTION)(CLIENT *Self, ULONG Kind, const UCHAR *Payload, ULONG Length, ULONG EtherType);
typedef void(__thiscall *ROOM_FUNCTION)(CLIENT *Self);

// The interface object as titles read it.
struct INTERFACE {
    const void *const *Methods;
    ULONG Signature;
    ULONG VersionWord;
    ULONG Version;
};

INTERFACE Interface;              // published in the processor block while the title may use it
UCHAR TitleMacAtStart[6];         // the title's address as method 1 gives it (method 7 goes back to it)
UCHAR TitleMac[6];                // its address now
CLIENT *volatile Client;          // method 2's object, until method 3 or the launch's end
void *Completions[COMPLETIONS];   // contexts of sent frames, oldest first (a ring)
ULONG CompletionsStart, CompletionsCount;
bool NotifyRoom;                  // method 6 said "full": callback 2 once there is room
bool Withdrawn;                   // the launch has ended: the methods do nothing
bool Released;                    // method 0: the card is the title's for this launch
USE Counts;                       // what the title did this launch

PUCHAR ProcessorBlock() {
    PUCHAR prcb;
    __asm__ volatile("movl %%fs:0x20, %0" : "=r"(prcb));
    return prcb;
}

void SetPublished(INTERFACE *Value) {
    *(INTERFACE *volatile *)(ProcessorBlock() + PRCB_INTERFACE) = Value;
}

// The oldest pending completions to the title's callback 0. At DISPATCH_LEVEL.
void Complete(ULONG Count) {
    CLIENT *client = Client;
    for (; Count && CompletionsCount; Count--) {
        void *context = Completions[CompletionsStart];
        CompletionsStart = (CompletionsStart + 1) % COMPLETIONS;
        CompletionsCount--;
        if (client)
            ((COMPLETE_FUNCTION)client->Table[0])(client, context);
    }
}

// Every pending completion, the card's transmit ring empty first (bounded), at DISPATCH_LEVEL.
void CompleteAll() {
    for (ULONG i = 0; i < DRAIN_POLLS && network::RawFramesInFlight(); i++)
        KeStallExecutionProcessor(50);
    KIRQL irql = KfRaiseIrql(DISPATCH_LEVEL);
    Complete(COMPLETIONS);
    KfLowerIrql(irql);
}

// --- The methods (thiscall: Self in ECX, the callee removes its arguments)

// 0 (3911/4361 titles): give the card up; the title then drives it itself.
void __thiscall ReleaseCard(INTERFACE *Self) {
    if (Withdrawn || Released)
        return;
    CompleteAll();
    Client = nullptr;
    SetPublished(nullptr);
    Released = true;
    gdb_stub::network_transport::Stop(); // the card stopped: no DMA, nothing more from the debugger this launch
}

// 1: the title's address and whether the link is up.
LONG __thiscall Attach(INTERFACE *Self, ULONG ReceiveLength, ULONG TransmitLength, PUCHAR Mac, PULONG LinkUp) {
    memcpy(Mac, TitleMac, 6);
    *LinkUp = (PhyGetLinkState(FALSE) & 1) ? 1 : 0;
    return 0;
}

// 2: the title's callbacks; frames for it from now on.
void __thiscall SetClient(INTERFACE *Self, CLIENT *NewClient) {
    if (!Withdrawn && !Released) {
        Client = NewClient;
        Counts.Attached = true;
    }
}

// 3: no callbacks after this returns; its sent frames completed first.
void __thiscall Detach(INTERFACE *Self) {
    if (!Withdrawn && !Released)
        CompleteAll();
    Client = nullptr;
}

// 4: the debugger's addresses (titles never call it): Out +2 the debug MAC, +8 the debug IP.
void __thiscall DebugAddress(INTERFACE *Self, PUCHAR Out) {
    memset(Out, 0, 12);
}

// 5: a whole frame (header filled in) at a virtual address the title keeps until callback 0. Copied now; a frame that cannot go (no buffer, too long) is
// dropped and still completed.
void __thiscall Transmit(INTERFACE *Self, void *Context, const UCHAR *Frame, ULONG Length) {
    if (Withdrawn || Released)
        return;
    bool nested = gdb_stub::network_transport::InService(); // from the title's callback, inside the debugger's DPC: the stack is already held
    if (!nested && !gdb_stub::network_transport::LockStack()) {
        // The stack is busy this instant (a clock tick, the stub): the frame is dropped, as a full card would; the title's protocols send it again.
    } else {
        if (network::SendRawFrame(Frame, Length))
            Counts.FramesOut++;
        if (!nested)
            gdb_stub::network_transport::UnlockStack();
    }
    if (CompletionsCount < COMPLETIONS) {
        Completions[(CompletionsStart + CompletionsCount) % COMPLETIONS] = Context;
        CompletionsCount++;
    }
}

// 6: room to send one more frame now.
BOOLEAN __thiscall CanTransmit(INTERFACE *Self) {
    bool room = !Withdrawn && !Released && CompletionsCount < COMPLETIONS && network::CanSendRawFrame();
    if (!room)
        NotifyRoom = true;
    return room;
}

// 7: a new station address for the title: the requested one when it is a unicast address (not all zero), else the one method 1 gave; written back to the
// title's own field (Current), which it does not update itself.
void __thiscall SetMac(INTERFACE *Self, const UCHAR *Requested, PUCHAR Current) {
    static const UCHAR zero[6] = {};
    const UCHAR *mac = Requested && memcmp(Requested, zero, 6) != 0 && !(Requested[0] & 1) ? Requested : TitleMacAtStart;
    memcpy(TitleMac, mac, 6);
    if (!Withdrawn && !Released && gdb_stub::network_transport::LockStack()) {
        network::SetTitleMac(TitleMac);
        gdb_stub::network_transport::UnlockStack();
    }
    memcpy(Current, TitleMac, 6);
}

// 8: everything handed to method 5 sent and completed (the title's shutdown, at DISPATCH_LEVEL): polled, bounded.
void __thiscall Drain(INTERFACE *Self) {
    if (!Withdrawn && !Released)
        CompleteAll();
}

const void *const METHODS[9] = {(void *)ReleaseCard, (void *)Attach, (void *)SetClient, (void *)Detach, (void *)DebugAddress,
                                (void *)Transmit,    (void *)CanTransmit, (void *)SetMac, (void *)Drain};

} // namespace

void Publish(const UCHAR Mac[6]) {
    memcpy(TitleMacAtStart, Mac, 6);
    memcpy(TitleMac, Mac, 6);
    Client = nullptr;
    CompletionsStart = CompletionsCount = 0;
    NotifyRoom = Withdrawn = Released = false;
    Counts = {};
    Interface = {METHODS, SIGNATURE, VERSION_WORD, VERSION};
    SetPublished(&Interface);
}

void FrameForTitle(const uint8_t *Frame, uint32_t Length, bool Group) {
    CLIENT *client = Client;
    if (!client || !gdb_stub::network_transport::InService() || Length <= 14 || Withdrawn || Released)
        return; // not at DISPATCH_LEVEL in the DPC (the title is frozen or not listening), or an empty frame
    const uint8_t *payload = Frame + 14;
    ULONG length = Length - 14;
    ULONG etherType = (ULONG)Frame[12] | (ULONG)Frame[13] << 8; // as it lies in the frame, read little-endian (IPv4: 0x0008)
    if ((ULONG)(Frame[12] << 8 | Frame[13]) < 0x0600) { // 802.3 (a length, not a type): only with an LLC/SNAP header, which comes off
        static const UCHAR snap[6] = {0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00};
        if (length < 8 || memcmp(payload, snap, 6) != 0)
            return;
        etherType = (ULONG)payload[6] | (ULONG)payload[7] << 8;
        payload += 8;
        length -= 8;
    }
    Counts.FramesIn++;
    ((RECEIVE_FUNCTION)client->Table[1])(client, Group ? KIND_GROUP : KIND_UNICAST, payload, length, etherType);
}

void AfterPoll() {
    if (Withdrawn || Released)
        return;
    // Sent frames are copied at once, so the title's buffers are free: every pending completion goes now (the title's own frames never wait on the card).
    Complete(COMPLETIONS);
    CLIENT *client = Client;
    if (NotifyRoom && client && network::CanSendRawFrame() && CompletionsCount < COMPLETIONS) {
        NotifyRoom = false;
        ((ROOM_FUNCTION)client->Table[2])(client);
    }
}

void Withdraw() {
    if (!Withdrawn && !Released)
        CompleteAll();
    Client = nullptr;
    SetPublished(nullptr);
    Withdrawn = true;
}

bool CardReleased() {
    return Released;
}

USE Use() {
    return Counts;
}

} // namespace title_network
