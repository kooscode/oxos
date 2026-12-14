// oxos_usb's own driver for the real USB0 (OHCI 1.0a, spec/oxos_internal/50 §7), polled every millisecond from the virtual controller's
// frame DPC: no interrupt. One page of kept low memory holds its HCCA, descriptors and buffers. Devices are found on the root ports and on hubs (an original
// controller is a hub with its pad on port 1; the 1.0 console has an internal hub on root port 1 with the console ports behind it) and set up one at a time
// on the one control pipe: port reset, device descriptor, address, configuration. Hub ports are polled with GET_STATUS. A pad gets the player of its
// console port ((port - 1) XOR 2, spec/stock/32 §7.5), or when that player already has a pad (several pads on a hub on one port) the next free player
// (spec/oxos_internal/50 §7), and its own interrupt endpoints in the periodic list:
// - an original pad (an XID interface, class 0x58): its 20-byte reports passed on as they are, rumble sent to its OUT endpoint as the title sends it;
// - a wired GIP pad (Xbox One / Series: class 0xFF, subclass 0x47, protocol 0xD0): started as Roasted's OG-AmpJack and the Linux xpad driver start one
//   (github.com/Roasted-Codes/OG-AmpJack; §8.2), its input frames (command 0x20) turned into original pad reports, rumble turned into GIP rumble frames;
// - a DualSense (PS5 pad, Sony 054C:0CE6, its HID interface): its input report 0x01 turned into original pad reports, rumble and a light bar colour for
//   its player sent in its output report 0x02 (spec/oxos_internal/50 §8.3: observed on the pad);
// - a wired Xbox 360 / XInput pad (class 0xFF, subclass 0x5D, protocol 0x01; adapters in XInput mode are one too; spec/oxos_internal/50 §8.5): a vendor
//   request some third-party pads need before they report (a failure ignored), its 20-byte input reports (00 14) turned into original pad reports, rumble
//   as 00 08 00 big small, the player's LED quadrant as 01 03 (6 + player).
// Never send XID requests (XID descriptor, GET_REPORT, strings) to a GIP pad: it goes silent until it is replugged, even over a reboot (1.6, 2026-12-02).
#include "real_usb.h"

