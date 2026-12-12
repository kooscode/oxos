// The remaining entry points: Nt query calls, timer APCs, path links through a parse procedure, link deletion, and the rarer run-time helpers.
#include "kernel_test.h"
#include <hardware/chipset/chipset.h>
#include <titles/titles.h>
#include <core/core.h>
#include <objects/objects.h>

#include <atomic>
#include <string>

#include <runtime/runtime.h>

using namespace xk; // the kernel's subsystems as storage::, objects::, ...

TEST(Query, EventMutantSemaphoreTimer) {
    HANDLE e, m, s, t;
    ASSERT_EQ(NtCreateEvent(&e, nullptr, SynchronizationEvent, TRUE), STATUS_SUCCESS);
    EVENT_BASIC_INFORMATION ei;
    ASSERT_EQ(NtQueryEvent(e, &ei), STATUS_SUCCESS);
    EXPECT_EQ(ei.EventType, SynchronizationEvent);
    EXPECT_EQ(ei.EventState, 1);
    ASSERT_EQ(NtCreateMutant(&m, nullptr, TRUE), STATUS_SUCCESS);
    MUTANT_BASIC_INFORMATION mi;
    ASSERT_EQ(NtQueryMutant(m, &mi), STATUS_SUCCESS);
    EXPECT_EQ(mi.CurrentCount, 0);
    EXPECT_TRUE(mi.OwnedByCaller);
    EXPECT_FALSE(mi.AbandonedState);
    LONG prev;
    NtReleaseMutant(m, &prev);
    ASSERT_EQ(NtCreateSemaphore(&s, nullptr, 2, 5), STATUS_SUCCESS);
    SEMAPHORE_BASIC_INFORMATION si;
    ASSERT_EQ(NtQuerySemaphore(s, &si), STATUS_SUCCESS);
    EXPECT_EQ(si.CurrentCount, 2);
    EXPECT_EQ(si.MaximumCount, 5);
    ASSERT_EQ(NtCreateTimer(&t, nullptr, NotificationTimer), STATUS_SUCCESS);
    LARGE_INTEGER due = RelativeMs(50);
    NtSetTimerEx(t, &due, nullptr, KernelMode, nullptr, FALSE, 0, nullptr);
    TIMER_BASIC_INFORMATION ti;
    ASSERT_EQ(NtQueryTimer(t, &ti), STATUS_SUCCESS);
    EXPECT_FALSE(ti.TimerState);
    EXPECT_GT(ti.RemainingTime.QuadPart, 0);
    EXPECT_LE(ti.RemainingTime.QuadPart, 50LL * 10000);
    EXPECT_NE(NtQueryEvent(s, &ei), STATUS_SUCCESS) << "wrong object type";
    for (HANDLE h : {e, m, s, t})
        NtClose(h);
}

namespace {
std::atomic<int> TimerApcs;
PVOID TimerApcContext;
void NTAPI OnTimerApc(PVOID context, ULONG, LONG) {
    if (++TimerApcs > 100) { // an APC linked into its queue twice is delivered for ever
        fprintf(stderr, "the timer's APC routine is called without end\n");
        abort();
    }
    TimerApcContext = context;
}

// An alertable wait of the current thread, in which its queued user-mode APCs run: STATUS_USER_APC when one did.
NTSTATUS AlertableSleepMs(LONGLONG ms) {
    LARGE_INTEGER t = RelativeMs(ms);
    return KeDelayExecutionThread(UserMode, TRUE, &t);
}

// A timer whose user-mode APC is queued to the current thread and not yet delivered: set to 5 ms, then 10 ms of a wait that is not alertable.
HANDLE TimerWithPendingApc(LONG period = 0) {
    HANDLE t = nullptr;
    EXPECT_EQ(NtCreateTimer(&t, nullptr, NotificationTimer), STATUS_SUCCESS);
    LARGE_INTEGER due = RelativeMs(5);
    TimerApcs = 0;
    EXPECT_EQ(NtSetTimerEx(t, &due, OnTimerApc, UserMode, (PVOID)0x1234, FALSE, period, nullptr), STATUS_SUCCESS);
    SleepMs(10);
    EXPECT_EQ(TimerApcs, 0) << "a user-mode APC waits for an alertable wait";
    return t;
}
} // namespace

