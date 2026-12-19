// oxos_gdb.xos: the GDB debugger as a kernel extension (spec/oxos_internal/51 §3): gdb on a PC debugs the running title, and the kernel under it, on any
// OXOS kernel with the debug port. The GDB stub (shared/gdb_stub, the one GDB=1 kernels build in) attaches to the kernel's debug port before every title and
// talks over the console's serial port or the network (`transport` in oxos_gdb.ini; spec/oxos_internal/52). Its session (gdb attached, breakpoints,
// watchpoints) and the network connection are in the state page, so gdb follows the console from one title into the next; its run loop starts the XBEs gdb
// asks for.
#include <oxos_sdk.h>
#include <gdb_stub/gdb_stub.h>
#include <gdb_stub/network_transport.h>
#include <network/network_card.h>
#include "title_network.h"
#include "crash_dump.h"
#include "debug_text.h"
#include "remote_pad.h"
#include "cpu_sampler.h"
#include "memory_read.h"
#include "performance_counters.h"
#include "thread_list.h"
#include "thread_switches.h"
#include "memory_info.h"
#include "nv2a_query.h"
#include <gdb_stub/serial_transport.h>

using namespace oxos;

static BOOLEAN ExtensionStart(void);
static void ExtensionRunLoop(void);
static void ExtensionTerminate(void);

OXOS_DEFINE_EXTENSION(.Name = "oxos_gdb", .Version = "1.2.3", .Start = ExtensionStart, .RunLoop = ExtensionRunLoop, .Terminate = ExtensionTerminate);

// The state page: what outlives a launch.
struct GDB_STATE {
    gdb_stub::SESSION Session;                   // gdb's session: attached, breakpoints, watchpoints, the title
    gdb_stub::network_transport::STATE Network; // the network connection and address
    bool GdbOnSerial;                            // transport = both: gdb last talked over the serial port (SerialActive, kept across launches)
    ULONG DebugTextNext;                         // the position of the next byte of debug text since the cold boot (debug_text.h)
    ULONG DebugTextMarks;                        // the sequence number of the next debug text mark since the cold boot (debug_text.h)
    debug_text::KEPT_TEXT DebugTextEnd;          // the last launch's last debug text, read during this one (debug_text.h)
    cpu_sampler::SETTINGS Sampler;               // sampling profiler configuration and sequence number since cold boot (cpu_sampler.h)
    performance_counters::SETTINGS Counters;     // the performance counters' select values (performance_counters.h)
    thread_switches::SETTINGS Switches;          // thread-switch recording and its sequence number since cold boot (thread_switches.h)
};
static_assert(sizeof(GDB_STATE) <= 4096, "the session and the connection live in the state page");

// The network's memory: the card's descriptors and frame buffers where the hardware can reach them (contiguous, low: oxos_sdk.h §2), the TCP buffers in
// ordinary kept memory. The frame buffers carry a title's traffic too (title_network.h): 16 to receive and 8 to send, or 8 and 4 when the low memory is
// short.
constexpr ULONG RECEIVE_BUFFERS = 16, TRANSMIT_BUFFERS = 8, FEWER_RECEIVE_BUFFERS = 8, FEWER_TRANSMIT_BUFFERS = 4;
constexpr ULONG TCP_RECEIVE = 4096, TCP_SEND = 8192;
constexpr ULONG TCP_BUFFERS_SIZE = gdb_stub::network_transport::CONNECTIONS * (TCP_RECEIVE + TCP_SEND);
constexpr USHORT DEFAULT_PORT = 2159;

static const OXOS_DEBUG_PORT *Port; // the kernel's debug port, from this launch's start
static PUCHAR Descriptors;          // the card's descriptors (one uncached page), while the network runs
static PUCHAR Frames;               // its frame buffers
static ULONG FramesSize;            // their size
static ULONG ReceiveBuffers;        // how many of them receive: RECEIVE_BUFFERS, or FEWER_RECEIVE_BUFFERS until GrowFrameBuffers
static OXOS_DEBUGGER Hooks;         // the stub's hooks as attached: TitleLoaded through TitleLoadedHook, the crash through the crash dump's hooks
static OXOS_DEBUGGER StubHooks;     // the stub's own hooks, which those pass on to
alignas(4) static UCHAR ServiceDpcStorage[0x1C]; // a KDPC (the SDK declares the type only): the network's DPC while the title runs
static PUCHAR TcpBuffers;           // the TCP connections' buffers
static bool NetworkRunning;         // the network transport runs (registered with the port, alone or in BOTH_TRANSPORTS)
static bool AddressLogged;          // this launch has logged the debug address
static bool SharingLogged;          // this launch has logged that the title shares the card
static bool TrafficLogged;          // ... and that its frames go both ways
static char HostName[64];           // the debug name (DHCP host name)
static USHORT TcpPort;              // gdb's port
static bool SerialActive;           // transport = both: gdb last talked over the serial port (else the network)
static bool SerialUsed;             // the serial transport is on (transport = serial or both)
static ULONG OwnState;              // the own state bits last given to the extension list
static volatile ULONG SerialHeardAt; // KeTickCount when the serial port last brought a byte (gdb's, or a bridge's keepalive), 0: never this launch
static bool LinkUp = true;          // the network card's link at the last check (ExtensionRunLoop, once a second)
static ULONG LinkCheckedAt;         // KeTickCount of that check
static char StatusShown[64];        // the status line last given to the extension list (oxos_extension_set_status)
static ULONG MemoryMegabytes;       // the console's RAM: 64, or 128 on a debug kit (0: MmQueryStatistics failed)

