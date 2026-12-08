// The GDB stub's network transport (network_transport.h, spec/oxos_internal/52 §4). Bytes the stub writes wait in a buffer and go to TCP (full segments)
// at the next read (the stub reads after every packet: the ack, or the clock tick's break-in poll), so a packet is not one segment per byte. The stack runs
// only in one caller at a time: a clock tick that arrives while the stub's own code is inside it skips its poll (the next tick does it).
#include <gdb_stub/network_transport.h>
#include <network/network_card.h>

namespace oxos::gdb_stub::network_transport {

namespace {

constexpr uint32_t PENDING_SIZE = 8192;  // bytes the stub writes before they go to TCP: a whole reply, which TCP sends in full segments
constexpr uint32_t ROOM_WAIT_MS = 2000;  // how long a write waits, while the target is stopped, for room in TCP's send buffer before it gives the byte up
constexpr uint32_t FLUSH_WAIT_MS = 1000; // how long Flush and Stop wait for gdb to acknowledge what was sent

STATE *State;                    // the caller's, from Start
bool StaticAddress;              // this launch's address is the caller's own (KnownIp: static_ip), not DHCP's: Stop does not keep it
volatile bool InStack;           // the stack is in use (a clock tick that finds it so leaves it alone)
volatile bool Servicing;         // Service is running (its DPC)
void (*ServiceRequest)();        // SetServiceRequest's: polling is deferred to the caller's DPC while the target runs
void (*ConnectionEnded)();       // SetConnectionEnded's: told when gdb's connection ends
uint8_t Pending[PENDING_SIZE];   // written, not yet handed to TCP
uint32_t PendingCount;           // bytes in Pending
uint32_t ClockLast, ClockTicks;  // the PM timer's last reading, and its ticks counted since Start (24-bit timer, extended)

// Holds the stack for the caller, or tells it the stack is busy (a clock tick inside the stub's own use of it).
bool EnterStack() {
    if (InStack)
        return false;
    InStack = true;
    return true;
}

void LeaveStack() {
    InStack = false;
}

// gdb's connection ends (closed, reset, or replaced): its bytes still waiting are dropped, and the caller is told.
void EndConnection() {
    State->Connection = -1;
    PendingCount = 0;
    if (ConnectionEnded)
        ConnectionEnded();
}

// gdb's connection: a newly accepted one replaces the old (gdb started again on the PC: the old connection is closed). gdb's FIN (it detached, quit or was
// killed) closes our side too, once everything gdb sent has been read: the connection ends instead of staying half open, and the host is gone.
int32_t Connection() {
    int32_t accepted = network::AcceptTcp();
    if (accepted >= 0) {
        if (State->Connection >= 0 && State->Connection != accepted) {
            network::CloseTcp(State->Connection);
            EndConnection();
        }
        State->Connection = accepted;
        PendingCount = 0; // bytes meant for the old connection
    }
    if (State->Connection >= 0 && network::IsTcpOpen(State->Connection) && network::TcpPeerClosed(State->Connection)) {
        network::CloseTcp(State->Connection);
        EndConnection();
    }
    if (State->Connection >= 0 && !network::IsTcpOpen(State->Connection))
        EndConnection();
    return State->Connection;
}

// Pending bytes to TCP, as far as its send buffer takes them; true when all went.
bool PushPending() {
    int32_t connection = Connection();
    if (connection < 0) {
        PendingCount = 0;
        return true;
    }
    uint32_t sent = network::SendTcp(connection, Pending, PendingCount);
    memmove(Pending, Pending + sent, PendingCount - sent);
    PendingCount -= sent;
    return PendingCount == 0;
}

BOOLEAN ReadByte(UCHAR *Byte) {
    bool deferred = ServiceRequest && !IsStopped();
    if (deferred)
        ServiceRequest(); // the DPC polls the card; here only what TCP already holds
    if (!State || !EnterStack())
        return FALSE;
    if (!deferred) {
        PushPending();
        network::PollNetwork();
    }
    int32_t connection = Connection();
    bool got = connection >= 0 && network::ReceiveTcp(connection, Byte, 1) == 1;
    LeaveStack();
    return got;
}

BOOLEAN WriteByte(UCHAR Byte) {
    // While stopped (interrupts off: no DPC can be in the stack), the common case skips the stack: room in Pending and a connection already open.
    // Connection() looks for new and closed ones on every call, too much for every byte of an 8 KB reply; the next push or read does it.
    if (State && !InStack && IsStopped() && PendingCount < PENDING_SIZE && State->Connection >= 0) {
        Pending[PendingCount++] = Byte;
        return TRUE;
    }
    if (!State || !EnterStack())
        return FALSE;
    bool queued = false;
    if (Connection() >= 0) {
        // Full: hand what is there to TCP. While stopped, wait (polling the stack, for gdb's acknowledgements) until its send buffer has room; while the
        // target runs (debug text), never: a gdb that does not read must not hold the title up, so the byte is given up.
        if (PendingCount == PENDING_SIZE && !IsStopped())
            PushPending();
        for (uint32_t start = Milliseconds(); PendingCount == PENDING_SIZE && IsStopped() && Milliseconds() - start < ROOM_WAIT_MS && Connection() >= 0;) {
            if (!PushPending())
                network::PollNetwork();
        }
        if (PendingCount < PENDING_SIZE && Connection() >= 0) {
            Pending[PendingCount++] = Byte;
            queued = true;
        }
    }
    LeaveStack();
    return queued;
}

BOOLEAN IsHostPresent() {
    return State && State->Connection >= 0;
}

// Everything written handed to TCP and acknowledged by gdb, within FLUSH_WAIT_MS.
void SendAll() {
    for (uint32_t start = Milliseconds(); Milliseconds() - start < FLUSH_WAIT_MS;) {
        bool pushed = PushPending();
        network::PollNetwork();
        if (pushed && (State->Connection < 0 || network::TcpAllSent(State->Connection)))
            return;
    }
}

void Flush() {
    if (!State || !EnterStack())
        return;
    SendAll();
    LeaveStack();
}

const OXOS_DEBUG_TRANSPORT NETWORK_TRANSPORT = {sizeof(OXOS_DEBUG_TRANSPORT), "network", ReadByte, WriteByte, IsHostPresent, Flush};

} // namespace

uint32_t Milliseconds() {
    uint32_t now = network::CardTicks() & 0xFFFFFF;
    ClockTicks += (now - ClockLast) & 0xFFFFFF;
    ClockLast = now;
    return ClockTicks / 3375; // 3.375 MHz
}

bool Start(STATE &NewState, network::NETWORK_SETTINGS &Settings) {
    bool resume = NewState.Magic == STATE_MAGIC;
    if (!resume) {
        memset(&NewState, 0, sizeof(NewState));
        NewState.Connection = -1;
    }
    ClockLast = network::CardTicks() & 0xFFFFFF;
    ClockTicks = 0;
    PendingCount = 0;
    Settings.Milliseconds = Milliseconds;
    Settings.Tcp = NewState.Tcp;
    Settings.TcpConnections = CONNECTIONS;
    Settings.TcpIdleMs = 0; // gdb may stay quiet for as long as the title runs
    Settings.Resume = resume;
    static const uint8_t none[4] = {};
    StaticAddress = memcmp(Settings.KnownIp, none, 4) != 0;
    if (resume && !StaticAddress)
        memcpy(Settings.KnownIp, NewState.Ip, 4); // the last launch's DHCP address, if it had one: no new request
    if (!network::StartNetwork(Settings))
        return false;
    NewState.Magic = STATE_MAGIC;
    State = &NewState;
    return true;
}

void Stop() {
    if (!State)
        return;
    InStack = true;
    SendAll();
    // Only DHCP's address is kept for the next launch: not a static one (static_ip may be empty by then) nor the link-local fallback (DHCP may answer).
    if (StaticAddress || network::NetworkState() != network::NetLeased || !network::GetIpAddress(State->Ip))
        memset(State->Ip, 0, sizeof(State->Ip));
    network::StopNetwork();
    State = nullptr;
    InStack = false;
}

const OXOS_DEBUG_TRANSPORT &Transport() {
    return NETWORK_TRANSPORT;
}

void SetServiceRequest(void (*Request)()) {
    ServiceRequest = Request;
}

void SetConnectionEnded(void (*Ended)()) {
    ConnectionEnded = Ended;
}

uint32_t Room() {
    if (!State || InStack || State->Connection < 0)
        return 0;
    return PENDING_SIZE - PendingCount;
}

void PeerAddressText(char *Text, size_t Size) {
    uint8_t ip[4];
    if (State && State->Connection >= 0 && network::GetTcpPeerAddress(State->Connection, ip))
        snprintf(Text, Size, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
    else if (Size)
        Text[0] = 0;
}

void Service(void (*Inside)()) {
    if (!State || !EnterStack())
        return; // the stack is someone else's this moment: the next request does it
    Servicing = true;
    PushPending();
    network::PollNetwork();
    if (Inside)
        Inside();
    Servicing = false;
    LeaveStack();
}

bool InService() {
    return Servicing;
}

bool LockStack() {
    return State && EnterStack();
}

void UnlockStack() {
    LeaveStack();
}

void AddressText(char *Text, size_t Size) {
    if (State)
        network::IpAddressText(Text, Size);
    else if (Size)
        Text[0] = 0;
}

} // namespace oxos::gdb_stub::network_transport