// A timer's APC runs in the thread that set the timer.
TEST(Query, TimerApc) {
    HANDLE t;
    ASSERT_EQ(NtCreateTimer(&t, nullptr, NotificationTimer), STATUS_SUCCESS);
    LARGE_INTEGER due = RelativeMs(5);
    TimerApcs = 0;
    ASSERT_EQ(NtSetTimerEx(t, &due, OnTimerApc, KernelMode, (PVOID)0x1234, FALSE, 0, nullptr), STATUS_SUCCESS);
    SleepMs(10); // the kernel-mode APC runs in this thread when the timer's DPC queues it
    EXPECT_EQ(TimerApcs, 1);
    EXPECT_EQ(TimerApcContext, (PVOID)0x1234);
    EXPECT_NE(NtSetTimerEx(t, &due, nullptr, KernelMode, nullptr, FALSE, -1, nullptr), STATUS_SUCCESS) << "negative period";
    NtClose(t);
}

// A timer's APC belongs to the thread that set the timer until the timer is cancelled, set again, delivered (one-shot) or that thread ends; while it does,
// the timer object stays, whatever happens to its handle.
TEST(Query, TimerApcCancelled) {
    HANDLE t = TimerWithPendingApc();
    EXPECT_EQ(NtCancelTimer(t, nullptr), STATUS_SUCCESS);
    EXPECT_NE(AlertableSleepMs(5), STATUS_USER_APC);
    EXPECT_EQ(TimerApcs, 0);
    NtClose(t);
}

// A timer closed with its APC pending stays until the APC is delivered.
TEST(Query, TimerApcAfterClose) {
    NtClose(TimerWithPendingApc()); // the handle table and the pool as they stay
    AlertableSleepMs(1);
    ULONG blocks = memory::PoolBlocks;
    HANDLE t = TimerWithPendingApc();
    ULONG withTimer = memory::PoolBlocks;
    EXPECT_GT(withTimer, blocks);
    NtClose(t);
    EXPECT_EQ(memory::PoolBlocks, withTimer) << "the association keeps the timer object";
    EXPECT_EQ(AlertableSleepMs(5), STATUS_USER_APC);
    EXPECT_EQ(TimerApcs, 1);
    EXPECT_EQ(memory::PoolBlocks, blocks) << "a one-shot timer's association ends with the delivery";
}

// A timer set again with its APC pending delivers once.
TEST(Query, TimerApcSetAgain) {
    HANDLE t = TimerWithPendingApc();
    LARGE_INTEGER due = RelativeMs(5);
    EXPECT_EQ(NtSetTimerEx(t, &due, OnTimerApc, UserMode, (PVOID)0x5678, FALSE, 0, nullptr), STATUS_SUCCESS);
    SleepMs(10); // expired again
    EXPECT_EQ(AlertableSleepMs(5), STATUS_USER_APC);
    EXPECT_EQ(TimerApcs, 1);
    EXPECT_EQ(TimerApcContext, (PVOID)0x5678);
    EXPECT_NE(AlertableSleepMs(5), STATUS_USER_APC) << "nothing is left in the queue";
    NtClose(t);
}

// A periodic timer's APC keeps coming until cancelled.
TEST(Query, TimerApcPeriodic) {
    HANDLE t = TimerWithPendingApc(5);
    EXPECT_EQ(AlertableSleepMs(20), STATUS_USER_APC);
    EXPECT_EQ(TimerApcs, 1);
    SleepMs(10);
    EXPECT_EQ(AlertableSleepMs(20), STATUS_USER_APC);
    EXPECT_EQ(TimerApcs, 2);
    NtCancelTimer(t, nullptr);
    EXPECT_NE(AlertableSleepMs(10), STATUS_USER_APC);
    EXPECT_EQ(TimerApcs, 2);
    NtClose(t);
}

// A thread that ends takes its timer APCs along.
TEST(Query, TimerApcThreadEnd) {
    HANDLE t = nullptr;
    ASSERT_EQ(NtCreateTimer(&t, nullptr, NotificationTimer), STATUS_SUCCESS);
    TimerApcs = 0;
    Join(Spawn([&] {
        LARGE_INTEGER due = RelativeMs(5);
        NtSetTimerEx(t, &due, OnTimerApc, UserMode, nullptr, FALSE, 5, nullptr);
    }));
    PVOID timer;
    ASSERT_EQ(ObReferenceObjectByHandle(t, &ExTimerObjectType, &timer), STATUS_SUCCESS);
    EXPECT_FALSE(((PKTIMER)timer)->Header.Inserted) << "cancelled with the thread that set it";
    ObfDereferenceObject(timer);
    SleepMs(20); // its periods pass: nothing may be queued to the thread that is gone
    EXPECT_EQ(TimerApcs, 0);
    ULONG blocks = memory::PoolBlocks;
    NtClose(t);
    EXPECT_LT(memory::PoolBlocks, blocks) << "the handle was the last reference";
}