// The debugger's own bits in the extension list's State (spec/oxos_internal/51 §3.5; oxos_extension_set_state), for titles such as XODK Dash.
constexpr ULONG OXOS_GDB_ATTACHED = 0x00010000;  // gdb is attached
constexpr ULONG OXOS_GDB_WAIT_FOR_GDB = 0x00020000; // titles wait for gdb at their start (wait_for_gdb, or `monitor wait on`)
constexpr ULONG OXOS_GDB_NETWORK = 0x00040000;    // the network transport runs
constexpr ULONG OXOS_GDB_SERIAL = 0x00080000;     // the serial transport is on
constexpr ULONG OXOS_GDB_ON_NETWORK = 0x00100000; // gdb is attached over the network
constexpr ULONG OXOS_GDB_ON_SERIAL = 0x00200000;  // gdb is attached over the serial port
constexpr ULONG OXOS_GDB_SERIAL_HOST = 0x00400000; // a PC sent something on the serial port in the last SERIAL_HOST_MS (gdb, or a bridge's keepalive)
constexpr ULONG OXOS_GDB_BITS = OXOS_GDB_ATTACHED | OXOS_GDB_WAIT_FOR_GDB | OXOS_GDB_NETWORK | OXOS_GDB_SERIAL | OXOS_GDB_ON_NETWORK | OXOS_GDB_ON_SERIAL |
                                OXOS_GDB_SERIAL_HOST;
constexpr ULONG SERIAL_HOST_MS = 10000;
constexpr ULONG LINK_CHECK_MS = 1000;

// The own bits as they are now, into the list when they changed.
static void UpdateOwnState() {
    const auto &session = static_cast<GDB_STATE *>(oxos_state())->Session;
    bool onSerial = SerialUsed && (!NetworkRunning || SerialActive); // the transport gdb talks on (with both: the one it last talked on)
    ULONG attached = gdb_stub::IsClientAttached() ? OXOS_GDB_ATTACHED | (onSerial ? OXOS_GDB_ON_SERIAL : OXOS_GDB_ON_NETWORK) : 0;
    ULONG heardAt = SerialHeardAt;
    bool serialHost = heardAt && KeTickCount - heardAt < SERIAL_HOST_MS;
    ULONG state = attached | (session.WaitAtTitle ? OXOS_GDB_WAIT_FOR_GDB : 0) | (NetworkRunning ? OXOS_GDB_NETWORK : 0) | (SerialUsed ? OXOS_GDB_SERIAL : 0) |
                  (serialHost ? OXOS_GDB_SERIAL_HOST : 0);
    if (state != OwnState) {
        OwnState = state;
        oxos_extension_set_state(oxos_context, OXOS_GDB_BITS, state);
    }
}

// A byte from the serial port, noting when one came (OXOS_GDB_SERIAL_HOST): any byte, gdb's or a bridge's keepalive (spec/oxos_internal/51 §3.5).
static BOOLEAN ReadSerialByte(UCHAR *Byte) {
    if (!gdb_stub::serial_transport::Transport().ReadByte(Byte))
        return FALSE;
    ULONG now = KeTickCount;
    SerialHeardAt = now ? now : 1;
    return TRUE;
}

static BOOLEAN WriteSerialByte(UCHAR Byte) {
    return gdb_stub::serial_transport::Transport().WriteByte(Byte);
}

static BOOLEAN IsSerialHostPresent() {
    return gdb_stub::serial_transport::Transport().IsHostPresent();
}

static void FlushSerial() {
    gdb_stub::serial_transport::Transport().Flush();
}

// The serial transport, its reads noted.
static const OXOS_DEBUG_TRANSPORT SERIAL_TRANSPORT = {sizeof(OXOS_DEBUG_TRANSPORT), "serial", ReadSerialByte, WriteSerialByte, IsSerialHostPresent,
                                                      FlushSerial};

// transport = both: gdb on whichever of the two it talks on; the stub's replies go back the same way. While gdb talks over the network, only the start of
// gdb's traffic on the serial port (a packet's '$', a Ctrl-C) moves it there: other serial bytes (a bridge's keepalive, noise) are dropped, never mixed
// into the network's packets.
static BOOLEAN ReadEitherByte(UCHAR *Byte) {
    if (gdb_stub::network_transport::Transport().ReadByte(Byte)) {
        SerialActive = false;
        return TRUE;
    }
    if (ReadSerialByte(Byte)) {
        if (!SerialActive && *Byte != '$' && *Byte != 0x03)
            return FALSE;
        SerialActive = true;
        return TRUE;
    }
    return FALSE;
}

static const OXOS_DEBUG_TRANSPORT &ActiveTransport() {
    bool network = gdb_stub::network_transport::Transport().IsHostPresent();
    return network && !SerialActive ? gdb_stub::network_transport::Transport() : gdb_stub::serial_transport::Transport();
}

static BOOLEAN WriteEitherByte(UCHAR Byte) {
    return ActiveTransport().WriteByte(Byte);
}

static BOOLEAN IsEitherHostPresent() {
    return gdb_stub::network_transport::Transport().IsHostPresent() || gdb_stub::serial_transport::Transport().IsHostPresent();
}

static void FlushEither() {
    gdb_stub::network_transport::Transport().Flush();
    gdb_stub::serial_transport::Transport().Flush();
}

