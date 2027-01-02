// The virtual OHCI controller a title drives in place of USB0 (spec/oxos_internal/50 §6). The title's register accesses come in through the register trap;
// a 1 ms timer DPC runs the frames (frame number, the periodic and control lists, the done queue) and calls the title's own interrupt routine, whose
// interrupt object the KeConnectInterrupt hook keeps aside. Each player with a real pad gets a virtual Controller S (a hub with the pad on its port 1,
// their descriptors those of a real one) on the player's port, plugged and unplugged as the real pad comes and goes. A memory unit shows as itself, where it
// is really plugged in: its requests and transfers are relayed to it (real_usb.h). OHCI 1.0a for the controller's
// behaviour; spec/stock/32 for what titles expect of it.
#include "virtual_ohci.h"
#include "real_usb.h"
#include "register_trap.h"
#include "remote_pad.h"

extern "C" OXOS_IMPORT ULONG XboxHardwareInfo; // its first field, Flags (bit 0: an MCPX of revision 0xB3 or older, the 1.0 console)

namespace virtual_ohci {

namespace {

// --- The controller (OHCI 1.0a)

constexpr ULONG USB0 = 0xFED00000;
constexpr ULONG PORTS = 4;
// A player's console port (from 0) is player XOR 2: a root port, or the 1.0 console's internal hub port (spec/stock/32 §7.5).
constexpr ULONG PLAYERS = real_usb::PLAYERS;
constexpr ULONG CONNECT_AFTER_FRAMES = 200; // the virtual controllers are plugged in no sooner than this long after the title starts the controller
constexpr ULONG RESET_FRAMES = 10;      // a port reset lasts this long
constexpr ULONG MAX_EDS_PER_LIST = 64, MAX_TDS_PER_ED = 8, MAX_ISR_CALLS = 4;

constexpr ULONG HC_REVISION = 0x00, HC_CONTROL = 0x04, HC_COMMAND_STATUS = 0x08, HC_INTERRUPT_STATUS = 0x0C, HC_INTERRUPT_ENABLE = 0x10,
                HC_INTERRUPT_DISABLE = 0x14, HC_HCCA = 0x18, HC_PERIOD_CURRENT_ED = 0x1C, HC_CONTROL_HEAD_ED = 0x20, HC_CONTROL_CURRENT_ED = 0x24,
                HC_BULK_HEAD_ED = 0x28, HC_BULK_CURRENT_ED = 0x2C, HC_DONE_HEAD = 0x30, HC_FM_INTERVAL = 0x34, HC_FM_REMAINING = 0x38,
                HC_FM_NUMBER = 0x3C, HC_PERIODIC_START = 0x40, HC_LS_THRESHOLD = 0x44, HC_RH_DESCRIPTOR_A = 0x48, HC_RH_DESCRIPTOR_B = 0x4C,
                HC_RH_STATUS = 0x50, HC_RH_PORT_STATUS = 0x54;
constexpr ULONG CONTROL_PLE = 0x04, CONTROL_CLE = 0x10, CONTROL_BLE = 0x20, CONTROL_HCFS_SHIFT = 6, HCFS_OPERATIONAL = 2, HCFS_SUSPEND = 3;
constexpr ULONG STATUS_HCR = 0x01, RH_STATUS_LPS = 0x01;
constexpr ULONG INT_WDH = 0x02, INT_SF = 0x04, INT_FNO = 0x20, INT_RHSC = 0x40, INT_MIE = 0x80000000;
constexpr ULONG PORT_CCS = 0x01, PORT_PES = 0x02, PORT_PRS = 0x10, PORT_PPS = 0x100, PORT_CSC = 0x10000, PORT_PRSC = 0x100000;
constexpr ULONG PORT_CHANGES = 0x1F0000;
constexpr ULONG HCCA_FRAME_NUMBER = 0x80, HCCA_DONE_HEAD = 0x84;
constexpr ULONG CC_NO_ERROR = 0, CC_STALL = real_usb::CC_STALL, CC_NOT_RESPONDING = real_usb::CC_NOT_RESPONDING, CC_DATA_UNDERRUN = 9;
constexpr ULONG PID_SETUP = 0, PID_OUT = 1, PID_IN = 2;

// The registers a title reads and writes.
struct REGISTERS {
    ULONG Control, CommandStatus, InterruptStatus, InterruptEnable, Hcca, PeriodCurrentEd, ControlHeadEd, ControlCurrentEd, BulkHeadEd, BulkCurrentEd,
        DoneHead, FmInterval, FmNumber, PeriodicStart, LsThreshold, RhDescriptorA, RhDescriptorB, Port[PORTS];
};

// The title's interrupt object, as the kernel lays it out (core.h KINTERRUPT): routine, context, IRQ, IRQL.
struct TITLE_INTERRUPT {
    BOOLEAN(NTAPI *ServiceRoutine)(PKINTERRUPT Interrupt, PVOID Context);
    PVOID ServiceContext;
    ULONG BusInterruptLevel;
    ULONG Irql;
    BOOLEAN Connected;
};

// --- The virtual Controller S: a hub with the pad on its port 1, each descriptor as a real Controller S answers (captured on the 1.6,
// spec/oxos_internal/50 §6.2)

// The controller's hub (045E:0288): its device and configuration descriptors and its hub descriptor (3 ports).
const UCHAR HUB_DEVICE_DESCRIPTOR[18] = {0x12, 0x01, 0x10, 0x01, 0x09, 0x00, 0x00, 0x08, 0x5e, 0x04, 0x88, 0x02, 0x21, 0x01, 0x00, 0x00, 0x00, 0x01};
const UCHAR HUB_CONFIGURATION[25] = {0x09, 0x02, 0x19, 0x00, 0x01, 0x01, 0x00, 0xa0, 0x32, 0x09, 0x04, 0x00, 0x00, 0x01, 0x09, 0x00, 0x00, 0x00,
                                     0x07, 0x05, 0x81, 0x03, 0x01, 0x00, 0xff};
const UCHAR HUB_DESCRIPTOR[9] = {0x09, 0x29, 0x03, 0x0d, 0x00, 0x16, 0x64, 0x02, 0x0e};
// The 1.0 console's internal hub (on root port 1 when XboxHardwareInfo.Flags bit 0 is set), captured on the debug kit (a TI hub, 0451:2046, 4 ports).
const UCHAR INTERNAL_HUB_DEVICE_DESCRIPTOR[18] = {0x12, 0x01, 0x10, 0x01, 0x09, 0x00, 0x00, 0x08, 0x51, 0x04, 0x46, 0x20, 0x25, 0x01, 0x00, 0x00, 0x00, 0x01};
const UCHAR INTERNAL_HUB_CONFIGURATION[25] = {0x09, 0x02, 0x19, 0x00, 0x01, 0x01, 0x00, 0xe0, 0x00, 0x09, 0x04, 0x00, 0x00, 0x01, 0x09, 0x00, 0x00, 0x00,
                                              0x07, 0x05, 0x81, 0x03, 0x01, 0x00, 0xff};
const UCHAR INTERNAL_HUB_DESCRIPTOR[9] = {0x09, 0x29, 0x04, 0x09, 0x00, 0x32, 0x64, 0x00, 0x1e};
// The pad (045E:0289): device and configuration descriptors, the XID descriptor (type 1, subtype 2), its input and output capabilities.
const UCHAR PAD_DEVICE_DESCRIPTOR[18] = {0x12, 0x01, 0x10, 0x01, 0x00, 0x00, 0x00, 0x08, 0x5e, 0x04, 0x89, 0x02, 0x21, 0x01, 0x00, 0x00, 0x00, 0x01};
const UCHAR PAD_CONFIGURATION[32] = {0x09, 0x02, 0x20, 0x00, 0x01, 0x01, 0x00, 0x80, 0x32, 0x09, 0x04, 0x00, 0x00, 0x02, 0x58, 0x42,
                                     0x00, 0x00, 0x07, 0x05, 0x81, 0x03, 0x20, 0x00, 0x04, 0x07, 0x05, 0x02, 0x03, 0x20, 0x00, 0x04};
const UCHAR XID_DESCRIPTOR[16] = {0x10, 0x42, 0x00, 0x01, 0x01, 0x02, 0x14, 0x06, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
const UCHAR INPUT_CAPABILITIES[20] = {0x00, 0x14, 0xff, 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
const UCHAR OUTPUT_CAPABILITIES[6] = {0x00, 0x06, 0xff, 0xff, 0xff, 0xff};
constexpr ULONG REPORT_BYTES = 20, RUMBLE_BYTES = 6; // an input report, a rumble report
// The controller's hub: the pad on its port 1 (the non-removable one), its two memory unit slots on ports 2 and 3.
constexpr ULONG MAX_HUB_PORTS = 4, PAD_HUB_PORT = 0, SLOT_HUB_PORT = 1, SLOTS = 2;
constexpr USHORT HUB_PORT_CONNECTION = 0x01, HUB_PORT_ENABLE = 0x02, HUB_PORT_POWER = 0x100; // a hub port's status bits
constexpr USHORT HUB_C_CONNECTION = 0x01, HUB_C_RESET = 0x10; // and its change bits

enum class KIND { HUB, PAD, UNIT }; // what a virtual device answers as (a memory unit: what the real one answers)

// One virtual USB device's state; a hub's ports and what is plugged into them.
struct DEVICE {
    KIND Kind;
    const UCHAR *HubDescriptor; // hubs: their hub descriptor (9 bytes; byte 2 the port count)
    UCHAR Address;        // its USB address (0 until SET_ADDRESS)
    UCHAR PendingAddress; // SET_ADDRESS takes effect after the status stage
    bool AddressPending;
    bool Configured;
    UCHAR Setup[8];       // the control transfer's setup packet
    UCHAR Response[real_usb::UNIT_DATA_MAX]; // its IN data
    ULONG ResponseLength, ResponseOffset;
    bool Stall;           // the control transfer's data and status stages stall
    bool Relayed;         // memory units: the control transfer is the real unit's to answer, and it has not yet
    ULONG Requests;       // control transfers, for the log
    USHORT PortStatus[MAX_HUB_PORTS], PortChange[MAX_HUB_PORTS]; // hubs: their ports (USB 2.0 §11.24.2.7)
    DEVICE *Child[MAX_HUB_PORTS];                                 // hubs: the device on each port
    DEVICE *Parent;       // the hub it is plugged into (null: a root port)
    ULONG ParentPort;     // its port there, or its root port
    ULONG Player;         // the controller it belongs to
    ULONG Unit;           // memory units: their number (real_usb.h)
};

// A player's virtual controller: its hub, with the pad on its port 1.
struct CONTROLLER {
    DEVICE Hub, Pad;
    DEVICE *Plugged;      // what is plugged into the player's console port: Hub, a memory unit with no controller, or null
};

ULONG HubPorts(const DEVICE &Hub) {
    return Hub.HubDescriptor[2];
}

// --- State (the trap callbacks, the frame DPC and the title's calls share it, touched with interrupts off)

volatile UCHAR *Real;               // the real USB0 registers (the trap's own mapping); null while not trapped
REGISTERS Hc;                       // the virtual controller's registers
ULONG PortResetLeft[PORTS];         // frames left in a port reset
ULONG DoneQueue;                    // completed TDs not yet handed to the title
volatile bool FramesOn;             // the frame timer is on: each frame sets it for the next
ULONG FramesRun;                    // virtual frames since the title made the controller operational
TITLE_INTERRUPT *TitleInterrupt;    // the title's USB0 interrupt object, kept aside
bool UseInternalHub;                // a 1.0 console (XboxHardwareInfo.Flags bit 0): the controllers behind an internal hub on root port 1
bool InternalHubPlugged;            // that hub is plugged in
DEVICE InternalHub;                 // the 1.0 console's internal hub
CONTROLLER Controllers[PLAYERS];    // the players' virtual controllers
DEVICE Units[real_usb::UNITS];      // the memory units, by number (real_usb.h)
UCHAR Rumble[RUMBLE_BYTES];         // the last rumble report
ULONG Reports, Rumbles;             // pad counts for the log
alignas(8) UCHAR TimerStorage[0x28]; // a KTIMER (the SDK declares the type only)
alignas(4) UCHAR DpcStorage[0x1C];   // a KDPC
volatile ULONG Frames, IsrCalls, TrapReads, TrapWrites; // counts for the log

ULONG DisableInterrupts() {
    ULONG flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags)::"memory");
    return flags;
}

void RestoreInterrupts(ULONG Flags) {
    if (Flags & 0x200)
        __asm__ volatile("sti" ::: "memory");
}

void ReadPhysical(ULONG Physical, void *Buffer, ULONG Bytes) {
    register_trap::ReadPhysical(Physical, Buffer, Bytes);
}

void WritePhysical(ULONG Physical, const void *Buffer, ULONG Bytes) {
    register_trap::WritePhysical(Physical, Buffer, Bytes);
}

// --- The player's pad as an original pad's 20-byte report (0x00 0x14, digital buttons, 0, 8 analog buttons, four 16-bit sticks): neutral until it reports;
// a remote pad's report merged in (remote_pad.h)

void BuildReport(ULONG Player, UCHAR *Report) {
    bool real = real_usb::GetDukeReport(Player, Report);
    if (remote_pad::MergeReport(Player, Report, real) || real)
        return;
    for (ULONG i = 0; i < REPORT_BYTES; i++) {
        Report[i] = 0;
    }
    Report[1] = REPORT_BYTES;
}

// --- The virtual pad's endpoints

void SetResponse(DEVICE &Device, const UCHAR *Data, ULONG Length, ULONG Asked) {
    ULONG n = Length < Asked ? Length : Asked;
    if (n > sizeof(Device.Response))
        n = sizeof(Device.Response);
    for (ULONG i = 0; i < n; i++) {
        Device.Response[i] = Data[i];
    }
    Device.ResponseLength = n;
}

// A device back to its power-on state (address 0, unconfigured); a hub's ports off and, with them, everything below it.
void ResetDevice(DEVICE &Device) {
    Device.Address = 0;
    Device.AddressPending = false;
    Device.Configured = false;
    Device.Stall = false;
    Device.ResponseLength = Device.ResponseOffset = 0;
    Device.Relayed = false;
    if (Device.Kind == KIND::UNIT)
        real_usb::ResetUnit(Device.Unit);
    if (Device.Kind != KIND::HUB)
        return;
    for (ULONG p = 0; p < MAX_HUB_PORTS; p++) {
        Device.PortStatus[p] = 0;
        Device.PortChange[p] = 0;
        if (Device.Child[p])
            ResetDevice(*Device.Child[p]);
    }
}

// A hub class request to Hub (USB 2.0 §11.24.2): true when it was one.
bool HandleHubRequest(DEVICE &Hub, UCHAR Type, UCHAR Request, USHORT Value, USHORT Index, USHORT Length) {
    static const UCHAR zero[4] = {0, 0, 0, 0};
    ULONG port = Index - 1;
    if (Type == 0xA0 && Request == 6) { // GET_DESCRIPTOR (hub)
        SetResponse(Hub, Hub.HubDescriptor, 9, Length);
        return true;
    }
    if (Type == 0xA0 && Request == 0) { // GET_STATUS (hub)
        SetResponse(Hub, zero, 4, Length);
        return true;
    }
    if (Type == 0x20) // SET_FEATURE / CLEAR_FEATURE (hub): nothing to do
        return true;
    if ((Type & 0x7F) != 0x23 || port >= HubPorts(Hub))
        return false;
    USHORT &status = Hub.PortStatus[port], &change = Hub.PortChange[port];
    if (Type == 0xA3 && Request == 0) { // GET_STATUS (port)
        UCHAR bytes[4] = {(UCHAR)status, (UCHAR)(status >> 8), (UCHAR)change, (UCHAR)(change >> 8)};
        SetResponse(Hub, bytes, 4, Length);
        return true;
    }
    if (Request == 3) { // SET_FEATURE (port)
        if (Value == 8) { // PORT_POWER: what is plugged in shows once the port has power
            status |= HUB_PORT_POWER;
            if (Hub.Child[port] && !(status & HUB_PORT_CONNECTION)) {
                status |= HUB_PORT_CONNECTION;
                change |= HUB_C_CONNECTION;
            }
        } else if (Value == 4 && (status & HUB_PORT_CONNECTION)) { // PORT_RESET: done at once
            status |= HUB_PORT_ENABLE;
            change |= HUB_C_RESET;
            if (Hub.Child[port])
                ResetDevice(*Hub.Child[port]);
        }
        return true;
    }
    if (Request == 1) { // CLEAR_FEATURE (port)
        if (Value == 1)
            status &= ~HUB_PORT_ENABLE;
        else if (Value == 8)
            status &= ~(HUB_PORT_POWER | HUB_PORT_ENABLE);
        else if (Value >= 16 && Value <= 20)
            change &= ~(1u << (Value - 16));
        return true;
    }
    return false;
}

// A setup packet to Device: the response prepared, or a stall.
void HandleSetup(DEVICE &Device) {
    UCHAR type = Device.Setup[0], request = Device.Setup[1];
    USHORT value = Device.Setup[2] | Device.Setup[3] << 8, index = Device.Setup[4] | Device.Setup[5] << 8, length = Device.Setup[6] | Device.Setup[7] << 8;
    Device.ResponseLength = 0;
    Device.ResponseOffset = 0;
    Device.Stall = false;
    Device.Relayed = false;
    Device.Requests++;
    static const UCHAR zero[2] = {0, 0};
    bool hub = Device.Kind == KIND::HUB;
    bool internal = &Device == &InternalHub;
    if (Device.Kind == KIND::UNIT && !(type == 0x00 && request == 5)) { // all but SET_ADDRESS is the real unit's, whose address stays
        if (!(type & 0x80) && length) { // data to the unit: no driver of a storage device sends any
            Device.Stall = true;
            return;
        }
        real_usb::StartUnitRequest(Device.Unit, Device.Setup);
        Device.Relayed = true;
        return;
    }
    if (type == 0x80 && request == 6 && value == 0x0100)
        SetResponse(Device, internal ? INTERNAL_HUB_DEVICE_DESCRIPTOR : hub ? HUB_DEVICE_DESCRIPTOR : PAD_DEVICE_DESCRIPTOR, 18, length);
    else if (type == 0x80 && request == 6 && (value >> 8) == 2) // every configuration here is 25 bytes (hubs) or 32 (the pad)
        SetResponse(Device, internal ? INTERNAL_HUB_CONFIGURATION : hub ? HUB_CONFIGURATION : PAD_CONFIGURATION, hub ? 25 : sizeof(PAD_CONFIGURATION), length);
    else if (type == 0x00 && request == 5) {
        Device.PendingAddress = (UCHAR)(value & 0x7F);
        Device.AddressPending = true;
    } else if (type == 0x00 && request == 9)
        Device.Configured = value != 0;
    else if (type == 0x80 && request == 8) { // GET_CONFIGURATION
        UCHAR configuration = Device.Configured ? 1 : 0;
        SetResponse(Device, &configuration, 1, length);
    } else if (type == 0x80 && request == 0) // GET_STATUS (device)
        SetResponse(Device, zero, 2, length);
    else if (hub) {
        if (!HandleHubRequest(Device, type, request, value, index, length))
            Device.Stall = true;
    } else if (type == 0xC1 && request == 6 && value == 0x4200)
        SetResponse(Device, XID_DESCRIPTOR, sizeof(XID_DESCRIPTOR), length);
    else if (type == 0xC1 && request == 1 && value == 0x0100)
        SetResponse(Device, INPUT_CAPABILITIES, sizeof(INPUT_CAPABILITIES), length);
    else if (type == 0xC1 && request == 1 && value == 0x0200)
        SetResponse(Device, OUTPUT_CAPABILITIES, sizeof(OUTPUT_CAPABILITIES), length);
    else if (type == 0xA1 && request == 1 && value == 0x0100) {
        UCHAR report[REPORT_BYTES];
        BuildReport(Device.Player, report);
        SetResponse(Device, report, REPORT_BYTES, length);
    } else if (type == 0x21 && request == 9 && value == 0x0200)
        ; // SET_REPORT: the rumble comes in the data stage
    else if ((type & 0x80) && request == 0) // GET_STATUS (interface, endpoint)
        SetResponse(Device, zero, 2, length);
    else if ((type & 0x7F) <= 2 && (request == 1 || request == 3 || request == 11))
        ; // CLEAR_FEATURE, SET_FEATURE, SET_INTERFACE: accepted
    else
        Device.Stall = true; // strings (it has none), anything else
}

enum class RESULT { DONE, STALL, NAK, NO_ANSWER }; // a transfer's outcome: moved, stalled, nothing to move yet, no device there

// Copies between the TD's buffer (CBP .. BE, two pages at most) and Data.
void CopyTdBuffer(ULONG Cbp, ULONG Be, UCHAR *Data, ULONG Bytes, bool ToTitle) {
    ULONG first = 0x1000 - (Cbp & 0xFFF);
    if (first > Bytes)
        first = Bytes;
    if (ToTitle)
        WritePhysical(Cbp, Data, first);
    else
        ReadPhysical(Cbp, Data, first);
    if (Bytes > first) {
        if (ToTitle)
            WritePhysical(Be & ~0xFFFu, Data + first, Bytes - first);
        else
            ReadPhysical(Be & ~0xFFFu, Data + first, Bytes - first);
    }
}

void TakeRumble(ULONG Player, ULONG Cbp, ULONG Be, ULONG Length) {
    UCHAR data[RUMBLE_BYTES] = {};
    ULONG n = Length < RUMBLE_BYTES ? Length : RUMBLE_BYTES;
    CopyTdBuffer(Cbp, Be, data, n, false);
    for (ULONG i = 0; i < RUMBLE_BYTES; i++) {
        Rumble[i] = data[i];
    }
    Rumbles++;
    real_usb::SetRumble(Player, (USHORT)(data[2] | data[3] << 8), (USHORT)(data[4] | data[5] << 8)); // 00 06, left, right
}

// The device on root port Port, or null.
DEVICE *RootDeviceAt(ULONG Port) {
    if (UseInternalHub)
        return Port == 0 && InternalHubPlugged ? &InternalHub : nullptr;
    return Controllers[Port ^ 2u].Plugged;
}

// Device can be reached: plugged in, and every hub above it configured with its port enabled, up to an enabled root port.
bool IsReachable(const DEVICE &Device) {
    if (!Device.Parent)
        return RootDeviceAt(Device.ParentPort) == &Device && (Hc.Port[Device.ParentPort] & PORT_PES);
    const DEVICE &hub = *Device.Parent;
    return hub.Child[Device.ParentPort] == &Device && hub.Configured && (hub.PortStatus[Device.ParentPort] & HUB_PORT_ENABLE) && IsReachable(hub);
}

// The device answering at Address (0: the one just reset), or null.
DEVICE *FindDevice(ULONG Address) {
    if (UseInternalHub && InternalHubPlugged && InternalHub.Address == Address && IsReachable(InternalHub))
        return &InternalHub;
    for (CONTROLLER &controller : Controllers) {
        if (!controller.Plugged)
            continue;
        if (controller.Hub.Address == Address && IsReachable(controller.Hub))
            return &controller.Hub;
        if (controller.Pad.Address == Address && IsReachable(controller.Pad))
            return &controller.Pad;
    }
    for (DEVICE &unit : Units) {
        if (unit.Address == Address && IsReachable(unit))
            return &unit;
    }
    return nullptr;
}

// Address is a memory unit's that was pulled: transfers to it end without an answer, as on a real bus, so that the title's driver gives them up.
bool IsPulledUnit(ULONG Address) {
    for (const DEVICE &unit : Units) {
        bool direct;
        if (Address && unit.Address == Address && !real_usb::HasUnit(unit.Unit, direct))
            return true;
    }
    return false;
}

// The real unit's answer to the control transfer under way: DONE with the response taken over, NAK while it works on it.
RESULT TakeUnitResponse(DEVICE &Device) {
    const UCHAR *data = nullptr;
    ULONG length = 0, code = real_usb::UnitRequestResult(Device.Unit, data, length);
    if (code == real_usb::CC_RUNNING)
        return RESULT::NAK;
    if (code)
        return code == CC_STALL ? RESULT::STALL : RESULT::NO_ANSWER;
    SetResponse(Device, data, length, length);
    Device.Relayed = false;
    if (Device.Setup[0] == 0x00 && Device.Setup[1] == 9) // SET_CONFIGURATION
        Device.Configured = Device.Setup[2] != 0;
    return RESULT::DONE;
}

// One transfer to Device: Pid on Endpoint, the TD's buffer of Length bytes. Actual: the bytes moved.
RESULT Transfer(DEVICE &Device, ULONG Endpoint, ULONG Pid, ULONG Cbp, ULONG Be, ULONG Length, ULONG &Actual) {
    Actual = 0;
    if (Endpoint == 0) {
        if (Pid == PID_SETUP) {
            if (Length < 8)
                return RESULT::STALL;
            CopyTdBuffer(Cbp, Be, Device.Setup, 8, false);
            HandleSetup(Device);
            Actual = 8;
            return RESULT::DONE;
        }
        if (Device.Stall)
            return RESULT::STALL;
        if (Device.Relayed) {
            RESULT answer = TakeUnitResponse(Device);
            if (answer != RESULT::DONE)
                return answer;
        }
        bool deviceToHost = Device.Setup[0] & 0x80;
        if (Pid == PID_IN && deviceToHost && Length) { // data stage
            ULONG left = Device.ResponseLength - Device.ResponseOffset, n = Length < left ? Length : left;
            CopyTdBuffer(Cbp, Be, Device.Response + Device.ResponseOffset, n, true);
            Device.ResponseOffset += n;
            Actual = n;
            return RESULT::DONE;
        }
        if (Pid == PID_OUT && !deviceToHost && Length) { // data stage (the pad's SET_REPORT: rumble)
            if (Device.Kind == KIND::PAD)
                TakeRumble(Device.Player, Cbp, Be, Length);
            Actual = Length;
            return RESULT::DONE;
        }
        // The status stage (zero length, the other direction): SET_ADDRESS takes effect now.
        if (Device.AddressPending) {
            Device.Address = Device.PendingAddress;
            Device.AddressPending = false;
        }
        return RESULT::DONE;
    }
    if (Device.Kind == KIND::HUB) {
        if (Endpoint != 1 || Pid != PID_IN)
            return RESULT::STALL;
        UCHAR bitmap = 0; // bit n: port n changed (bit 0: the hub itself)
        for (ULONG p = 0; p < HubPorts(Device); p++) {
            if (Device.PortChange[p])
                bitmap |= (UCHAR)(1u << (p + 1));
        }
        if (!bitmap || !Length)
            return RESULT::NAK;
        CopyTdBuffer(Cbp, Be, &bitmap, 1, true);
        Actual = 1;
        return RESULT::DONE;
    }
    if (Device.Kind == KIND::UNIT) // its bulk endpoints are served by the real unit (ProcessEd)
        return RESULT::STALL;
    if (Endpoint == 1 && Pid == PID_IN) {
        UCHAR report[REPORT_BYTES];
        BuildReport(Device.Player, report);
        ULONG n = Length < REPORT_BYTES ? Length : REPORT_BYTES;
        CopyTdBuffer(Cbp, Be, report, n, true);
        if (n == REPORT_BYTES)
            oxos_pad_report(Cbp, report); // the kernel's pads' state (in-game shortcuts, the last-resort reset): the real controller raises no interrupt
        Reports++;
        Actual = n;
        return RESULT::DONE;
    }
    if (Endpoint == 2 && Pid == PID_OUT) {
        TakeRumble(Device.Player, Cbp, Be, Length);
        Actual = Length;
        return RESULT::DONE;
    }
    return RESULT::STALL;
}

// --- Lists

// One endpoint descriptor: its TDs served while the virtual device answers, each completed one moved to the done queue. A memory unit's bulk endpoints go to
// the real unit.
void ProcessEd(ULONG EdPhysical) {
    ULONG ed[4];
    ReadPhysical(EdPhysical, ed, sizeof(ed));
    ULONG address = ed[0] & 0x7F, endpoint = (ed[0] >> 7) & 0xF, direction = (ed[0] >> 11) & 3;
    if (ed[0] & (1u << 15)) // isochronous
        return;
    DEVICE *device = FindDevice(address);
    if (device && device->Kind == KIND::UNIT && endpoint) {
        ULONG before = ed[2];
        real_usb::ServeUnitPipe(device->Unit, ed, DoneQueue);
        if (ed[2] != before)
            WritePhysical(EdPhysical + 8, &ed[2], 4);
        return;
    }
    if (ed[0] & (1u << 14)) { // sKip
        if (device && device->Relayed && (ed[1] & ~0xFu) != (ed[2] & ~0xFu)) { // the title gave its request to the unit up; an idle ED holds none
            real_usb::CancelUnitRequest(device->Unit);
            device->Relayed = false;
        }
        return;
    }
    ULONG tail = ed[1] & ~0xFu, head = ed[2] & ~0xFu, halted = ed[2] & 1, carry = (ed[2] >> 1) & 1;
    if (halted || head == tail)
        return;
    if (!device && !IsPulledUnit(address))
        return; // nothing answers at that address: the transfer stays pending
    for (ULONG n = 0; n < MAX_TDS_PER_ED && head != tail && !halted; n++) {
        ULONG td[4];
        ReadPhysical(head, td, sizeof(td));
        ULONG pid = (direction == 1) ? PID_OUT : (direction == 2) ? PID_IN : (td[0] >> 19) & 3;
        ULONG cbp = td[1], be = td[3];
        ULONG length = !cbp ? 0 : ((cbp & ~0xFFFu) == (be & ~0xFFFu) ? be - cbp + 1 : (0x1000 - (cbp & 0xFFF)) + (be & 0xFFF) + 1);
        ULONG actual = 0;
        RESULT result = device ? Transfer(*device, endpoint, pid, cbp, be, length, actual) : RESULT::NO_ANSWER;
        if (result == RESULT::NAK)
            break;
        ULONG toggle = (td[0] & (2u << 24)) ? (td[0] >> 24) & 1 : carry;
        ULONG cc = CC_NO_ERROR;
        if (result == RESULT::STALL || result == RESULT::NO_ANSWER) {
            cc = result == RESULT::STALL ? CC_STALL : CC_NOT_RESPONDING;
            halted = 1;
        } else {
            carry = toggle ^ 1;
            if (actual < length && pid == PID_IN && !(td[0] & (1u << 18))) { // short packet without bufferRounding
                cc = CC_DATA_UNDERRUN;
                halted = 1;
            }
        }
        ULONG next = td[2] & ~0xFu;
        td[0] = (td[0] & 0x03FFFFFF & ~(3u << 26)) | (cc << 28) | ((2u | (toggle ^ 1)) << 24);
        td[1] = (result == RESULT::DONE && actual < length) ? cbp + actual : 0;
        if (result == RESULT::DONE && actual < length && (cbp & 0xFFF) + actual >= 0x1000)
            td[1] = (be & ~0xFFFu) + ((cbp & 0xFFF) + actual - 0x1000);
        td[2] = DoneQueue;
        WritePhysical(head, td, sizeof(td));
        DoneQueue = head;
        head = next;
    }
    ULONG headWord = head | (carry << 1) | halted;
    WritePhysical(EdPhysical + 8, &headWord, 4);
}

void ProcessList(ULONG First) {
    for (ULONG ed = First, n = 0; ed && n < MAX_EDS_PER_LIST; n++) {
        ProcessEd(ed);
        ULONG next = 0;
        ReadPhysical(ed + 12, &next, 4);
        ed = next & ~0xFu;
    }
}

// --- Frames

void ResetPorts() {
    for (ULONG p = 0; p < PORTS; p++) {
        Hc.Port[p] = PORT_PPS;
        PortResetLeft[p] = 0;
    }
}

void ResetController() {
    for (ULONG unit = 0; unit < real_usb::UNITS; unit++) {
        real_usb::CancelUnit(unit); // the title may free its memory at once
    }
    ULONG ports[PORTS];
    for (ULONG p = 0; p < PORTS; p++) {
        ports[p] = Hc.Port[p];
    }
    Hc = {};
    for (ULONG p = 0; p < PORTS; p++) {
        Hc.Port[p] = ports[p] ? ports[p] : PORT_PPS; // the root hub keeps its ports over a software reset
    }
    Hc.Control = HCFS_SUSPEND << CONTROL_HCFS_SHIFT;
    Hc.FmInterval = 0x2EDF;
    Hc.RhDescriptorA = PORTS;
    DoneQueue = 0;
}

// A root port's connection changed (OHCI: CSC, and RHSC to the title).
void SetRootConnection(ULONG Port, bool Connected) {
    if (Connected)
        Hc.Port[Port] |= PORT_CCS;
    else
        Hc.Port[Port] &= ~(PORT_CCS | PORT_PES);
    Hc.Port[Port] |= PORT_CSC;
    Hc.InterruptStatus |= INT_RHSC;
}

// Device on Hub's port Port, or nothing (null). A port without power shows the connection once it gets power (HandleHubRequest).
void PlugIntoHub(DEVICE &Hub, ULONG Port, DEVICE *Device) {
    if (Hub.Child[Port] == Device)
        return;
    Hub.Child[Port] = Device;
    if (Device) {
        ResetDevice(*Device);
        Device->Parent = &Hub;
        Device->ParentPort = Port;
    }
    USHORT &status = Hub.PortStatus[Port];
    if (!(status & HUB_PORT_POWER))
        return;
    if (Device)
        status |= HUB_PORT_CONNECTION;
    else
        status &= ~(HUB_PORT_CONNECTION | HUB_PORT_ENABLE);
    Hub.PortChange[Port] |= HUB_C_CONNECTION;
}

// Device on the player's console port, or nothing (null).
void PlugIntoConsole(ULONG Player, DEVICE *Device) {
    ULONG port = Player ^ 2u;
    Controllers[Player].Plugged = Device;
    if (UseInternalHub)
        return PlugIntoHub(InternalHub, port, Device);
    if (Device) {
        ResetDevice(*Device);
        Device->Parent = nullptr;
        Device->ParentPort = port;
    }
    SetRootConnection(port, Device != nullptr);
}

// Each player's virtual controller plugged in while a real or a remote pad runs for the player or a memory unit is in one of its slots, and out when they
// go; its pad and its units come and go on its hub. A memory unit with no controller is plugged straight into the console port. What is plugged in stays until
// it goes: a remote pad waits while a memory unit has the console port, and the other way round.
void UpdatePlugs() {
    if (UseInternalHub && !InternalHubPlugged) {
        InternalHubPlugged = true;
        ResetDevice(InternalHub);
        SetRootConnection(0, true);
    }
    for (ULONG player = 0; player < PLAYERS; player++) {
        CONTROLLER &controller = Controllers[player];
        bool pad = real_usb::HasPad(player) || remote_pad::HasPad(player), slotUsed = false, direct = false;
        DEVICE *inSlot[SLOTS];
        for (ULONG slot = 0; slot < SLOTS; slot++) {
            bool isDirect;
            bool present = real_usb::HasUnit(player * SLOTS + slot, isDirect);
            direct |= present && isDirect;
            inSlot[slot] = present && !isDirect ? &Units[player * SLOTS + slot] : nullptr;
            slotUsed |= inSlot[slot] != nullptr;
        }
        DEVICE *unit = &Units[player * SLOTS];
        bool stays = controller.Plugged == &controller.Hub ? pad || slotUsed : controller.Plugged && direct;
        if (controller.Plugged && !stays) {
            PlugIntoConsole(player, nullptr);
            continue; // what else is there is plugged in at the next frame
        }
        if (!controller.Plugged && (pad || slotUsed || direct))
            PlugIntoConsole(player, pad || slotUsed ? &controller.Hub : unit);
        if (controller.Plugged != &controller.Hub)
            continue;
        PlugIntoHub(controller.Hub, PAD_HUB_PORT, pad ? &controller.Pad : nullptr);
        for (ULONG slot = 0; slot < SLOTS; slot++) {
            PlugIntoHub(controller.Hub, SLOT_HUB_PORT + slot, inSlot[slot]);
        }
    }
}

// The title turned the root ports' power off (HcRhStatus LPS, as a driver does when it stops the controller): everything is unplugged, and UpdatePlugs plugs
// it in again with a connect change, as on a first start. A driver that looks only at ports with a change would otherwise find nothing after a restart.
void PowerOffPorts() {
    ResetPorts();
    InternalHubPlugged = false;
    for (DEVICE *&child : InternalHub.Child) {
        child = nullptr;
    }
    for (CONTROLLER &controller : Controllers) {
        controller.Plugged = nullptr;
    }
}

void RunFrame() {
    real_usb::Poll();
    ULONG flags = DisableInterrupts();
    if (((Hc.Control >> CONTROL_HCFS_SHIFT) & 3) != HCFS_OPERATIONAL || !Hc.Hcca) {
        real_usb::EndUnitFrame(); // no bulk list runs
        RestoreInterrupts(flags);
        return;
    }
    Frames = Frames + 1;
    FramesRun++;
    ULONG old = Hc.FmNumber;
    Hc.FmNumber = (Hc.FmNumber + 1) & 0xFFFF;
    if ((old ^ Hc.FmNumber) & 0x8000)
        Hc.InterruptStatus |= INT_FNO;
    ULONG frameWord = Hc.FmNumber;
    WritePhysical(Hc.Hcca + HCCA_FRAME_NUMBER, &frameWord, 4);
    Hc.InterruptStatus |= INT_SF;
    // The virtual controllers plug in and out with the real pads, once the title has run the controller a while; port resets end after RESET_FRAMES.
    if (FramesRun >= CONNECT_AFTER_FRAMES)
        UpdatePlugs();
    for (ULONG p = 0; p < PORTS; p++) {
        if (PortResetLeft[p] && --PortResetLeft[p] == 0) {
            Hc.Port[p] = (Hc.Port[p] & ~PORT_PRS) | PORT_PRSC | ((Hc.Port[p] & PORT_CCS) ? PORT_PES : 0);
            Hc.InterruptStatus |= INT_RHSC;
            if (DEVICE *device = RootDeviceAt(p)) // the root device starts over, its ports off
                ResetDevice(*device);
        }
    }
    if (Hc.Control & CONTROL_PLE) {
        ULONG head = 0;
        ReadPhysical(Hc.Hcca + 4 * (Hc.FmNumber & 31), &head, 4);
        ProcessList(head & ~0xFu);
    }
    if (Hc.Control & CONTROL_CLE)
        ProcessList(Hc.ControlHeadEd);
    if (Hc.Control & CONTROL_BLE)
        ProcessList(Hc.BulkHeadEd);
    real_usb::EndUnitFrame();
    if (DoneQueue && !(Hc.InterruptStatus & INT_WDH)) {
        WritePhysical(Hc.Hcca + HCCA_DONE_HEAD, &DoneQueue, 4);
        DoneQueue = 0;
        Hc.InterruptStatus |= INT_WDH;
    }
    RestoreInterrupts(flags);
    // The title's interrupt, level-triggered: called at its IRQL while an enabled cause is pending.
    TITLE_INTERRUPT *interrupt = TitleInterrupt;
    if (!interrupt)
        return;
    KIRQL oldIrql = KfRaiseIrql((KIRQL)interrupt->Irql);
    for (ULONG i = 0; i < MAX_ISR_CALLS && (Hc.InterruptEnable & INT_MIE) && (Hc.InterruptStatus & Hc.InterruptEnable & ~INT_MIE); i++) {
        IsrCalls = IsrCalls + 1;
        interrupt->ServiceRoutine((PKINTERRUPT)interrupt, interrupt->ServiceContext);
    }
    KfLowerIrql(oldIrql);
}

// The next frame at the next clock tick: a timer fires at the first tick after its due time, so a period of 1 ms would come every 2 ms.
void SetFrameTimer() {
    LARGE_INTEGER due;
    due.QuadPart = -1;
    KeSetTimer((PKTIMER)TimerStorage, due, (PKDPC)DpcStorage);
}

void NTAPI FrameDpc(PKDPC, PVOID, PVOID, PVOID) {
    if (!FramesOn)
        return;
    SetFrameTimer();
    RunFrame();
}

// --- Registers (trap callbacks: interrupts are off)

ULONG ReadRegister(ULONG Offset) {
    switch (Offset) {
    case HC_REVISION: return 0x10;
    case HC_CONTROL: return Hc.Control;
    case HC_COMMAND_STATUS: return Hc.CommandStatus;
    case HC_INTERRUPT_STATUS: return Hc.InterruptStatus;
    case HC_INTERRUPT_ENABLE:
    case HC_INTERRUPT_DISABLE: return Hc.InterruptEnable;
    case HC_HCCA: return Hc.Hcca;
    case HC_PERIOD_CURRENT_ED: return Hc.PeriodCurrentEd;
    case HC_CONTROL_HEAD_ED: return Hc.ControlHeadEd;
    case HC_CONTROL_CURRENT_ED: return Hc.ControlCurrentEd;
    case HC_BULK_HEAD_ED: return Hc.BulkHeadEd;
    case HC_BULK_CURRENT_ED: return Hc.BulkCurrentEd;
    case HC_DONE_HEAD: return Hc.DoneHead;
    case HC_FM_INTERVAL: return Hc.FmInterval;
    case HC_FM_REMAINING: return 0x1000;
    case HC_FM_NUMBER: return Hc.FmNumber;
    case HC_PERIODIC_START: return Hc.PeriodicStart;
    case HC_LS_THRESHOLD: return Hc.LsThreshold;
    case HC_RH_DESCRIPTOR_A: return Hc.RhDescriptorA;
    case HC_RH_DESCRIPTOR_B: return Hc.RhDescriptorB;
    case HC_RH_STATUS: return 0;
    }
    if (Offset >= HC_RH_PORT_STATUS && Offset < HC_RH_PORT_STATUS + 4 * PORTS)
        return Hc.Port[(Offset - HC_RH_PORT_STATUS) / 4];
    return 0;
}

void WritePort(ULONG Port, ULONG Value) {
    ULONG &status = Hc.Port[Port];
    status &= ~(Value & PORT_CHANGES); // change bits: write 1 to clear
    if (Value & 0x01) // ClearPortEnable
        status &= ~PORT_PES;
    if ((Value & 0x02) && (status & PORT_CCS)) // SetPortEnable
        status |= PORT_PES;
    if ((Value & 0x10) && (status & PORT_CCS)) { // SetPortReset
        status |= PORT_PRS;
        PortResetLeft[Port] = RESET_FRAMES;
    }
    if (Value & 0x100) // SetPortPower
        status |= PORT_PPS;
}

void WriteRegister(ULONG Offset, ULONG Value) {
    switch (Offset) {
    case HC_CONTROL:
        if (((Value >> CONTROL_HCFS_SHIFT) & 3) == HCFS_OPERATIONAL && ((Hc.Control >> CONTROL_HCFS_SHIFT) & 3) != HCFS_OPERATIONAL)
            FramesRun = 0;
        Hc.Control = Value;
        return;
    case HC_COMMAND_STATUS:
        if (Value & STATUS_HCR) {
            ResetController();
            return;
        }
        Hc.CommandStatus |= Value & 0xE;
        return;
    case HC_INTERRUPT_STATUS: Hc.InterruptStatus &= ~Value; return;
    case HC_INTERRUPT_ENABLE: Hc.InterruptEnable |= Value; return;
    case HC_INTERRUPT_DISABLE: Hc.InterruptEnable &= ~Value; return;
    case HC_HCCA: Hc.Hcca = Value & ~0xFFu; return;
    case HC_CONTROL_HEAD_ED: Hc.ControlHeadEd = Value & ~0xFu; return;
    case HC_CONTROL_CURRENT_ED: Hc.ControlCurrentEd = Value & ~0xFu; return;
    case HC_BULK_HEAD_ED: Hc.BulkHeadEd = Value & ~0xFu; return;
    case HC_BULK_CURRENT_ED: Hc.BulkCurrentEd = Value & ~0xFu; return;
    case HC_FM_INTERVAL: Hc.FmInterval = Value; return;
    case HC_PERIODIC_START: Hc.PeriodicStart = Value; return;
    case HC_LS_THRESHOLD: Hc.LsThreshold = Value; return;
    case HC_RH_DESCRIPTOR_A: Hc.RhDescriptorA = (Value & ~0xFFu) | PORTS; return;
    case HC_RH_DESCRIPTOR_B: Hc.RhDescriptorB = Value; return;
    case HC_RH_STATUS:
        if (Value & RH_STATUS_LPS)
            PowerOffPorts();
        return;
    }
    if (Offset >= HC_RH_PORT_STATUS && Offset < HC_RH_PORT_STATUS + 4 * PORTS)
        WritePort((Offset - HC_RH_PORT_STATUS) / 4, Value);
}

ULONG TrapRead(ULONG Offset, ULONG Size) {
    TrapReads = TrapReads + 1;
    ULONG value = ReadRegister(Offset & ~3u) >> (8 * (Offset & 3));
    return Size == 4 ? value : value & ((1u << (8 * Size)) - 1);
}

void TrapWrite(ULONG Offset, ULONG Size, ULONG Value) {
    TrapWrites = TrapWrites + 1;
    if (Size != 4) { // a narrow write: merged into the register as read (no title does this; for safety)
        ULONG shift = 8 * (Offset & 3), mask = ((1u << (8 * Size)) - 1) << shift;
        Value = (ReadRegister(Offset & ~3u) & ~mask) | ((Value << shift) & mask);
    }
    WriteRegister(Offset & ~3u, Value);
}

// --- The title's interrupt

BOOLEAN NTAPI HookConnectInterrupt(PKINTERRUPT Interrupt) {
    auto interrupt = (TITLE_INTERRUPT *)Interrupt;
    if (interrupt && interrupt->BusInterruptLevel == 1) {
        ULONG flags = DisableInterrupts();
        TitleInterrupt = interrupt;
        interrupt->Connected = TRUE;
        RestoreInterrupts(flags);
        oxos_log("The title's USB0 interrupt (IRQL %lu) kept for the virtual controller.", interrupt->Irql);
        return TRUE;
    }
    return oxos_next(KeConnectInterrupt)(Interrupt);
}

BOOLEAN NTAPI HookDisconnectInterrupt(PKINTERRUPT Interrupt) {
    if (Interrupt && (TITLE_INTERRUPT *)Interrupt == TitleInterrupt) {
        ULONG flags = DisableInterrupts();
        TitleInterrupt->Connected = FALSE;
        TitleInterrupt = nullptr;
        RestoreInterrupts(flags);
        return TRUE;
    }
    return oxos_next(KeDisconnectInterrupt)(Interrupt);
}

} // namespace

bool Start() {
    ResetController();
    ResetPorts();
    // The topology: each player's controller is a hub with the pad on its port 1; on a 1.0 console (XboxHardwareInfo.Flags bit 0) behind the internal
    // hub on root port 1, on its port (player XOR 2) + 1; otherwise on root port (player XOR 2) + 1 (spec/stock/32 §7.5).
    UseInternalHub = XboxHardwareInfo & 1;
    InternalHubPlugged = false;
    InternalHub = {KIND::HUB, INTERNAL_HUB_DESCRIPTOR};
    for (ULONG player = 0; player < PLAYERS; player++) {
        CONTROLLER &controller = Controllers[player];
        controller = {};
        controller.Hub = {KIND::HUB, HUB_DESCRIPTOR};
        controller.Pad = {KIND::PAD};
        controller.Hub.Player = controller.Pad.Player = player;
    }
    for (ULONG unit = 0; unit < real_usb::UNITS; unit++) {
        Units[unit] = {KIND::UNIT};
        Units[unit].Unit = unit;
        Units[unit].Player = unit / SLOTS;
    }
    Real = register_trap::Trap(USB0, TrapRead, TrapWrite);
    if (!Real) {
        oxos_log("USB0 could not be taken over (no kept memory, or another extension has the trap handler).");
        return false;
    }
    // The real controller: the extension's own driver runs it (polled, its interrupts off).
    *(volatile ULONG *)(Real + HC_INTERRUPT_DISABLE) = 0xFFFFFFFF;
    *(volatile ULONG *)(Real + HC_COMMAND_STATUS) = STATUS_HCR;
    if (!real_usb::Start(Real, UseInternalHub) || !oxos_hook(KeConnectInterrupt, HookConnectInterrupt) ||
        !oxos_hook(KeDisconnectInterrupt, HookDisconnectInterrupt)) {
        oxos_log("USB0 could not be set up (no kept memory, or the interrupt hooks failed).");
        real_usb::Stop();
        register_trap::Untrap();
        Real = nullptr;
        return false;
    }
    KeInitializeDpc((PKDPC)DpcStorage, FrameDpc, nullptr);
    KeInitializeTimerEx((PKTIMER)TimerStorage, 0); // NotificationTimer
    FramesOn = true;
    SetFrameTimer();
    oxos_log("USB0 taken over: a virtual controller for each player with a pad, %s.", UseInternalHub ? "behind the internal hub (a 1.0 console)"
                                                                                                         : "on the root ports");
    return true;
}

void Stop() {
    FramesOn = false; // a frame that runs now sets the timer no more
    KeCancelTimer((PKTIMER)TimerStorage);
    KeRemoveQueueDpc((PKDPC)DpcStorage);
    real_usb::Stop();
    if (Real) {
        register_trap::Untrap();
        Real = nullptr;
    }
    oxos_log("USB0 given back: %lu frames, %lu title interrupts, %lu reads, %lu writes; %lu reports, %lu rumbles.", Frames, IsrCalls, TrapReads, TrapWrites,
             Reports, Rumbles);
}

} // namespace virtual_ohci