// --- Path links through an object with a parse procedure (as \Device\Harddisk0 parses "PartitionN\...").

namespace {
std::string Parsed;
PVOID ParseResult;
NTSTATUS NTAPI RecordingParse(PVOID, POBJECT_TYPE, ULONG, POBJECT_STRING, POBJECT_STRING Remaining, PVOID, PVOID *Object) {
    Parsed.assign(Remaining->Buffer, Remaining->Length);
    ObfReferenceObject(ParseResult);
    *Object = ParseResult;
    return STATUS_SUCCESS;
}

OBJECT_TYPE ParsingType = {ExAllocatePoolWithTag, ExFreePool, nullptr, nullptr, RecordingParse, nullptr, 'sraP'};
} // namespace

// Path links reparse through the parse procedure, and links can be deleted.
TEST(ObLinks, PathLinks) {
    HANDLE ev;
    ASSERT_EQ(NtCreateEvent(&ev, nullptr, NotificationEvent, FALSE), STATUS_SUCCESS);
    ObReferenceObjectByHandle(ev, nullptr, &ParseResult);
    OBJECT_STRING devName;
    RtlInitAnsiString(&devName, "\\Device\\ParsingThing");
    OBJECT_ATTRIBUTES a = {nullptr, &devName, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT};
    PVOID dev;
    ASSERT_EQ(ObCreateObject(&ParsingType, &a, 16, &dev), STATUS_SUCCESS);
    HANDLE dh;
    ASSERT_EQ(ObInsertObject(dev, &a, 0, &dh), STATUS_SUCCESS);
    NtClose(dh);

    OBJECT_STRING link, target;
    RtlInitAnsiString(&link, "\\??\\P:");
    RtlInitAnsiString(&target, "\\Device\\ParsingThing\\Sub");
    ASSERT_EQ(objects::CreateSymbolicLink(&link, &target), STATUS_SUCCESS);
    OBJECT_STRING path;
    RtlInitAnsiString(&path, "\\??\\P:\\dir\\file.xbe");
    PVOID o = nullptr;
    ASSERT_EQ(ObReferenceObjectByName(&path, OBJ_CASE_INSENSITIVE, nullptr, nullptr, &o), STATUS_SUCCESS);
    EXPECT_EQ(o, ParseResult);
    EXPECT_EQ(Parsed, "\\Sub\\dir\\file.xbe") << "link target + rest, handed to the parse procedure";
    ObfDereferenceObject(o);
    RtlInitAnsiString(&path, "\\??\\P:\\");
    ASSERT_EQ(ObReferenceObjectByName(&path, OBJ_CASE_INSENSITIVE, nullptr, nullptr, &o), STATUS_SUCCESS);
    EXPECT_EQ(Parsed, "\\Sub\\") << "a trailing separator is kept: the root, not the link target itself";
    ObfDereferenceObject(o);

    // A target ending in '\' (XBMC's S: -> "...\XBMC4Gamers Extras\"): one separator before the rest, never two (spec/stock/26 §5).
    OBJECT_STRING slashLink, slashTarget;
    RtlInitAnsiString(&slashLink, "\\??\\S:");
    RtlInitAnsiString(&slashTarget, "\\Device\\ParsingThing\\Sub Folder\\");
    ASSERT_EQ(objects::CreateSymbolicLink(&slashLink, &slashTarget), STATUS_SUCCESS);
    const char *slashCases[][2] = {{"\\??\\S:\\Insignia Info\\default.py", "\\Sub Folder\\Insignia Info\\default.py"},
                                   {"\\??\\S:\\", "\\Sub Folder\\"},
                                   {"\\??\\S:", "\\Sub Folder\\"}};
    for (auto &c : slashCases) {
        RtlInitAnsiString(&path, c[0]);
        ASSERT_EQ(ObReferenceObjectByName(&path, OBJ_CASE_INSENSITIVE, nullptr, nullptr, &o), STATUS_SUCCESS) << c[0];
        EXPECT_EQ(Parsed, c[1]) << c[0];
        ObfDereferenceObject(o);
    }

    // Delete the link: open it, make it temporary, close the handle.
    OBJECT_ATTRIBUTES la = {nullptr, &link, OBJ_CASE_INSENSITIVE};
    HANDLE lh;
    ASSERT_EQ(NtOpenSymbolicLinkObject(&lh, &la), STATUS_SUCCESS);
    PVOID lo;
    ObReferenceObjectByHandle(lh, nullptr, &lo);
    ObMakeTemporaryObject(lo);
    ObfDereferenceObject(lo);
    NtClose(lh);
    RtlInitAnsiString(&path, "\\??\\P:\\dir");
    EXPECT_NE(ObReferenceObjectByName(&path, OBJ_CASE_INSENSITIVE, nullptr, nullptr, &o), STATUS_SUCCESS);
    ObMakeTemporaryObject(dev);
    ObfDereferenceObject(ParseResult);
    NtClose(ev);
}