static const OXOS_DEBUG_TRANSPORT BOTH_TRANSPORTS = {sizeof(OXOS_DEBUG_TRANSPORT), "serial and network", ReadEitherByte, WriteEitherByte,
                                                     IsEitherHostPresent, FlushEither};

// gdb's TCP connection ended without a detach (closed, reset, replaced): the session detaches (gdb_stub::EndClient), unless gdb talks over the serial port.
static void NetworkClientEnded() {
    if (!SerialActive)
        gdb_stub::EndClient();
}

// gdb talks over the network now (gdb_stub::TRANSPORT_FACTS): binary replies may go.
static bool IsGdbOnNetwork() {
    return NetworkRunning && !SerialActive && gdb_stub::network_transport::Transport().IsHostPresent();
}

// The bytes the transport gdb talks on takes now without waiting (gdb_stub::TRANSPORT_FACTS): the network's room; the serial port's writes never wait long.
static uint32_t TextRoom() {
    return IsGdbOnNetwork() ? gdb_stub::network_transport::Room() : 0xFFFFFFFF;
}

// Whether the setting Key says yes.
static bool IsSettingOn(const char *Key) {
    const char *value = oxos_setting(Key);
    return value && strcasecmp(value, "yes") == 0;
}

// The network transport's memory freed (the card is stopped first).
static void FreeNetworkMemory() {
    if (Descriptors)
        MmFreeContiguousMemory(Descriptors);
    if (Frames)
        MmFreeContiguousMemory(Frames);
    FramesSize = 0;
    if (TcpBuffers)
        MmFreeSystemMemory(TcpBuffers, TCP_BUFFERS_SIZE);
    Descriptors = Frames = TcpBuffers = nullptr;
}

// "A.B.C.D" into Ip; false when Text is not an address.
static bool ParseIp(const char *Text, UCHAR Ip[4]) {
    for (int i = 0; i < 4; i++) {
        ULONG value = 0, digits = 0;
        for (; *Text >= '0' && *Text <= '9' && digits < 3; Text++, digits++)
            value = value * 10 + (ULONG)(*Text - '0');
        if (!digits || value > 255 || (i < 3 && *Text++ != '.'))
            return false;
        Ip[i] = (UCHAR)value;
    }
    return true;
}

// The network's DPC: the card polled at DISPATCH_LEVEL, the title's frames and completions handed over.
static void NTAPI ServiceNetwork(PKDPC Dpc, PVOID Context, PVOID Argument1, PVOID Argument2) {
    gdb_stub::network_transport::Service(title_network::AfterPoll);
}

static void RequestService() {
    KeInsertQueueDpc((PKDPC)ServiceDpcStorage, nullptr, nullptr);
}

// Discovery (spec/oxos_internal/52 §4.5): "OXOS-GDB?" to UDP 2161 (a broadcast, the port XODK Dash answers too) gets one line of facts back,
// for PCs that cannot resolve NAME.local; "OXOS-LOG? N" the debug text (§4.6), "OXOS-PAD ..." a remote pad (§4.7), "OXOS-SAMPLES? N" and
// "OXOS-SAMPLE ..." the sampling profiler (§4.8), "OXOS-MEM? ..." and "OXOS-MEMW ..." memory without stopping (§4.10), "OXOS-FEATURES?" what this
// build offers (§4.9). Called from the network DPC.
constexpr USHORT DISCOVERY_PORT = 2161;
static UCHAR DebugMac[6];      // the debugger's MAC address
static bool BothTransports;    // transport = both (else network alone)
static ULONG TitleId;          // this launch's title, from its certificate (the title-loaded event); 0 before it is loaded
static char TitleName[41];     // its name as plain text ('?' for a character outside ASCII), "" before
static char TitlePath[gdb_stub::PATH_LENGTH]; // its XBE as the kernel loaded it, "" before

// The title's ID, name and path, for discovery's answer.
static void RememberTitle(const OXOS_TITLE_LOADED *Title, void *UserData) {
    TitleId = Title->TitleId;
    strlcpy(TitleName, Title->TitleName ? Title->TitleName : "", sizeof(TitleName));
    strlcpy(TitlePath, Title->Path ? Title->Path : "", sizeof(TitlePath));
}

// Text with every space, '%' and character outside printable ASCII as %XX, into Out (OutSize with its zero): a value with no spaces in a key=value line.
static void PercentEncode(const char *Text, char *Out, size_t OutSize) {
    static const char hex[] = "0123456789ABCDEF";
    size_t n = 0;
    for (; *Text && n + 4 <= OutSize; Text++) {
        auto c = (unsigned char)*Text;
        if (c > ' ' && c < 0x7F && c != '%') {
            Out[n++] = (char)c;
        } else {
            Out[n++] = '%';
            Out[n++] = hex[c >> 4];
            Out[n++] = hex[c & 15];
        }
    }
    Out[n] = 0;
}

// The video mode of the kernel's last mode change (AvSendTVEncoderOption 0x0D: the mode word, spec/stock/17 §2): its name (480i, 576i, 480p, 720p,
// 1080i, vga; off with none) and its aspect, as `monitor display` reports it (the widescreen bit, and 720p and 1080i always 16:9). Only reads: no stop.
static int WidescreenSetting = -1; // the console's widescreen setting (EEPROM video flags), read at the title's start: 1 on, 0 off, -1 not read