namespace real_usb {

namespace {

// --- The controller's registers (OHCI 1.0a §7)
constexpr ULONG HC_CONTROL = 0x04, HC_COMMAND_STATUS = 0x08, HC_INTERRUPT_STATUS = 0x0C, HC_INTERRUPT_DISABLE = 0x14, HC_HCCA = 0x18,
                HC_CONTROL_HEAD_ED = 0x20, HC_BULK_HEAD_ED = 0x28, HC_FM_INTERVAL = 0x34, HC_PERIODIC_START = 0x40, HC_LS_THRESHOLD = 0x44,
                HC_RH_DESCRIPTOR_A = 0x48, HC_RH_STATUS = 0x50, HC_RH_PORT_STATUS = 0x54;
constexpr ULONG ROOT_PORTS = 4;
constexpr ULONG PORT_CCS = 0x01, PORT_PRS = 0x10, PORT_LSDA = 0x200, PORT_CSC = 0x10000, PORT_PRSC = 0x100000;
constexpr ULONG CONTROL_OPERATIONAL = 0x80, CONTROL_PLE = 0x04, CONTROL_CLE = 0x10, STATUS_CLF = 0x02;

// --- The page: the HCCA, the control pipe, then one block per player's pad
constexpr ULONG OFF_HCCA = 0x000, OFF_ED_CONTROL = 0x100;
constexpr ULONG OFF_TD_SETUP = 0x140, OFF_TD_DATA = 0x150, OFF_TD_STATUS = 0x160, OFF_TD_CONTROL_TAIL = 0x170;
constexpr ULONG OFF_SETUP = 0x200, OFF_CONTROL_DATA = 0xC00; // the data stage at the end of the page: up to CONTROL_DATA_MAX bytes
constexpr ULONG OFF_PADS = 0x400, PAD_BLOCK = 0x100; // per pad: IN ED, OUT ED, IN TD and tail, OUT TD and tail, IN buffer, OUT buffer
constexpr ULONG PAD_ED_IN = 0x00, PAD_ED_OUT = 0x10, PAD_TD_IN = 0x20, PAD_TD_IN_TAIL = 0x30, PAD_TD_OUT = 0x40, PAD_TD_OUT_TAIL = 0x50,
                PAD_IN = 0x80, PAD_OUT = 0xC0;
constexpr ULONG CONTROL_DATA_MAX = 0x400, PACKET_MAX = 64, PAGE_BYTES = 0x1000; // configurations over 256 bytes exist (a 360 receiver's: 321)

// TD dword 0: bufferRounding, direction (SETUP 0, OUT 1, IN 2), no interrupt (7), data toggle, condition code "not accessed".
constexpr ULONG TD_ROUNDING = 1u << 18, TD_NO_INTERRUPT = 7u << 21, TD_CC_NOT_ACCESSED = 0xFu << 28;
constexpr ULONG TD_DATA0 = 2u << 24, TD_DATA1 = 3u << 24, TD_TOGGLE_FROM_ED = 0;
constexpr ULONG PID_SETUP = 0, PID_OUT = 1, PID_IN = 2;
constexpr ULONG ED_LOW_SPEED = 1u << 13, ED_SKIP = 1u << 14;

constexpr ULONG DEBOUNCE_MS = 100, RESET_RECOVERY_MS = 10, ADDRESS_RECOVERY_MS = 2, CONTROL_TIMEOUT_MS = 500, HUB_POLL_MS = 64, RESET_POLLS = 20;
constexpr ULONG MAX_RETRIES = 3;

// --- Hubs (USB 2.0 §11.24)
constexpr UCHAR CLASS_HUB = 0x09, CLASS_XID = 0x58, CLASS_HID = 0x03;
constexpr USHORT SONY = 0x054C, DUALSENSE = 0x0CE6, DUALSENSE_EDGE = 0x0DF2;
constexpr USHORT HUB_CONNECTION = 0x01, HUB_LOW_SPEED = 0x200, HUB_C_CONNECTION = 0x01, HUB_C_RESET = 0x10;
constexpr USHORT FEATURE_PORT_RESET = 4, FEATURE_PORT_POWER = 8, FEATURE_C_CONNECTION = 16, FEATURE_C_RESET = 20;

// --- GIP (the Xbox One / Series pad protocol)
constexpr UCHAR GIP_ACK = 0x01, GIP_ANNOUNCE = 0x02, GIP_INPUT = 0x20, GIP_OPTION_ACK = 0x10;
constexpr ULONG OUT_QUEUE = 8;

// --- Xbox 360 / XInput (wired): the pad interface, not the headset (0x03), security (class 0xFD) or wireless receiver (0x81) ones
constexpr UCHAR XINPUT_SUBCLASS = 0x5D, XINPUT_PROTOCOL = 0x01, XINPUT_LED_PLAYER_1 = 0x06;

constexpr ULONG MAX_DEVICES = 12, MAX_HUB_PORTS = 7;
constexpr UCHAR NONE = 0xFF;

enum class KIND : UCHAR {
    FREE,  // an unused slot
    NEW,   // being set up
    HUB,   // a configured hub, its ports powered and polled
    PAD,   // an original or GIP pad, running on its player's block
    OTHER, // anything else (a memory unit, a fifth pad: no player free): left alone until it is unplugged
};

// A device on the real bus; its USB address is its slot number + 1.
struct DEVICE {
    KIND Kind;
    UCHAR Parent;               // its hub's slot, NONE: a root port
    UCHAR Port;                 // the port on its hub or on the root hub (from 0)
    bool LowSpeed;
    UCHAR MaxPacket0;
    UCHAR Ports;                // hubs: their ports
    UCHAR Player;               // pads: their player
    UCHAR Retries;              // set-up attempts that failed
    USHORT VendorId, ProductId;
    UCHAR Child[MAX_HUB_PORTS]; // hubs: the slot of the device on each port, NONE: none
    ULONG NextPoll;             // hubs: the Tick of their next port poll
    bool AtStart;               // plugged in when the extension started: its pad starts without a toast
    bool FirstRoundDone;        // hubs: a poll of all their ports has ended (a device found later was plugged in later)
};

enum class PAD_TYPE : UCHAR { ORIGINAL, GIP, DUALSENSE, XBOX360 }; // an original pad (XID), a wired Xbox One / Series pad, a DualSense, a wired 360 pad

// A player's pad.
struct PAD {
    bool Running;
    bool Seen;                  // an input report has come
    PAD_TYPE Type;
    UCHAR Device;               // its device slot
    UCHAR InEndpoint, OutEndpoint; // OutEndpoint 0: none (an original pad without one gets no rumble)
    USHORT InPacket, OutPacket;
    UCHAR Report[20];           // its state as an original pad report
    UCHAR Sequence;             // GIP: the sequence number of the last frame sent
    UCHAR OutQueue[OUT_QUEUE][PACKET_MAX];
    UCHAR OutLength[OUT_QUEUE];
    ULONG OutHead, OutCount;
    bool OutBusy;
    USHORT RumbleLeft, RumbleRight; // the last rumble sent
    ULONG InReports, OutFrames, Errors; // counts for the log
};

// The set-up of one device, or a poll of one hub's ports: one at a time on the control pipe.
enum class STEP : UCHAR {
    NONE,
    DEBOUNCE,             // connected: 100 ms before the reset
    HUB_RESET,            // SET_FEATURE(PORT_RESET) to its hub
    RESET_WAIT,           // the root port's reset under way, or GET_STATUS polls of the hub port until it ends
    HUB_RESET_CLEAR,      // CLEAR_FEATURE(C_PORT_RESET)
    RECOVERY,             // 10 ms after the reset
    DEVICE_HEAD,          // GET_DESCRIPTOR(DEVICE) 8 bytes at address 0
    SET_ADDRESS,
    ADDRESS_RECOVERY,     // 2 ms after SET_ADDRESS
    DEVICE,               // GET_DESCRIPTOR(DEVICE) 18 bytes
    CONFIGURATION,        // GET_DESCRIPTOR(CONFIGURATION), the whole of it
    SET_CONFIGURATION,
    SET_AUDIO_INTERFACE,  // GIP: SET_INTERFACE(interface 1, alternate 0), as Linux xpad does for Series X|S pads
    XINPUT_START,         // Xbox 360: the vendor IN request (0xC1, 1, 0x0100, 0, 20) some third-party pads need; a failure ignored
    HUB_DESCRIPTOR,
    HUB_POWER,            // SET_FEATURE(PORT_POWER) on each port
    HUB_POWER_WAIT,
    HUB_STATUS,           // the hub poll: GET_STATUS of a port
    HUB_CLEAR_CONNECTION, // CLEAR_FEATURE(C_PORT_CONNECTION)
};

struct JOB {
    STEP Step;
    UCHAR Device;          // the device being set up, or the hub being polled
    UCHAR HubPort;         // hubs: the port being powered or polled
    bool Pending;          // a control transfer of this job is under way
    bool Connected;        // the hub poll: the port's connection
    ULONG Waited;          // milliseconds in this step
    ULONG Polls;           // GET_STATUS polls of a hub port in reset
    ULONG PowerOnMs;       // hubs: the ports' power-on time
    // What the descriptors showed.
    UCHAR Configuration;
    PAD_TYPE Type;
    bool Hub, Pad;
    bool Sony;             // a DualSense: its HID interface is the pad's
    UCHAR InEndpoint, OutEndpoint;
    USHORT InPacket, OutPacket;
};

volatile UCHAR *Hc;        // the real registers (the trap's alias)
PUCHAR Page;               // the extension's page (uncached)
ULONG PagePhysical;        // its physical address (the controller's view)
bool InternalHub;          // a 1.0 console: the console ports are those of the hub on root port 1
ULONG Tick;                // milliseconds since Start
DEVICE Devices[MAX_DEVICES]; // the devices on the bus, by slot
UCHAR RootChild[ROOT_PORTS]; // the device on each root port, NONE: none
// Each root port had its device when the extension started: connected within START_WINDOW_MS of Start and never disconnected since.
bool RootAtStart[ROOT_PORTS];
constexpr ULONG START_WINDOW_MS = 200;
PAD Pads[PLAYERS];          // each player's pad
JOB Job;                   // the set-up or hub poll under way
bool ControlBusy;          // a control transfer is on the control pipe
ULONG ControlLength;       // the data stage's length asked for
volatile ULONG ControlErrors, DevicesSetUp; // counts for the log

ULONG Register(ULONG Offset) {
    return *(volatile ULONG *)(Hc + Offset);
}

void SetRegister(ULONG Offset, ULONG Value) {
    *(volatile ULONG *)(Hc + Offset) = Value;
}

volatile ULONG *Dwords(ULONG Offset) {
    return (volatile ULONG *)(Page + Offset);
}

ULONG Physical(ULONG Offset) {
    return PagePhysical + Offset;
}

ULONG PadBlock(ULONG Player) {
    return OFF_PADS + Player * PAD_BLOCK;
}

UCHAR Address(UCHAR Device) {
    return (UCHAR)(Device + 1);
}

void SetTd(ULONG Offset, ULONG Flags, ULONG Buffer, ULONG Length, ULONG Next) {
    volatile ULONG *td = Dwords(Offset);
    td[0] = Flags | TD_NO_INTERRUPT | TD_CC_NOT_ACCESSED;
    td[1] = Length ? Physical(Buffer) : 0;
    td[2] = Physical(Next);
    td[3] = Length ? Physical(Buffer) + Length - 1 : 0;
}

void SetEd(ULONG Offset, ULONG Address, ULONG Endpoint, ULONG Direction, ULONG Packet, bool LowSpeed, bool Skip) {
    Dwords(Offset)[0] = Address | Endpoint << 7 | Direction << 11 | (LowSpeed ? ED_LOW_SPEED : 0) | (Skip ? ED_SKIP : 0) | Packet << 16;
}

// --- The control pipe

// A control transfer to the device at Address; its end is seen by ControlDone.
void StartControl(UCHAR Address, UCHAR MaxPacket, bool LowSpeed, UCHAR Type, UCHAR Request, USHORT Value, USHORT Index, USHORT Length) {
    UCHAR setup[8] = {Type, Request, (UCHAR)Value, (UCHAR)(Value >> 8), (UCHAR)Index, (UCHAR)(Index >> 8), (UCHAR)Length, (UCHAR)(Length >> 8)};
    for (ULONG i = 0; i < 8; i++) {
        Page[OFF_SETUP + i] = setup[i];
    }
    if (Length > CONTROL_DATA_MAX)
        Length = CONTROL_DATA_MAX;
    ControlLength = Length;
    bool in = Type & 0x80;
    SetTd(OFF_TD_SETUP, TD_DATA0 | PID_SETUP << 19, OFF_SETUP, 8, Length ? OFF_TD_DATA : OFF_TD_STATUS);
    if (Length)
        SetTd(OFF_TD_DATA, TD_DATA1 | (in ? PID_IN : PID_OUT) << 19 | TD_ROUNDING, OFF_CONTROL_DATA, Length, OFF_TD_STATUS);
    SetTd(OFF_TD_STATUS, TD_DATA1 | ((in && Length) ? PID_OUT : PID_IN) << 19, 0, 0, OFF_TD_CONTROL_TAIL);
    SetEd(OFF_ED_CONTROL, Address, 0, 0, MaxPacket, LowSpeed, false);
    volatile ULONG *ed = Dwords(OFF_ED_CONTROL);
    ed[1] = Physical(OFF_TD_CONTROL_TAIL);
    ed[2] = Physical(OFF_TD_SETUP);
    ed[3] = 0;
    SetRegister(HC_COMMAND_STATUS, STATUS_CLF);
    ControlBusy = true;
    Job.Pending = true;
    Job.Waited = 0;
}

// A control transfer of the job's to the device in slot Device (at address 0 before its SET_ADDRESS).
void Request(UCHAR Device, UCHAR Type, UCHAR Req, USHORT Value, USHORT Index, USHORT Length, bool AtAddressZero = false) {
    const DEVICE &d = Devices[Device];
    StartControl(AtAddressZero ? 0 : Address(Device), d.MaxPacket0, d.LowSpeed, Type, Req, Value, Index, Length);
}

// The control pipe taken back (its transfer given up).
void CancelControl() {
    volatile ULONG *ed = Dwords(OFF_ED_CONTROL);
    ed[0] |= ED_SKIP;
    ed[2] = Physical(OFF_TD_CONTROL_TAIL);
    ControlBusy = false;
}

// The control transfer's end: 1 done (Received: the data stage's bytes), -1 failed, 0 still running.
LONG ControlDone(ULONG &Received) {
    volatile ULONG *ed = Dwords(OFF_ED_CONTROL);
    ULONG head = ed[2];
    if (head & 1) { // halted: a stall or an error
        CancelControl();
        ControlErrors = ControlErrors + 1;
        return -1;
    }
    if ((head & ~0xFu) != Physical(OFF_TD_CONTROL_TAIL)) {
        if (Job.Waited <= CONTROL_TIMEOUT_MS)
            return 0;
        CancelControl();
        ControlErrors = ControlErrors + 1;
        return -1;
    }
    ControlBusy = false;
    Received = ControlLength;
    if (ControlLength) {
        ULONG cbp = Dwords(OFF_TD_DATA)[1];
        if (cbp)
            Received = cbp - Physical(OFF_CONTROL_DATA);
    }
    return 1;
}

// --- Pads

void QueueFrame(PAD &Pad, const UCHAR *Frame, ULONG Length) {
    if (Pad.OutCount >= OUT_QUEUE || Length > PACKET_MAX)
        return;
    ULONG slot = (Pad.OutHead + Pad.OutCount) % OUT_QUEUE;
    for (ULONG i = 0; i < Length; i++) {
        Pad.OutQueue[slot][i] = Frame[i];
    }
    Pad.OutLength[slot] = (UCHAR)Length;
    Pad.OutCount++;
}

void QueueGip(PAD &Pad, UCHAR Command, UCHAR Option, const UCHAR *Payload, UCHAR Length) {
    UCHAR frame[PACKET_MAX];
    frame[0] = Command;
    frame[1] = Option;
    frame[2] = ++Pad.Sequence ? Pad.Sequence : ++Pad.Sequence; // never 0
    frame[3] = Length;
    for (ULONG i = 0; i < Length; i++) {
        frame[4 + i] = Payload[i];
    }
    QueueFrame(Pad, frame, 4u + Length);
}

// The GIP start-up, in the Linux xpad driver's order: power-on, the S init (its 15-byte payload, "US" at 7-8, switches a pad that was used over Bluetooth
// to USB), the LED on, the motors off; the OUT queue sends one frame at a time.
void StartGip(PAD &Pad) {
    static const UCHAR powerOn[1] = {0x00};
    static const UCHAR initS[15] = {0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x55, 0x53, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static const UCHAR led[3] = {0x00, 0x01, 0x14};
    static const UCHAR motorsOff[9] = {0x00, 0x0F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    QueueGip(Pad, 0x05, 0x20, powerOn, sizeof(powerOn));
    QueueGip(Pad, 0x05, 0x20, initS, sizeof(initS));
    QueueGip(Pad, 0x0A, 0x20, led, sizeof(led));
    QueueGip(Pad, 0x09, 0x00, motorsOff, sizeof(motorsOff));
}

// A GIP input frame as an original pad report. GIP byte 4: 0x04 Menu, 0x08 View, 0x10 A, 0x20 B, 0x40 X, 0x80 Y; byte 5: 0x01-0x08 the d-pad (up,
// down, left, right), 0x10 LB, 0x20 RB, 0x40 and 0x80 the stick clicks; the triggers, 10 bits, at 6 and 8; the sticks at 10-17. The report: byte 2
// 0x01-0x08 the d-pad, 0x10 START, 0x20 BACK, 0x40 and 0x80 the stick clicks; bytes 4-11 A B X Y BLACK WHITE LT RT; the sticks at 12-19. LB is WHITE,
// RB is BLACK.
void ConvertGipInput(const UCHAR *Data, UCHAR *Report) {
    UCHAR b0 = Data[4], b1 = Data[5];
    for (ULONG i = 0; i < 20; i++) {
        Report[i] = 0;
    }
    Report[1] = 20;
    Report[2] = (UCHAR)((b1 & 0x0F) | ((b0 & 0x04) ? 0x10 : 0) | ((b0 & 0x08) ? 0x20 : 0) | (b1 & 0xC0));
    Report[4] = (b0 & 0x10) ? 0xFF : 0;
    Report[5] = (b0 & 0x20) ? 0xFF : 0;
    Report[6] = (b0 & 0x40) ? 0xFF : 0;
    Report[7] = (b0 & 0x80) ? 0xFF : 0;
    Report[8] = (b1 & 0x20) ? 0xFF : 0;
    Report[9] = (b1 & 0x10) ? 0xFF : 0;
    Report[10] = (UCHAR)((Data[6] | Data[7] << 8) >> 2);
    Report[11] = (UCHAR)((Data[8] | Data[9] << 8) >> 2);
    for (ULONG i = 0; i < 8; i++) {
        Report[12 + i] = Data[10 + i];
    }
}

// A DualSense input report 0x01 as an original pad report: sticks at 1-4 (0-255, up 0), L2 and R2 at 5 and 6, the d-pad as a hat in byte 8's low bits
// (0 up, clockwise in eighths, 8 released) and □ ✕ ○ △ in its high bits; byte 9: L1, R1, L2, R2, Create, Options, L3, R3.
void ConvertDualSenseInput(const UCHAR *Data, UCHAR *Report) {
    static const UCHAR hat[9] = {0x01, 0x09, 0x08, 0x0A, 0x02, 0x06, 0x04, 0x05, 0x00}; // up, up+right, right, down+right, down, down+left, left, up+left
    UCHAR b8 = Data[8], b9 = Data[9];
    for (ULONG i = 0; i < 20; i++) {
        Report[i] = 0;
    }
    Report[1] = 20;
    Report[2] = (UCHAR)(hat[(b8 & 0x0F) < 9 ? (b8 & 0x0F) : 8] | ((b9 & 0x20) ? 0x10 : 0) | ((b9 & 0x10) ? 0x20 : 0) | (b9 & 0xC0));
    Report[4] = (b8 & 0x20) ? 0xFF : 0; // ✕: A
    Report[5] = (b8 & 0x40) ? 0xFF : 0; // ○: B
    Report[6] = (b8 & 0x10) ? 0xFF : 0; // □: X
    Report[7] = (b8 & 0x80) ? 0xFF : 0; // △: Y
    Report[8] = (b9 & 0x02) ? 0xFF : 0; // R1: BLACK
    Report[9] = (b9 & 0x01) ? 0xFF : 0; // L1: WHITE
    Report[10] = Data[5];
    Report[11] = Data[6];
    for (ULONG i = 0; i < 4; i++) {
        LONG v = (LONG)Data[1 + i] * 257;
        SHORT axis = (SHORT)((i & 1) ? 32767 - v : v - 32768); // Y: the original pad's up is positive
        Report[12 + 2 * i] = (UCHAR)axis;
        Report[13 + 2 * i] = (UCHAR)((USHORT)axis >> 8);
    }
}

// A DualSense output report 0x02: the motors (flags 0x03) and the light bar (flag 0x04).
void QueueDualSense(PAD &Pad, UCHAR Strong, UCHAR Weak, const UCHAR *Colour) {
    UCHAR report[48] = {0x02};
    report[1] = 0x03;
    report[3] = Weak;
    report[4] = Strong;
    if (Colour) {
        report[2] = 0x04;
        report[45] = Colour[0];
        report[46] = Colour[1];
        report[47] = Colour[2];
    }
    QueueFrame(Pad, report, sizeof(report));
}

// The light bar taken over from the pad's own start-up glow (byte 39 flag 0x02, byte 42 0x02), then the player's colour and its player dots under the
// touchpad (byte 2 flag 0x10, byte 44: five dots, the PS5's patterns), the motors off.
void ShowDualSensePlayer(PAD &Pad, ULONG Player) {
    static const UCHAR colours[PLAYERS][3] = {{0, 255, 0}, {0, 0, 255}, {255, 0, 0}, {255, 255, 255}}; // players 1-4: green, blue, red, white
    static const UCHAR dots[PLAYERS] = {0x04, 0x0A, 0x15, 0x1B};
    UCHAR takeOver[48] = {0x02};
    takeOver[39] = 0x02;
    takeOver[42] = 0x02;
    QueueFrame(Pad, takeOver, sizeof(takeOver));
    UCHAR show[48] = {0x02};
    show[1] = 0x03; // the motors off
    show[2] = 0x04 | 0x10;
    show[44] = dots[Player];
    show[45] = colours[Player][0];
    show[46] = colours[Player][1];
    show[47] = colours[Player][2];
    QueueFrame(Pad, show, sizeof(show));
}

// A wired Xbox 360 input report (00 14) as an original pad report: byte 2 is the original's already (d-pad, START, BACK, the stick clicks); byte 3: LB
// 0x01, RB 0x02, guide 0x04, A 0x10, B 0x20, X 0x40, Y 0x80; LT and RT (0-255) at 4 and 5; LX LY RX RY 16-bit at 6-13, up positive as the original's. LB
// is WHITE, RB is BLACK, the guide button unused.
void ConvertXbox360Input(const UCHAR *Data, UCHAR *Report) {
    UCHAR b3 = Data[3];
    for (ULONG i = 0; i < 20; i++) {
        Report[i] = 0;
    }
    Report[1] = 20;
    Report[2] = Data[2];
    Report[4] = (b3 & 0x10) ? 0xFF : 0; // A
    Report[5] = (b3 & 0x20) ? 0xFF : 0; // B
    Report[6] = (b3 & 0x40) ? 0xFF : 0; // X
    Report[7] = (b3 & 0x80) ? 0xFF : 0; // Y
    Report[8] = (b3 & 0x02) ? 0xFF : 0; // RB: BLACK
    Report[9] = (b3 & 0x01) ? 0xFF : 0; // LB: WHITE
    Report[10] = Data[4];
    Report[11] = Data[5];
    for (ULONG i = 0; i < 8; i++) {
        Report[12 + i] = Data[6 + i];
    }
}

void HandleInput(PAD &Pad, const UCHAR *Data, ULONG Length) {
    if (Pad.Type == PAD_TYPE::XBOX360) {
        if (Length < 14 || Data[0] != 0x00 || Data[1] < 0x14) // not an input report (LED status 01 03, rumble status 03 03, headset 08 03, ...)
            return;
        ConvertXbox360Input(Data, Pad.Report);
        Pad.Seen = true;
        Pad.InReports++;
        return;
    }
    if (Pad.Type == PAD_TYPE::DUALSENSE) {
        if (Length < 11 || Data[0] != 0x01)
            return;
        ConvertDualSenseInput(Data, Pad.Report);
        Pad.Seen = true;
        Pad.InReports++;
        return;
    }
    if (Pad.Type == PAD_TYPE::ORIGINAL) {
        if (Length < 20 || Data[0] != 0 || Data[1] < 20)
            return;
        for (ULONG i = 0; i < 20; i++) {
            Pad.Report[i] = Data[i];
        }
        Pad.Seen = true;
        Pad.InReports++;
        return;
    }
    if (Length < 4)
        return;
    if (Data[0] == GIP_INPUT && Length >= 18) {
        ConvertGipInput(Data, Pad.Report);
        Pad.Seen = true;
        Pad.InReports++;
        return;
    }
    if (Data[1] & GIP_OPTION_ACK) { // a frame that asks for an acknowledgement (the guide button's, the announce)
        const UCHAR ack[9] = {0x00, Data[0], 0x20, (UCHAR)(Length - 4), 0x00, 0x00, 0x00, 0x00, 0x00};
        UCHAR frame[13] = {GIP_ACK, 0x20, Data[2], 0x09};
        for (ULONG i = 0; i < 9; i++) {
            frame[4 + i] = ack[i];
        }
        QueueFrame(Pad, frame, sizeof(frame));
    }
    // The pad announces itself when it starts, and again when it wakes from standby (its Xbox button after a quick reboot stopped the bus, 1.6,
    // 2026-12-05: it then flashes until it is started): the start-up again. A start-up sent before the announce is ignored.
    if (Data[0] == GIP_ANNOUNCE) {
        oxos_log("Real USB0: a GIP pad announced itself: started.");
        StartGip(Pad);
    }
}

void ArmIn(ULONG Player) {
    const PAD &pad = Pads[Player];
    ULONG block = PadBlock(Player);
    SetTd(block + PAD_TD_IN, TD_TOGGLE_FROM_ED | PID_IN << 19 | TD_ROUNDING, block + PAD_IN, pad.InPacket, block + PAD_TD_IN_TAIL);
    volatile ULONG *ed = Dwords(block + PAD_ED_IN);
    ed[2] = Physical(block + PAD_TD_IN) | (ed[2] & 2);
}

void PollPad(ULONG Player) {
    PAD &pad = Pads[Player];
    ULONG block = PadBlock(Player);
    volatile ULONG *in = Dwords(block + PAD_ED_IN);
    if (in[2] & 1) { // halted: started again; after a data toggle mismatch (CC 3) with the other toggle, else with DATA0
        pad.Errors++;
        in[2] = (Dwords(block + PAD_TD_IN)[0] >> 28) == 3 ? ((in[2] & 2) ^ 2) : 0;
        ArmIn(Player);
    } else if ((in[2] & ~0xFu) == Physical(block + PAD_TD_IN_TAIL)) {
        ULONG cbp = Dwords(block + PAD_TD_IN)[1], cc = Dwords(block + PAD_TD_IN)[0] >> 28;
        if (cc == 0)
            HandleInput(pad, Page + block + PAD_IN, cbp ? cbp - Physical(block + PAD_IN) : pad.InPacket);
        else
            pad.Errors++;
        ArmIn(Player);
    }
    if (!pad.OutEndpoint)
        return;
    volatile ULONG *out = Dwords(block + PAD_ED_OUT);
    if (pad.OutBusy && ((out[2] & 1) || (out[2] & ~0xFu) == Physical(block + PAD_TD_OUT_TAIL))) {
        if (out[2] & 1) {
            pad.Errors++;
            out[2] = Physical(block + PAD_TD_OUT_TAIL);
        }
        pad.OutBusy = false;
    }
    if (!pad.OutBusy && pad.OutCount) {
        ULONG length = pad.OutLength[pad.OutHead];
        for (ULONG i = 0; i < length; i++) {
            Page[block + PAD_OUT + i] = pad.OutQueue[pad.OutHead][i];
        }
        pad.OutHead = (pad.OutHead + 1) % OUT_QUEUE;
        pad.OutCount--;
        SetTd(block + PAD_TD_OUT, TD_TOGGLE_FROM_ED | PID_OUT << 19, block + PAD_OUT, length, block + PAD_TD_OUT_TAIL);
        out[2] = Physical(block + PAD_TD_OUT) | (out[2] & 2);
        pad.OutBusy = true;
        pad.OutFrames++;
    }
}

void StopPad(ULONG Player) {
    ULONG block = PadBlock(Player);
    SetEd(block + PAD_ED_IN, 0, 0, 2, 8, false, true);
    SetEd(block + PAD_ED_OUT, 0, 0, 1, 8, false, true);
    Pads[Player].Running = false;
    Pads[Player].Seen = false;
}

// The console port of a device: the root port, or on a 1.0 console the port of the internal hub, that it is behind; NONE when there is none.
UCHAR ConsolePort(UCHAR Device) {
    for (ULONG depth = 0; depth < 8; depth++) {
        const DEVICE &d = Devices[Device];
        if (d.Parent == NONE)
            return InternalHub ? NONE : d.Port; // on a 1.0 console a root port holds only the internal hub
        const DEVICE &parent = Devices[d.Parent];
        if (InternalHub && parent.Parent == NONE && parent.Port == 0)
            return d.Port;
        Device = d.Parent;
    }
    return NONE;
}

// A toast about a console port, "USB1: Xbox One" (3 s, bottom centre).
void ShowPortToast(ULONG Player, const char *What) {
    char text[OXOS_TOAST_LINE_MAX + 1];
    snprintf(text, sizeof(text), "USB%lu: %s", Player + 1, What);
    OXOS_TOAST toast = {text, OXOS_TOAST_BOTTOM_CENTRE, 3, 0};
    NTSTATUS status = oxos_toast_enqueue(toast);
    if (!NT_SUCCESS(status)) // toasts switched off, the queue full, the title ending
        oxos_log("Real USB0: player %lu's toast not queued (0x%08lX).", Player + 1, (ULONG)status);
}

// The device in slot Device becomes its console port's pad, or when that player has one (several pads on a hub on one port) the next free player's;
// false when no player is free.
bool StartPad(UCHAR Device) {
    UCHAR port = ConsolePort(Device);
    if (port >= PLAYERS)
        return false;
    ULONG home = port ^ 2u, player = PLAYERS;
    for (ULONG i = 0; i < PLAYERS && player == PLAYERS; i++) {
        if (!Pads[(home + i) % PLAYERS].Running)
            player = (home + i) % PLAYERS;
    }
    if (player == PLAYERS) {
        oxos_log("Real USB0: a pad on console port %u left alone: every player has a pad.", port + 1);
        return false;
    }
    PAD &pad = Pads[player];
    pad = {};
    pad.Running = true;
    pad.Type = Job.Type;
    pad.Device = Device;
    pad.InEndpoint = Job.InEndpoint;
    pad.OutEndpoint = Job.OutEndpoint;
    pad.InPacket = Job.InPacket;
    pad.OutPacket = Job.OutPacket;
    pad.Report[1] = 20;
    const DEVICE &d = Devices[Device];
    ULONG block = PadBlock(player);
    SetEd(block + PAD_ED_IN, Address(Device), pad.InEndpoint, 2, pad.InPacket, d.LowSpeed, false);
    Dwords(block + PAD_ED_IN)[1] = Physical(block + PAD_TD_IN_TAIL);
    Dwords(block + PAD_ED_IN)[2] = 0;
    SetEd(block + PAD_ED_OUT, Address(Device), pad.OutEndpoint, 1, pad.OutPacket ? pad.OutPacket : 8, d.LowSpeed, !pad.OutEndpoint);
    Dwords(block + PAD_ED_OUT)[1] = Physical(block + PAD_TD_OUT_TAIL);
    Dwords(block + PAD_ED_OUT)[2] = Physical(block + PAD_TD_OUT_TAIL);
    ArmIn(player);
    if (pad.Type == PAD_TYPE::GIP)
        StartGip(pad);
    if (pad.Type == PAD_TYPE::DUALSENSE)
        ShowDualSensePlayer(pad, player);
    if (pad.Type == PAD_TYPE::XBOX360) {
        const UCHAR led[3] = {0x01, 0x03, (UCHAR)(XINPUT_LED_PLAYER_1 + player)};
        QueueFrame(pad, led, sizeof(led));
    }
    Devices[Device].Player = (UCHAR)player;
    static const char *const types[] = {"an original", "a GIP", "a DualSense", "an Xbox 360"};
    oxos_log("Real USB0: %s pad %04x:%04x (address %u) on console port %u is player %lu.", types[(ULONG)pad.Type], d.VendorId, d.ProductId,
             Address(Device), port + 1, player + 1);
    // A toast for a pad plugged in while the extension runs, "USB1: Xbox One" (user, 2026-12-05): a pad that is plugged in but not taken shows none. The
    // pads plugged in when it started come without one.
    static const char *const names[] = {"OG Xbox", "Xbox One", "PS5", "Xbox 360"};
    if (!d.AtStart)
        ShowPortToast(player, names[(ULONG)pad.Type]);
    return true;
}

// --- Devices

UCHAR AllocateDevice(UCHAR Parent, UCHAR Port) {
    for (UCHAR i = 0; i < MAX_DEVICES; i++) {
        if (Devices[i].Kind != KIND::FREE)
            continue;
        DEVICE &d = Devices[i];
        d = {};
        d.Kind = KIND::NEW;
        d.Parent = Parent;
        d.Port = Port;
        d.MaxPacket0 = 8;
        d.Player = NONE;
        d.AtStart = Parent == NONE ? RootAtStart[Port] : Devices[Parent].AtStart && !Devices[Parent].FirstRoundDone;
        for (UCHAR &child : d.Child) {
            child = NONE;
        }
        if (Parent == NONE)
            RootChild[Port] = i;
        else
            Devices[Parent].Child[Port] = i;
        return i;
    }
    return NONE;
}

// The device in slot Device gone (unplugged, or its hub gone): everything below it too.
void RemoveDevice(UCHAR Device) {
    DEVICE &d = Devices[Device];
    if (d.Kind == KIND::FREE)
        return;
    for (UCHAR child : d.Child) {
        if (child != NONE)
            RemoveDevice(child);
    }
    if (d.Kind == KIND::PAD && d.Player < PLAYERS && Pads[d.Player].Running && Pads[d.Player].Device == Device) {
        StopPad(d.Player);
        oxos_log("Real USB0: player %u's pad unplugged.", d.Player + 1);
        ShowPortToast(d.Player, "Unplugged");
    }
    if (Job.Step != STEP::NONE && Job.Device == Device) {
        if (ControlBusy)
            CancelControl();
        Job = {};
    }
    if (d.Parent == NONE)
        RootChild[d.Port] = NONE;
    else
        Devices[d.Parent].Child[d.Port] = NONE;
    d.Kind = KIND::FREE;
}

// The configuration's interfaces: a hub, an original pad's XID interface or a GIP interface, and the pad's interrupt endpoints.
void ReadConfiguration(const UCHAR *Config, ULONG Length) {
    Job.Pad = false;
    Job.InEndpoint = Job.OutEndpoint = 0;
    Job.InPacket = Job.OutPacket = 0;
    Job.Configuration = Length >= 6 ? Config[5] : 1;
    bool inPad = false;
    for (ULONG i = 0; i + 2 <= Length && Config[i] >= 2; i += Config[i]) {
        const UCHAR *d = Config + i;
        if (d[1] == 4 && i + 9 <= Length) { // an interface: the first pad interface, alternate setting 0
            Job.Hub |= d[5] == CLASS_HUB;
            bool gip = d[5] == 0xFF && d[6] == 0x47 && d[7] == 0xD0;
            bool sony = Job.Sony && d[5] == CLASS_HID;
            bool xinput = d[5] == 0xFF && d[6] == XINPUT_SUBCLASS && d[7] == XINPUT_PROTOCOL;
            inPad = !Job.Pad && d[3] == 0 && (gip || sony || xinput || d[5] == CLASS_XID);
            if (inPad) {
                Job.Pad = true;
                Job.Type = gip ? PAD_TYPE::GIP : sony ? PAD_TYPE::DUALSENSE : xinput ? PAD_TYPE::XBOX360 : PAD_TYPE::ORIGINAL;
            }
        } else if (d[1] == 5 && inPad && i + 7 <= Length && (d[3] & 3) == 3) { // an interrupt endpoint of it
            USHORT packet = (USHORT)((d[4] | d[5] << 8) & 0x7FF);
            if (packet > PACKET_MAX)
                packet = PACKET_MAX;
            if (d[2] & 0x80) {
                Job.InEndpoint = d[2] & 0x0F;
                Job.InPacket = packet;
            } else {
                Job.OutEndpoint = d[2] & 0x0F;
                Job.OutPacket = packet;
            }
        }
    }
    if (Job.Pad && !Job.InEndpoint)
        Job.Pad = false;
}

void EndJob() {
    Job = {};
}

void Fail(const char *Step) {
    DEVICE &d = Devices[Job.Device];
    if (++d.Retries > MAX_RETRIES) {
        d.Kind = KIND::OTHER;
        EndJob();
        return;
    }
    Job.Step = STEP::DEBOUNCE;
    Job.Waited = 0;
}

void StartDeviceJob(UCHAR Device) {
    Job = {};
    Job.Step = STEP::DEBOUNCE;
    Job.Device = Device;
}

void PollHubPort() {
    Request(Job.Device, 0xA3, 0, 0, Job.HubPort + 1, 4); // GET_STATUS(port)
    Job.Step = STEP::HUB_STATUS;
}

// The hub poll's port seen: a device gone or come; then the next port.
void HandleHubPort(bool Changed) {
    DEVICE &hub = Devices[Job.Device];
    UCHAR child = hub.Child[Job.HubPort];
    if (child != NONE && (!Job.Connected || Changed))
        RemoveDevice(child);
    if (Job.Connected && hub.Child[Job.HubPort] == NONE) {
        UCHAR device = AllocateDevice(Job.Device, Job.HubPort);
        if (device != NONE) {
            StartDeviceJob(device); // the hub's other ports are polled on its next round
            return;
        }
    }
    if (++Job.HubPort < hub.Ports) {
        PollHubPort();
        return;
    }
    hub.NextPoll = Tick + HUB_POLL_MS;
    hub.FirstRoundDone = true;
    EndJob();
}

// The next job when none runs: a new device on a root port, else a hub due for its poll.
void StartNextJob() {
    for (UCHAR p = 0; p < ROOT_PORTS; p++) {
        if (RootChild[p] == NONE && (Register(HC_RH_PORT_STATUS + 4 * p) & PORT_CCS)) {
            UCHAR device = AllocateDevice(NONE, p);
            if (device != NONE)
                StartDeviceJob(device);
            return;
        }
    }
    for (UCHAR i = 0; i < MAX_DEVICES; i++) {
        if (Devices[i].Kind == KIND::HUB && (LONG)(Tick - Devices[i].NextPoll) >= 0) {
            Job = {};
            Job.Device = i;
            Job.HubPort = 0;
            PollHubPort();
            return;
        }
    }
}

void FinishDevice(KIND Kind) {
    Devices[Job.Device].Kind = Kind;
    DevicesSetUp = DevicesSetUp + 1;
    EndJob();
}

// One step of the job. Answered: a control transfer of the job's ended (Done 1, or -1 failed; Received bytes).
void RunJob(bool Answered, LONG Done, ULONG Received) {
    DEVICE &d = Devices[Job.Device];
    const UCHAR *data = Page + OFF_CONTROL_DATA;
    bool failed = Answered && Done < 0;
    switch (Job.Step) {
    case STEP::NONE:
        return;
    case STEP::DEBOUNCE:
        if (Job.Waited < DEBOUNCE_MS)
            return;
        Job.Waited = 0;
        if (d.Parent == NONE) {
            SetRegister(HC_RH_PORT_STATUS + 4 * d.Port, PORT_PRS);
            Job.Step = STEP::RESET_WAIT;
        } else {
            Request(d.Parent, 0x23, 3, FEATURE_PORT_RESET, d.Port + 1, 0); // SET_FEATURE(PORT_RESET)
            Job.Step = STEP::HUB_RESET;
        }
        return;
    case STEP::HUB_RESET:
        if (!Answered)
            return;
        if (failed)
            return Fail("hub port reset");
        Job.Step = STEP::RESET_WAIT;
        Job.Waited = 0;
        Job.Polls = 0;
        return;
    case STEP::RESET_WAIT:
        if (d.Parent == NONE) {
            ULONG status = Register(HC_RH_PORT_STATUS + 4 * d.Port);
            if (status & PORT_PRSC) {
                SetRegister(HC_RH_PORT_STATUS + 4 * d.Port, PORT_PRSC);
                d.LowSpeed = status & PORT_LSDA;
                Job.Step = STEP::RECOVERY;
                Job.Waited = 0;
            } else if (Job.Waited > 100) {
                Fail("port reset");
            }
            return;
        }
        if (!Answered) {
            if (Job.Waited >= 10)
                Request(d.Parent, 0xA3, 0, 0, d.Port + 1, 4); // GET_STATUS(port)
            return;
        }
        if (failed || Received < 4)
            return Fail("hub port status");
        if ((data[2] | data[3] << 8) & HUB_C_RESET) {
            d.LowSpeed = (data[0] | data[1] << 8) & HUB_LOW_SPEED;
            Request(d.Parent, 0x23, 1, FEATURE_C_RESET, d.Port + 1, 0); // CLEAR_FEATURE(C_PORT_RESET)
            Job.Step = STEP::HUB_RESET_CLEAR;
        } else if (++Job.Polls > RESET_POLLS) {
            Fail("hub port reset (never ended)");
        }
        Job.Waited = 0;
        return;
    case STEP::HUB_RESET_CLEAR:
        if (!Answered)
            return;
        Job.Step = STEP::RECOVERY;
        Job.Waited = 0;
        return;
    case STEP::RECOVERY:
        if (Job.Waited < RESET_RECOVERY_MS)
            return;
        d.MaxPacket0 = 8;
        Request(Job.Device, 0x80, 6, 0x0100, 0, 8, true);
        Job.Step = STEP::DEVICE_HEAD;
        return;
    case STEP::DEVICE_HEAD:
        if (!Answered)
            return;
        if (failed || Received < 8)
            return Fail("GET_DESCRIPTOR(DEVICE, 8)");
        d.MaxPacket0 = data[7] ? data[7] : 8;
        Request(Job.Device, 0x00, 5, Address(Job.Device), 0, 0, true);
        Job.Step = STEP::SET_ADDRESS;
        return;
    case STEP::SET_ADDRESS:
        if (!Answered)
            return;
        if (failed)
            return Fail("SET_ADDRESS");
        Job.Step = STEP::ADDRESS_RECOVERY;
        Job.Waited = 0;
        return;
    case STEP::ADDRESS_RECOVERY:
        if (Job.Waited < ADDRESS_RECOVERY_MS)
            return;
        Request(Job.Device, 0x80, 6, 0x0100, 0, 18);
        Job.Step = STEP::DEVICE;
        return;
    case STEP::DEVICE:
        if (!Answered)
            return;
        if (failed || Received < 18)
            return Fail("GET_DESCRIPTOR(DEVICE)");
        d.VendorId = (USHORT)(data[8] | data[9] << 8);
        d.ProductId = (USHORT)(data[10] | data[11] << 8);
        Job.Hub = data[4] == CLASS_HUB;
        Job.Sony = d.VendorId == SONY && (d.ProductId == DUALSENSE || d.ProductId == DUALSENSE_EDGE);
        Request(Job.Device, 0x80, 6, 0x0200, 0, CONTROL_DATA_MAX);
        Job.Step = STEP::CONFIGURATION;
        return;
    case STEP::CONFIGURATION:
        if (!Answered)
            return;
        if (failed || Received < 9)
            return Fail("GET_DESCRIPTOR(CONFIGURATION)");
        ReadConfiguration(data, Received);
        if (!Job.Hub && !Job.Pad) {
            return FinishDevice(KIND::OTHER);
        }
        Request(Job.Device, 0x00, 9, Job.Configuration, 0, 0);
        Job.Step = STEP::SET_CONFIGURATION;
        return;
    case STEP::SET_CONFIGURATION:
        if (!Answered)
            return;
        if (failed)
            return Fail("SET_CONFIGURATION");
        if (Job.Hub) {
            Request(Job.Device, 0xA0, 6, 0x2900, 0, 9); // the hub descriptor
            Job.Step = STEP::HUB_DESCRIPTOR;
        } else if (Job.Type == PAD_TYPE::GIP) {
            Request(Job.Device, 0x01, 11, 0, 1, 0); // SET_INTERFACE(1, 0)
            Job.Step = STEP::SET_AUDIO_INTERFACE;
        } else if (Job.Type == PAD_TYPE::XBOX360) {
            Request(Job.Device, 0xC1, 1, 0x0100, 0, 20); // vendor IN, interface 0
            Job.Step = STEP::XINPUT_START;
        } else {
            FinishDevice(StartPad(Job.Device) ? KIND::PAD : KIND::OTHER);
        }
        return;
    case STEP::SET_AUDIO_INTERFACE:
        if (!Answered)
            return; // a pad without the interface stalls it: it starts all the same
        return FinishDevice(StartPad(Job.Device) ? KIND::PAD : KIND::OTHER);
    case STEP::XINPUT_START:
        if (!Answered)
            return; // a genuine pad stalls it: it starts all the same
        return FinishDevice(StartPad(Job.Device) ? KIND::PAD : KIND::OTHER);
    case STEP::HUB_DESCRIPTOR:
        if (!Answered)
            return;
        if (failed || Received < 6)
            return Fail("the hub descriptor");
        d.Ports = data[2] < MAX_HUB_PORTS ? data[2] : (UCHAR)MAX_HUB_PORTS;
        Job.PowerOnMs = data[5] * 2u;
        Job.HubPort = 0;
        if (!d.Ports)
            return FinishDevice(KIND::OTHER);
        Request(Job.Device, 0x23, 3, FEATURE_PORT_POWER, 1, 0);
        Job.Step = STEP::HUB_POWER;
        return;
    case STEP::HUB_POWER:
        if (!Answered)
            return;
        if (++Job.HubPort < d.Ports) {
            Request(Job.Device, 0x23, 3, FEATURE_PORT_POWER, Job.HubPort + 1, 0);
            return;
        }
        Job.Step = STEP::HUB_POWER_WAIT;
        Job.Waited = 0;
        return;
    case STEP::HUB_POWER_WAIT:
        if (Job.Waited < (Job.PowerOnMs > 100 ? Job.PowerOnMs : 100))
            return;
        d.NextPoll = Tick;
        return FinishDevice(KIND::HUB);
    case STEP::HUB_STATUS:
        if (!Answered)
            return;
        if (failed || Received < 4) {
            d.NextPoll = Tick + HUB_POLL_MS;
            return EndJob();
        }
        Job.Connected = (data[0] | data[1] << 8) & HUB_CONNECTION;
        if ((data[2] | data[3] << 8) & HUB_C_CONNECTION) {
            Request(Job.Device, 0x23, 1, FEATURE_C_CONNECTION, Job.HubPort + 1, 0);
            Job.Step = STEP::HUB_CLEAR_CONNECTION;
            return;
        }
        return HandleHubPort(false);
    case STEP::HUB_CLEAR_CONNECTION:
        if (!Answered)
            return;
        return HandleHubPort(true);
    }
}

} // namespace

bool Start(volatile UCHAR *Registers, bool OnInternalHub) {
    Hc = Registers;
    InternalHub = OnInternalHub;
    Page = (PUCHAR)MmAllocateContiguousMemoryEx(PAGE_BYTES, 0, OXOS_KEPT_MEMORY_HIGHEST, PAGE_BYTES, PAGE_READWRITE | PAGE_NOCACHE);
    if (!Page)
        return false;
    PagePhysical = MmGetPhysicalAddress(Page);
    for (ULONG i = 0; i < PAGE_BYTES; i++) {
        Page[i] = 0;
    }
    for (DEVICE &d : Devices) {
        d = {};
    }
    for (UCHAR &child : RootChild) {
        child = NONE;
    }
    for (bool &atStart : RootAtStart) {
        atStart = false;
    }
    for (PAD &pad : Pads) {
        pad = {};
    }
    Job = {};
    ControlBusy = false;
    Tick = 0;
    SetRegister(HC_INTERRUPT_DISABLE, 0xFFFFFFFF);
    SetRegister(HC_COMMAND_STATUS, 1); // HostControllerReset
    KeStallExecutionProcessor(20);
    // The periodic schedule, every frame: each player's IN ED, then its OUT ED, all skipped until a pad runs there.
    for (ULONG i = 0; i < 32; i++) {
        Dwords(OFF_HCCA)[i] = Physical(PadBlock(0) + PAD_ED_IN);
    }
    for (ULONG p = 0; p < PLAYERS; p++) {
        ULONG block = PadBlock(p);
        SetEd(block + PAD_ED_IN, 0, 0, 2, 8, false, true);
        SetEd(block + PAD_ED_OUT, 0, 0, 1, 8, false, true);
        Dwords(block + PAD_ED_IN)[3] = Physical(block + PAD_ED_OUT);
        Dwords(block + PAD_ED_OUT)[3] = p + 1 < PLAYERS ? Physical(PadBlock(p + 1) + PAD_ED_IN) : 0;
    }
    SetEd(OFF_ED_CONTROL, 0, 0, 0, 8, false, false);
    Dwords(OFF_ED_CONTROL)[1] = Physical(OFF_TD_CONTROL_TAIL);
    Dwords(OFF_ED_CONTROL)[2] = Physical(OFF_TD_CONTROL_TAIL);
    SetRegister(HC_HCCA, Physical(OFF_HCCA));
    SetRegister(HC_CONTROL_HEAD_ED, Physical(OFF_ED_CONTROL));
    SetRegister(HC_BULK_HEAD_ED, 0);
    SetRegister(HC_FM_INTERVAL, 0x27782EDF);
    SetRegister(HC_PERIODIC_START, 0x2A2F);
    SetRegister(HC_LS_THRESHOLD, 0x628);
    SetRegister(HC_RH_DESCRIPTOR_A, (Register(HC_RH_DESCRIPTOR_A) & 0xFF) | 0x1200); // no power switching, no over-current protection (as titles)
    SetRegister(HC_RH_STATUS, 0x10000);  // global power on
    SetRegister(HC_INTERRUPT_STATUS, 0xFFFFFFFF);
    SetRegister(HC_CONTROL, CONTROL_OPERATIONAL | CONTROL_PLE | CONTROL_CLE);
    oxos_log("Real USB0: running on its own page at %#lx (polled)%s.", PagePhysical, InternalHub ? ", the console ports behind the internal hub" : "");
    return true;
}

void Stop() {
    if (!Page)
        return;
    SetRegister(HC_INTERRUPT_DISABLE, 0xFFFFFFFF);
    SetRegister(HC_COMMAND_STATUS, 1);
    KeStallExecutionProcessor(20);
    MmFreeContiguousMemory(Page);
    Page = nullptr;
}

void Poll() {
    if (!Page)
        return;
    SetRegister(HC_INTERRUPT_STATUS, Register(HC_INTERRUPT_STATUS)); // the done head and the frame bits acknowledged: nothing waits on them
    Tick++;
    Job.Waited++;
    // Root ports: a device gone takes everything below it (our own port reset shows no connect change).
    for (UCHAR p = 0; p < ROOT_PORTS; p++) {
        ULONG status = Register(HC_RH_PORT_STATUS + 4 * p);
        if (status & PORT_CSC)
            SetRegister(HC_RH_PORT_STATUS + 4 * p, PORT_CSC);
        // What was plugged in at the start (the reset's own connect changes come in the first moments), and what is not any more.
        if (Tick <= START_WINDOW_MS && (status & PORT_CCS))
            RootAtStart[p] = true;
        else if (!(status & PORT_CCS) || (status & PORT_CSC))
            RootAtStart[p] = false;
        if (RootChild[p] != NONE && (!(status & PORT_CCS) || (status & PORT_CSC)))
            RemoveDevice(RootChild[p]); // unplugged, or plugged again: set up anew
    }
    for (ULONG p = 0; p < PLAYERS; p++) {
        if (Pads[p].Running)
            PollPad(p);
    }
    ULONG received = 0;
    LONG done = 0;
    if (ControlBusy) {
        done = ControlDone(received);
        if (!done)
            return;
    }
    bool answered = Job.Pending;
    Job.Pending = false;
    if (Job.Step == STEP::NONE)
        StartNextJob();
    else
        RunJob(answered, done, received);
}

bool HasPad(ULONG Player) {
    return Player < PLAYERS && Pads[Player].Running;
}

bool GetDukeReport(ULONG Player, UCHAR Report[20]) {
    if (!HasPad(Player))
        return false;
    for (ULONG i = 0; i < 20; i++) {
        Report[i] = Pads[Player].Seen ? Pads[Player].Report[i] : 0;
    }
    Report[0] = 0;
    Report[1] = 20;
    return true;
}

void SetRumble(ULONG Player, USHORT Left, USHORT Right) {
    if (!HasPad(Player))
        return;
    PAD &pad = Pads[Player];
    if (!pad.OutEndpoint || (Left == pad.RumbleLeft && Right == pad.RumbleRight))
        return;
    pad.RumbleLeft = Left;
    pad.RumbleRight = Right;
    if (pad.Type == PAD_TYPE::XBOX360) {
        const UCHAR report[8] = {0x00, 0x08, 0x00, (UCHAR)(Left >> 8), (UCHAR)(Right >> 8), 0x00, 0x00, 0x00}; // big (left) and small (right) motor
        QueueFrame(pad, report, sizeof(report));
    } else if (pad.Type == PAD_TYPE::DUALSENSE) {
        QueueDualSense(pad, (UCHAR)(Left >> 8), (UCHAR)(Right >> 8), nullptr);
    } else if (pad.Type == PAD_TYPE::GIP) {
        const UCHAR payload[9] = {0x00, 0x0F, 0x00, 0x00, (UCHAR)(Left >> 9), (UCHAR)(Right >> 9), 0xFF, 0x00, 0xFF}; // motors, strong, weak, duration
        QueueGip(pad, 0x09, 0x00, payload, sizeof(payload));
    } else {
        const UCHAR report[6] = {0x00, 0x06, (UCHAR)Left, (UCHAR)(Left >> 8), (UCHAR)Right, (UCHAR)(Right >> 8)};
        QueueFrame(pad, report, sizeof(report));
    }
}

} // namespace real_usb