// --- Run-time helpers

// Interlocked lists and large integers.
TEST(RtlMore, ListsAndLargeIntegers) {
    LIST_ENTRY head, a, b;
    InitializeListHead(&head);
    EXPECT_EQ(ExfInterlockedInsertHeadList(&head, &a), nullptr) << "was empty";
    EXPECT_EQ(ExfInterlockedInsertTailList(&head, &b), &a) << "returns the old first entry";
    EXPECT_EQ(ExfInterlockedRemoveHeadList(&head), &a);
    EXPECT_EQ(ExfInterlockedRemoveHeadList(&head), &b);
    EXPECT_EQ(ExfInterlockedRemoveHeadList(&head), nullptr);
    LARGE_INTEGER x, inc;
    x.QuadPart = 0xFFFFFFFF;
    inc.QuadPart = 1;
    EXPECT_EQ(ExInterlockedAddLargeInteger(&x, inc, nullptr).QuadPart, 0xFFFFFFFFLL);
    EXPECT_EQ(x.QuadPart, 0x100000000LL);
    ExInterlockedAddLargeStatistic(&x, 0xFFFFFFFF);
    EXPECT_EQ(x.QuadPart, 0x1FFFFFFFFLL);
    // Magic divide by 10 (the classic constant): q = (n * ceil(2^67 / 10)) >> 64 >> 3.
    LARGE_INTEGER n, magic;
    n.QuadPart = 1234567890123LL;
    magic.QuadPart = (LONGLONG)0xCCCCCCCCCCCCCCCDULL;
    EXPECT_EQ(RtlExtendedMagicDivide(n, magic, 3).QuadPart, 123456789012LL);
    n.QuadPart = -1234567890123LL;
    EXPECT_EQ(RtlExtendedMagicDivide(n, magic, 3).QuadPart, -123456789012LL);
    GENERIC_MAPPING map = {1, 2, 4, 8};
    ULONG mask = 0x80000000 | 0x40000000 | 0x100;
    RtlMapGenericMask(&mask, &map);
    EXPECT_EQ(mask, 0x100u | 1 | 2);
}

TEST(RtlMore, PortBuffers) {
    // Port 0x71 is the CMOS data port: the fake CMOS keeps what is written at the selected index.
    UCHAR in[4] = {1, 2, 3, 4}, out[4] = {};
    __asm__ volatile("outb %0, $0x70" ::"a"((UCHAR)0x50));
    WRITE_PORT_BUFFER_UCHAR((PUCHAR)0x71, in, 4);
    READ_PORT_BUFFER_UCHAR((PUCHAR)0x71, out, 4);
    EXPECT_EQ(out[0], 4) << "the last value written to the same register";
    USHORT w[2];
    ULONG d[2];
    READ_PORT_BUFFER_USHORT((PUSHORT)0x1234, w, 2); // nothing there
    READ_PORT_BUFFER_ULONG((PULONG)0x1234, d, 2);
    EXPECT_EQ(w[1], 0xFFFF);
    EXPECT_EQ(d[1], 0xFFFFFFFFu);
    WRITE_PORT_BUFFER_USHORT((PUSHORT)0x1234, w, 2);
    WRITE_PORT_BUFFER_ULONG((PULONG)0x1234, d, 2);
}