static void DescribeVideoMode(char *Out, uint32_t Size) {
    ULONG mode = 0;
    AvSendTVEncoderOption(nullptr, 0x0D, 0, &mode);
    if (!mode) {
        snprintf(Out, Size, "video=off ");
        return;
    }
    ULONG modeClass = mode >> 30, encoderRow = mode & 0x7F;
    const char *name = modeClass == 0 ? "480i" : modeClass == 1 ? "576i" : modeClass == 3 ? "vga"
                       : encoderRow == 1 ? "480p" : encoderRow == 2 ? "720p" : encoderRow == 3 ? "1080i" : nullptr;
    if (!name) {
        Out[0] = 0; // an HD row no reference mode word uses: not known
        return;
    }
    bool wide = (mode & 0x10000000) || (modeClass == 2 && encoderRow != 1);
    snprintf(Out, Size, "video=%s video_aspect=%s ", name, wide ? "16:9" : "4:3");
}

// The console's widescreen setting for the status line, which widescreen titles follow in 480-line modes whose mode word does not say so.
static const char *DescribeWidescreenSetting() {
    return WidescreenSetting < 0 ? "" : WidescreenSetting ? "widescreen_setting=on " : "widescreen_setting=off ";
}

// The status line (Out, Size with its zero): discovery's answer and `monitor info`'s (spec/oxos_internal/52 §4.5). Its length, 0 when it does not fit.
static uint32_t BuildStatusLine(char *Out, uint32_t Size) {
    char address[16] = "";
    if (NetworkRunning)
        gdb_stub::network_transport::AddressText(address, sizeof(address));
    const auto &session = static_cast<GDB_STATE *>(oxos_state())->Session;
    char titleId[9] = "", titleName[3 * sizeof(TitleName)];
    if (TitleId)
        snprintf(titleId, sizeof(titleId), "%08lX", TitleId);
    PercentEncode(TitleName, titleName, sizeof(titleName));
    // gdb's end: its address over the network, "serial" over the serial port, "" while none is attached.
    bool attached = gdb_stub::IsClientAttached();
    char peer[16] = "";
    if (attached && IsGdbOnNetwork())
        gdb_stub::network_transport::PeerAddressText(peer, sizeof(peer));
    else if (attached)
        strlcpy(peer, "serial", sizeof(peer));
    // The video words go before the title's: a tool reads everything after ` title=` as the path (it can hold spaces).
    char video[40];
    DescribeVideoMode(video, sizeof(video));
    int n = snprintf(Out, Size,
                     "oxos_gdb name=%s ip=%s mac=%02X:%02X:%02X:%02X:%02X:%02X port=%u transport=%s attached=%d peer=%s waiting=%d held=%d "
                     "ram_mb=%lu kernel=%s %s%stitle_id=%s title_name=%s title=%s",
                     HostName, address, DebugMac[0], DebugMac[1], DebugMac[2], DebugMac[3], DebugMac[4], DebugMac[5], TcpPort,
                     BothTransports ? "both" : NetworkRunning ? "network" : "serial", attached ? 1 : 0, peer, session.WaitAtTitle ? 1 : 0,
                     gdb_stub::IsHeld() ? 1 : 0, MemoryMegabytes, oxos_kernel_version(), video, DescribeWidescreenSetting(), titleId, titleName,
                     TitlePath);
    return n > 0 && (uint32_t)n < Size ? (uint32_t)n : 0;
}

// "OXOS-FEATURES?": one line of key=value tokens saying what this build offers (spec/oxos_internal/52 §4.9, the shared profiler contract C0). Keys are
// only added at the end; an absent key means the feature is not there, and 0 means it is compiled in but cannot work on this console or kernel.
constexpr char FEATURES_QUERY[] = "OXOS-FEATURES?";
constexpr uint32_t FEATURES_QUERY_LENGTH = sizeof(FEATURES_QUERY) - 1;

static uint32_t AnswerFeatures(uint8_t *Answer, uint32_t Size) {
    int n = snprintf((char *)Answer, Size, "OXOS-FEATURES gdb=%s sample=2 mem=2 pmc=%u threads=1 switch=%u logtimes=1 memory=1 nv2a=1 gpusample=1 tsc_khz=%lu",
                     oxos_extension.Version, performance_counters::IsSupported() ? performance_counters::REVISION : 0u,
                     thread_switches::IsSupported() ? thread_switches::REVISION : 0u, cpu_sampler::TSC_KHZ);
    return n > 0 && (uint32_t)n < Size ? (uint32_t)n : 0;
}

static uint32_t AnswerDiscovery(const uint8_t *Query, uint32_t Length, uint8_t *Answer, uint32_t Size) {
    while (Length && (Query[Length - 1] == '\n' || Query[Length - 1] == '\r'))
        Length--;
    uint32_t text = debug_text::Answer(Query, Length, Answer, Size); // "OXOS-LOG? N": the debug text (spec/oxos_internal/52 §4.6)
    if (text)
        return text;
    uint32_t pad = remote_pad::Answer(Query, Length, Answer, Size); // "OXOS-PAD ...": a remote pad (§4.7)
    if (pad)
        return pad;
    uint32_t samples = cpu_sampler::Answer(Query, Length, Answer, Size); // "OXOS-SAMPLES? N", "OXOS-SAMPLE ...": sampling profiler (§4.8)
    if (samples)
        return samples;
    uint32_t memory = memory_read::Answer(Query, Length, Answer, Size); // "OXOS-MEM? ...", "OXOS-MEMW ...": memory while the title runs (§4.10)
    if (memory)
        return memory;
    uint32_t counters = performance_counters::Answer(Query, Length, Answer, Size); // "OXOS-PMC ...": performance counters (§4.11)
    if (counters)
        return counters;
    uint32_t threads = thread_list::Answer(Query, Length, Answer, Size); // "OXOS-THREADS? [FROM]": the threads (§4.12)
    if (threads)
        return threads;
    uint32_t switches = thread_switches::Answer(Query, Length, Answer, Size); // "OXOS-SWITCH ...", "OXOS-SWITCHES? N": switch records (§4.13)
    if (switches)
        return switches;
    uint32_t memoryInfo = memory_info::Answer(Query, Length, Answer, Size); // "OXOS-MEMORY?": the memory outside the title (§4.15)
    if (memoryInfo)
        return memoryInfo;
    uint32_t nv2a = nv2a_query::Answer(Query, Length, Answer, Size); // "OXOS-NV2A? [tiles]": the GPU's state (§4.16)
    if (nv2a)
        return nv2a;
    if (Length == FEATURES_QUERY_LENGTH && memcmp(Query, FEATURES_QUERY, FEATURES_QUERY_LENGTH) == 0)
        return AnswerFeatures(Answer, Size);
    if (Length != 9 || memcmp(Query, "OXOS-GDB?", 9) != 0)
        return 0;
    return BuildStatusLine((char *)Answer, Size);
}

// The network transport (`transport = network` or `both`): the card set up with the debug MAC address (the console's own with bit 0 of its last byte set,
// as a debug kit's debug monitor: the title keeps the other one), DHCP under the debug name or the static address, gdb's TCP port. False without memory or
// the card; the reason is logged.
static bool StartNetwork(GDB_STATE &State, const OXOS_DEBUG_TRANSPORT &Registered) {
    oxos::network::NETWORK_SETTINGS s = {};
    ULONG type, length;
    if (!NT_SUCCESS(ExQueryNonVolatileSetting(0x101, &type, s.Mac, sizeof(s.Mac), &length)) || !(s.Mac[0] | s.Mac[1] | s.Mac[2] | s.Mac[3] | s.Mac[4]))
        memcpy(s.Mac, "\x02\x58\x42\x4F\x58\x30", 6); // locally administered, when the EEPROM has none
    memcpy(s.TitleMac, s.Mac, 6);
    s.TitleMac[5] &= ~1; // the title's: the card's station address
    s.Mac[5] |= 1;       // the debugger's (the stack takes the frames sent to it)
    s.TitleFrame = title_network::FrameForTitle;
    memcpy(DebugMac, s.Mac, 6);
    s.QueryPort = DISCOVERY_PORT;
    s.AnswerQuery = AnswerDiscovery;
    // The debug name: `name` without a ".local" the user may have written (mDNS adds it), or oxos-gdb.
    const char *name = oxos_setting("name");
    strlcpy(HostName, name && name[0] ? name : "oxos-gdb", sizeof(HostName));
    size_t nameLength = strlen(HostName);
    if (nameLength > 6 && strcasecmp(HostName + nameLength - 6, ".local") == 0)
        HostName[nameLength - 6] = 0;
    s.HostName = HostName;
    const char *port = oxos_setting("port");
    s.TcpPort = TcpPort = port && port[0] ? (USHORT)strtoul(port, nullptr, 10) : DEFAULT_PORT;
    const char *staticIp = oxos_setting("static_ip");
    if (staticIp && staticIp[0] && !ParseIp(staticIp, s.KnownIp))
        oxos_log("static_ip = %s is not an address: DHCP instead.", staticIp);
    s.FixedIp[0] = 169; // no DHCP answer within 30 s: a link-local address
    s.FixedIp[1] = 254;
    s.FixedIp[2] = s.Mac[4];
    s.FixedIp[3] = s.Mac[5];
    Descriptors = (PUCHAR)MmAllocateContiguousMemoryEx(4096, 0, OXOS_KEPT_MEMORY_HIGHEST, 4096, PAGE_READWRITE | PAGE_NOCACHE);
    ULONG receive = RECEIVE_BUFFERS, transmit = TRANSMIT_BUFFERS;
    FramesSize = (receive + transmit) * NIC_BUFFER;
    Frames = (PUCHAR)MmAllocateContiguousMemoryEx(FramesSize, 0, OXOS_KEPT_MEMORY_HIGHEST, 4096, PAGE_READWRITE);
    if (!Frames) {
        receive = FEWER_RECEIVE_BUFFERS;
        transmit = FEWER_TRANSMIT_BUFFERS;
        FramesSize = (receive + transmit) * NIC_BUFFER;
        Frames = (PUCHAR)MmAllocateContiguousMemoryEx(FramesSize, 0, OXOS_KEPT_MEMORY_HIGHEST, 4096, PAGE_READWRITE);
    }
    TcpBuffers = (PUCHAR)MmAllocateSystemMemory(TCP_BUFFERS_SIZE, PAGE_READWRITE);
    if (!Descriptors || !Frames || !TcpBuffers) {
        oxos_log("No memory for the network transport.");
        FreeNetworkMemory();
        return false;
    }
    s.Descriptors = Descriptors;
    s.DescriptorsPhysical = MmGetPhysicalAddress(Descriptors);
    s.Frames = Frames;
    s.FramesPhysical = MmGetPhysicalAddress(Frames);
    s.ReceiveCount = ReceiveBuffers = receive;
    s.TransmitCount = transmit;
    s.TcpBuffers = TcpBuffers;
    s.TcpReceiveSize = TCP_RECEIVE;
    s.TcpSendSize = TCP_SEND;
    PhyInitialize(FALSE, nullptr); // the PHY set up as the stock kernel does (a title sharing the card never calls it; a no-op once done)
    if (!gdb_stub::network_transport::Start(State.Network, s) || !NT_SUCCESS(Port->RegisterTransport(&Registered))) {
        oxos_log("The network transport did not start.");
        gdb_stub::network_transport::Stop();
        FreeNetworkMemory();
        return false;
    }
    NetworkRunning = true;
    KeInitializeDpc((PKDPC)ServiceDpcStorage, ServiceNetwork, nullptr);
    gdb_stub::network_transport::SetServiceRequest(RequestService);
    gdb_stub::network_transport::SetConnectionEnded(NetworkClientEnded);
    if (!SerialActive && !gdb_stub::network_transport::Transport().IsHostPresent())
        gdb_stub::EndClient(); // gdb's connection did not outlive the last launch: a session it left attached detaches
    title_network::Publish(s.TitleMac);
    oxos_log("Network: gdb on %s port %u (debug MAC %02x:%02x:%02x:%02x:%02x:%02x).", HostName, s.TcpPort, s.Mac[0], s.Mac[1], s.Mac[2], s.Mac[3],
             s.Mac[4], s.Mac[5]);
    return true;
}