TEST(RtlMore, UnicodeLeftovers) {
    const WCHAR src[] = {'M', 'i', 'X', 0};
    UNICODE_STRING s;
    RtlInitUnicodeString(&s, src);
    WCHAR room[8];
    UNICODE_STRING d = {0, sizeof(room), room};
    RtlCopyUnicodeString(&d, &s);
    EXPECT_EQ(d.Length, 6);
    UNICODE_STRING lower;
    ASSERT_EQ(RtlDowncaseUnicodeString(&lower, &s, TRUE), STATUS_SUCCESS);
    EXPECT_EQ(lower.Buffer[2], L'x');
    RtlFreeUnicodeString(&lower);
    ULONG n;
    RtlMultiByteToUnicodeSize(&n, "abc", 3);
    EXPECT_EQ(n, 6u);
    RtlUnicodeToMultiByteSize(&n, src, 6);
    EXPECT_EQ(n, 3u);
    char up[4];
    RtlUpcaseUnicodeToMultiByteN(up, sizeof(up), &n, src, 6);
    EXPECT_EQ(std::string(up, n), "MIX");
    const WCHAR digits[] = {'0', 'x', '4', '2', 0};
    UNICODE_STRING ds;
    RtlInitUnicodeString(&ds, digits);
    ULONG v;
    ASSERT_EQ(RtlUnicodeStringToInteger(&ds, 0, &v), STATUS_SUCCESS);
    EXPECT_EQ(v, 0x42u);
    WCHAR obuf[12];
    UNICODE_STRING os = {0, sizeof(obuf), obuf};
    ASSERT_EQ(RtlIntegerToUnicodeString(255, 16, &os), STATUS_SUCCESS);
    EXPECT_EQ(os.Length, 4);
    EXPECT_EQ(obuf[0], L'F');
}

// Device queue removal by key, and the clock's initialisation.
TEST(Misc, DeviceQueueAndClock) {
    KDEVICE_QUEUE dq;
    KeInitializeDeviceQueue(&dq);
    KDEVICE_QUEUE_ENTRY a, b, c;
    KIRQL old = KeRaiseIrqlToDpcLevel();
    KeInsertDeviceQueue(&dq, &a);
    KeInsertByKeyDeviceQueue(&dq, &b, 10);
    KeInsertByKeyDeviceQueue(&dq, &c, 30);
    EXPECT_EQ(KeRemoveByKeyDeviceQueue(&dq, 20), &c) << "the first entry at or after the key";
    EXPECT_EQ(KeRemoveByKeyDeviceQueue(&dq, 20), &b) << "none after it: the first one";
    EXPECT_EQ(KeRemoveByKeyDeviceQueue(&dq, 20), nullptr);
    KfLowerIrql(old);
    hardware::chipset::InitRtcLate();
    core::InitializeSystemTime(); // from the RTC set by the time tests
    LARGE_INTEGER now;
    KeQuerySystemTime(&now);
    EXPECT_GT(now.QuadPart, 0);
}

// --- Launches away from the disc (spec/oxos_internal/16 §5): which launch paths unmount a disc image.
TEST(Titles, LaunchLeavesDisc) {
    EXPECT_TRUE(titles::IsLaunchAwayFromDisc("\\Device\\Harddisk0\\Partition6\\Games\\a\\default.xbe")) << "a dashboard starts another title";
    EXPECT_TRUE(titles::IsLaunchAwayFromDisc("\\Device\\Harddisk0\\Partition1\\Apps\\default.xbe")) << "E:, not TDATA";
    EXPECT_TRUE(titles::IsLaunchAwayFromDisc("\\Device\\CdRom01\\default.xbe")) << "not the disc's device";
    EXPECT_TRUE(titles::IsLaunchAwayFromDisc("\\Device\\Harddisk0\\Partition6\\TDATA\\default.xbe")) << "TDATA on F:, not E:";
    EXPECT_FALSE(titles::IsLaunchAwayFromDisc("\\Device\\Harddisk0\\Partition1\\TDATA\\55530041\\$u\\default.xbe")) << "a title update";
    EXPECT_FALSE(titles::IsLaunchAwayFromDisc("\\device\\harddisk0\\partition1\\tdata\\ffff0002\\$u\\default.xbe")) << "any case";
    EXPECT_FALSE(titles::IsLaunchAwayFromDisc("\\Device\\CdRom0\\sc3.xbe")) << "the disc title's other XBE";
    EXPECT_FALSE(titles::IsLaunchAwayFromDisc("\\Device\\CdRom0")) << "the disc itself";
}