// At a cold boot the extensions load while the boot-only pages still take the low memory below OXOS_KEPT_MEMORY_HIGHEST, so the network may have started
// with the fewer frame buffers: 8 receive buffers, polled each millisecond, overflow in a burst at 100 Mbit/s, and a title sharing the card loses frames
// (its FTP uploads ran at under 1 MB/s instead of 11). The title-loaded hook comes after those pages are freed and before the title starts: the full set
// then, the old one freed. The card restarts on them (a few frames lost, which TCP sends again).
static void GrowFrameBuffers() {
    if (!NetworkRunning || ReceiveBuffers >= RECEIVE_BUFFERS)
        return;
    ULONG size = (RECEIVE_BUFFERS + TRANSMIT_BUFFERS) * NIC_BUFFER;
    auto frames = (PUCHAR)MmAllocateContiguousMemoryEx(size, 0, OXOS_KEPT_MEMORY_HIGHEST, 4096, PAGE_READWRITE);
    if (!frames)
        return;
    if (!gdb_stub::network_transport::LockStack()) {
        MmFreeContiguousMemory(frames);
        return;
    }
    bool started = network::ReplaceFrameBuffers(frames, MmGetPhysicalAddress(frames), RECEIVE_BUFFERS, TRANSMIT_BUFFERS);
    gdb_stub::network_transport::UnlockStack();
    MmFreeContiguousMemory(Frames);
    Frames = frames;
    FramesSize = size;
    ReceiveBuffers = RECEIVE_BUFFERS;
    oxos_log("Network: %lu receive and %lu transmit buffers now%s.", RECEIVE_BUFFERS, TRANSMIT_BUFFERS, started ? "" : " (the card waits for the link)");
}

// Debug text (DbgPrint, OutputDebugString, oxos_log) kept for a PC that reads it over UDP, then to gdb as the stub sends it.
static BOOLEAN PrintDebugTextHook(const char *Text, ULONG Length) {
    debug_text::Keep(Text, Length);
    return StubHooks.PrintDebugText(Text, Length);
}

// Every clock tick: the profiler sample when due (cpu_sampler.h), then the stub's break-in poll.
static void PollBreakInHook(PULONG InterruptedFrame) {
    cpu_sampler::Tick(InterruptedFrame);
    StubHooks.PollBreakIn(InterruptedFrame);
}

static void TitleLoadedHook(const char *Path) {
    GrowFrameBuffers();
    gdb_stub::Debugger().TitleLoaded(Path);
}

// The kernel's debugger flags follow gdb (the stub's attach notice): while it is attached a title sees a debugger, and the kernel's DbgBreakPoint,
// RtlAssert and RtlRip stop in it (spec/oxos_internal/51 §6.5). Back to "no debugger" when gdb detaches and when the extension ends.
static void ShowDebugger(bool Attached) {
    KdDebuggerEnabled = Attached;
    KdDebuggerNotPresent = !Attached;
}

// A title's sections loaded on demand (spec/oxos_internal/51 §6.5): gdb's breakpoints in one go in when the title has loaded it, and come out before
// the unload that frees its pages (the load count, the header's seventh word, is 1; its address and size are the second and third).
static NTSTATUS NTAPI LoadSectionHook(XBE_SECTION_HEADER *Section) {
    NTSTATUS status = XeLoadSection(Section);
    if (NT_SUCCESS(status))
        gdb_stub::SectionLoaded();
    return status;
}

static NTSTATUS NTAPI UnloadSectionHook(XBE_SECTION_HEADER *Section) {
    auto header = reinterpret_cast<const ULONG *>(Section);
    if (header[6] == 1)
        gdb_stub::SectionUnloading(header[1], header[2]);
    return XeUnloadSection(Section);
}

// A crash, for the crash dump (crash_dump.h, spec/oxos_internal/53): the exception nothing handled, the bug check, and after its screen the dump (when no
// gdb client is attached: one that is looks at the console itself), then the stub's wait for gdb as before.
static BOOLEAN StopOnUnhandledExceptionHook(OXOS_TRAP_FRAME *Frame) {
    crash_dump::RememberException(Frame);
    return StubHooks.StopOnUnhandledException(Frame);
}

static void StopOnBugCheckHook(ULONG Code) {
    crash_dump::RememberBugCheck(Code);
    if (!gdb_stub::IsClientAttached()) // no gdb looking at the console: a dump, announced before the screen comes up
        crash_dump::AnnounceDump();
    StubHooks.StopOnBugCheck(Code);
}

static void WaitAfterBugCheckHook(void) {
    crash_dump::WriteAtCrash(*Port); // when announced at the stop
    StubHooks.WaitAfterBugCheck();
}

static BOOLEAN ExtensionStart(void) {
    Port = oxos_debug_port();
    if (!Port || Port->Size < sizeof(OXOS_DEBUG_PORT)) {
        oxos_log("This kernel's debug port is too old.");
        return FALSE;
    }
    auto &state = *static_cast<GDB_STATE *>(oxos_state());
    auto &session = state.Session;
    SerialActive = state.GdbOnSerial;
    const char *transportSetting = oxos_setting("transport");
    // serial, network, or both (the default: also when the setting is missing or empty).
    bool serialOnly = transportSetting && strcasecmp(transportSetting, "serial") == 0;
    bool networkOnly = transportSetting && strcasecmp(transportSetting, "network") == 0;
    bool both = !serialOnly && !networkOnly;
    bool network = !serialOnly;
    gdb_stub::serial_transport::Start();
    gdb_stub::Start(session, *Port, SERIAL_TRANSPORT);
    gdb_stub::SetStatusLine(BuildStatusLine);
    gdb_stub::SetTransportFacts({IsGdbOnNetwork, TextRoom});
    gdb_stub::SetAttachNotice(ShowDebugger);
    if (!oxos_hook(XeLoadSection, LoadSectionHook) || !oxos_hook(XeUnloadSection, UnloadSectionHook))
        oxos_log("No hook on the title's section loads: a breakpoint in a section loaded later goes in at the next stop.");
    MM_STATISTICS memory = {sizeof(memory)};
    if (NT_SUCCESS(MmQueryStatistics(&memory))) {
        gdb_stub::SetMemorySize(memory.TotalPhysicalPages * 4096);
        MemoryMegabytes = memory.TotalPhysicalPages / 256;
    }
    // The console's widescreen setting, for `monitor display`: the EEPROM's video flags (user setting 8), bit 0x00010000, as the dashboard sets it.
    constexpr ULONG VIDEO_FLAGS_SETTING = 8, VIDEO_FLAG_WIDESCREEN = 0x00010000;
    ULONG settingType = 0, videoFlags = 0, settingLength = 0;
    if (NT_SUCCESS(ExQueryNonVolatileSetting(VIDEO_FLAGS_SETTING, &settingType, &videoFlags, sizeof(videoFlags), &settingLength))) {
        WidescreenSetting = (videoFlags & VIDEO_FLAG_WIDESCREEN) ? 1 : 0;
        gdb_stub::SetWidescreenSetting(WidescreenSetting);
    }
    BothTransports = both;
    oxos_on_title_loaded(RememberTitle, nullptr);
    if (network)
        StartNetwork(state, both ? BOTH_TRANSPORTS : gdb_stub::network_transport::Transport());
    // `monitor wait on|off` over the setting, until a cold boot.
    session.WaitAtTitle = session.WaitChoice == gdb_stub::WAIT_NOT_ASKED ? IsSettingOn("wait_for_gdb") : session.WaitChoice == gdb_stub::WAIT_ASKED_ON;
    const char *title = oxos_setting("title");
    if (title && title[0] && !session.TitleFilter[0])
        strlcpy(session.TitleFilter, title, sizeof(session.TitleFilter));
    const char *symbols = oxos_setting("title_symbols");
    if (symbols && symbols[0] && !session.TitleSymbols[0])
        strlcpy(session.TitleSymbols, symbols, sizeof(session.TitleSymbols));
    if (IsSettingOn("save_crash_dump")) {
        ULONG kept = oxos_setting_number("crash_dumps_kept", 5);
        crash_dump::Prepare(kept < 1 ? 1 : kept > 9 ? 9 : kept);
    }
    Hooks = gdb_stub::Debugger();
    StubHooks = Hooks;
    Hooks.TitleLoaded = TitleLoadedHook;
    Hooks.StopOnUnhandledException = StopOnUnhandledExceptionHook;
    Hooks.StopOnBugCheck = StopOnBugCheckHook;
    Hooks.WaitAfterBugCheck = WaitAfterBugCheckHook;
    Hooks.PrintDebugText = PrintDebugTextHook;
    Hooks.PollBreakIn = PollBreakInHook;
    if (!debug_text::Start(state.DebugTextNext, state.DebugTextMarks, state.DebugTextEnd))
        oxos_log("No memory for the debug text ring: OXOS-LOG? gets no answer.");
    cpu_sampler::Start(state.Sampler, *Port);
    gdb_stub::SetMonitorCommand("sample", "sample start HZ [WORDS] [title|all] [scan=N code=START-END [depth=KB]] [pmc] | stop | info",
                                cpu_sampler::Command);
    if (!NT_SUCCESS(Port->AttachDebugger(&Hooks))) {
        cpu_sampler::Stop();
        debug_text::Stop();
        ShowDebugger(false);
        gdb_stub::PrepareForUnload();
        oxos_log("Another debugger is attached (a GDB=1 kernel's own).");
        return FALSE;
    }
    performance_counters::Start(state.Counters);
    thread_list::Start(*Port);
    thread_switches::Start(state.Switches, *Port);
    gdb_stub::AnnounceReady();
    SerialUsed = !networkOnly;
    OwnState = ~0UL;
    UpdateOwnState();
    // The status line dashboards show (spec/oxos_internal/52 §8): NAME.local until DHCP answers (UpdateNetworkStatus adds the address), serial without
    // the network transport
    snprintf(StatusShown, sizeof(StatusShown), NetworkRunning ? "%s.local" : "serial", HostName);
    oxos_extension_set_status(oxos_context, StatusShown);
    const OXOS_DEBUG_TRANSPORT *transport = Port->Transport();
    oxos_log("Attached; gdb talks over the %s transport.", transport ? transport->Name : "serial");
    return TRUE;
}

// The status line for dashboards (spec/oxos_internal/52 §8): NAME.local ADDRESS:PORT while the card has its link and DHCP's address, else NAME.local,
// so a pulled cable takes the address off until the link comes back. The link is read once a second (PhyGetLinkState), not while a title's own driver
// has the card.
static void UpdateNetworkStatus() {
    ULONG now = KeTickCount;
    if (now - LinkCheckedAt >= LINK_CHECK_MS && oxos::network::NetworkState() != oxos::network::NetTaken && gdb_stub::network_transport::LockStack()) {
        LinkCheckedAt = now;
        bool up = (PhyGetLinkState(TRUE) & 1) != 0; // the kernel's read (bit 0: link up), which never overlaps another caller's (a title's, the kernel's)
        gdb_stub::network_transport::UnlockStack();
        if (up != LinkUp)
            oxos_log("Network: the link is %s.", up ? "back" : "down");
        LinkUp = up;
    }
    char address[16];
    gdb_stub::network_transport::AddressText(address, sizeof(address));
    if (!LinkUp)
        address[0] = 0;
    if (address[0] && !AddressLogged) { // once DHCP has answered: where gdb finds the console
        oxos_log("Network: gdb at %s:%u (%s).", address, TcpPort, HostName);
        DbgPrint("gdb: %s.local at %s, port %u\n", HostName, address, TcpPort); // the serial log too, whatever logging_enabled says
        AddressLogged = true;
    }
    char status[64];
    if (address[0])
        snprintf(status, sizeof(status), "%s.local %s:%u", HostName, address, TcpPort);
    else
        snprintf(status, sizeof(status), "%s.local", HostName);
    if (strcmp(status, StatusShown) != 0) {
        strlcpy(StatusShown, status, sizeof(StatusShown));
        oxos_extension_set_status(oxos_context, status);
    }
}

// While the title runs: the XBE gdb asked for (vRun, `monitor launch`) starts from here, at passive level.
static void ExtensionRunLoop(void) {
    UpdateOwnState();
    cpu_sampler::RunLoop();
    thread_switches::RunLoop();
    if (NetworkRunning)
        UpdateNetworkStatus();
    if (NetworkRunning && !TrafficLogged) { // a title sharing the card (title_network.h): once when it attaches, once its frames go both ways
        title_network::USE use = title_network::Use();
        if (use.Attached && !SharingLogged) {
            oxos_log("Network: the title shares the card.");
            SharingLogged = true;
        }
        if (use.FramesIn && use.FramesOut) {
            oxos_log("Network: the title's frames go both ways (%lu to it, %lu from it so far).", use.FramesIn, use.FramesOut);
            TrafficLogged = true;
        }
    }
    const char *path = gdb_stub::TakeLaunchRequest();
    if (path) {
        NTSTATUS status = oxos_title_launch(path); // returns only when the launch failed
        oxos_log("gdb asked for %s; the launch failed: %#lx", path, (unsigned long)status);
    }
}

// The title ends: the stub's int3s and debug registers come out of memory before its code goes away; the session keeps them for the next title.
static void ExtensionTerminate(void) {
    Port->DetachDebugger(&Hooks);
    static_cast<GDB_STATE *>(oxos_state())->GdbOnSerial = SerialActive;
    crash_dump::Release();
    debug_text::Stop();
    cpu_sampler::Stop();
    thread_switches::Stop();
    performance_counters::Stop();
    ShowDebugger(false); // no stub from here to the next title: a breakpoint export must not break into nothing
    gdb_stub::PrepareForUnload();
    if (NetworkRunning) {
        title_network::Withdraw(); // before the title's shutdown routines, which call its drain method (spec/oxos_internal/34 §4.3)
        title_network::USE use = title_network::Use();
        if (title_network::CardReleased())
            oxos_log("Network: the title took the network card back (an early XDK title): no network debugging during it.");
        else if (use.Attached)
            oxos_log("Network: the title shared the card: %lu frames to it, %lu from it.", use.FramesIn, use.FramesOut);
        gdb_stub::network_transport::SetServiceRequest(nullptr);
        gdb_stub::network_transport::SetConnectionEnded(nullptr);
        KeRemoveQueueDpc((PKDPC)ServiceDpcStorage);
        Port->UnregisterTransport(Port->Transport());
        gdb_stub::network_transport::Stop();
        FreeNetworkMemory();
        NetworkRunning = false;
    }
}
