// tests/conformance_title: the checks of the objects titles reach through handles (events, semaphores, mutants, timers and their APCs, waits, names,
// symbolic links, I/O completion ports) and of handles themselves.
#include "conformance.h"

#include <cstring>

namespace conformance {
namespace {

// An object's name in the directory titles create their named objects in.
OBJECT_ATTRIBUTES NameObject(STRING &name, ULONG attributes = 0) {
    OBJECT_ATTRIBUTES object;
    InitializeObjectAttributes(&object, &name, attributes, NAMED_OBJECTS_DIRECTORY, nullptr);
    return object;
}

// A wait on one handle that never blocks; the status.
NTSTATUS PollHandle(HANDLE handle) {
    LARGE_INTEGER timeout = {};
    return NtWaitForSingleObject(handle, FALSE, &timeout);
}

// A wait in which the calling thread takes user-mode APCs, for at most this long; the status.
NTSTATUS WaitForUserApc(HANDLE unsignalledEvent, LONG milliseconds) {
    LARGE_INTEGER timeout = MakeInterval(milliseconds);
    return NtWaitForSingleObjectEx(unsignalledEvent, USER_MODE, TRUE, &timeout);
}

// --- Semaphores

void CheckSemaphoreReleasePastLimit() {
    HANDLE semaphore = nullptr;
    Record(NtCreateSemaphore(&semaphore, nullptr, 1, 2));
    if (!semaphore)
        return;
    LONG previous = 0x5555;
    Record(NtReleaseSemaphore(semaphore, 1, &previous));
    Record(previous);
    previous = 0x5555;
    Record(NtReleaseSemaphore(semaphore, 1, &previous));
    Record(previous);
    previous = 0x5555;
    Record(NtReleaseSemaphore(semaphore, 0, &previous));
    Record(previous);
    Record(NtReleaseSemaphore(semaphore, -1, &previous));
    Record(NtReleaseSemaphore(semaphore, 1, nullptr));
    SEMAPHORE_BASIC_INFORMATION information = {};
    Record(NtQuerySemaphore(semaphore, &information));
    Record(information.CurrentCount);
    Record(information.MaximumCount);
    Record(PollHandle(semaphore));
    Record(PollHandle(semaphore));
    Record(PollHandle(semaphore));
    CloseHandle(semaphore);
}

void CheckSemaphoreCreateArguments() {
    constexpr LONG COUNTS[][2] = {{3, 2}, {0, 0}, {-1, 1}, {0, -1}, {0, 0x7FFFFFFF}, {2, 2}};
    for (const LONG *counts : COUNTS) {
        HANDLE semaphore = nullptr;
        Record(NtCreateSemaphore(&semaphore, nullptr, counts[0], counts[1]));
        CloseHandle(semaphore);
    }
}

// --- Signal one object and wait on another

void CheckSignalAndWaitBasics() {
    HANDLE event = CreateEvent(SYNCHRONIZATION_EVENT);
    HANDLE other = CreateEvent(SYNCHRONIZATION_EVENT);
    HANDLE semaphore = nullptr, mutant = nullptr, timer = nullptr;
    NtCreateSemaphore(&semaphore, nullptr, 1, 4);
    NtCreateMutant(&mutant, nullptr, FALSE);
    NtCreateTimer(&timer, nullptr, NOTIFICATION_EVENT);
    LARGE_INTEGER noWait = {};

    // An event signalled, a semaphore with a count waited on.
    Record(NtSignalAndWaitForSingleObjectEx(event, semaphore, KernelMode, FALSE, &noWait));
    Record(PollHandle(event));
    SEMAPHORE_BASIC_INFORMATION counts = {};
    NtQuerySemaphore(semaphore, &counts);
    Record(counts.CurrentCount);

    // The wait times out: is the event signalled all the same?
    Record(NtSignalAndWaitForSingleObjectEx(event, other, KernelMode, FALSE, &noWait));
    Record(PollHandle(event));

    // Objects that cannot be signalled this way.
    Record(NtSignalAndWaitForSingleObjectEx(mutant, other, KernelMode, FALSE, &noWait));
    Record(NtSignalAndWaitForSingleObjectEx(timer, other, KernelMode, FALSE, &noWait));
    Record(NtSignalAndWaitForSingleObjectEx(reinterpret_cast<HANDLE>(0x12345678), other, KernelMode, FALSE, &noWait));
    Record(NtSignalAndWaitForSingleObjectEx(event, reinterpret_cast<HANDLE>(0x12345678), KernelMode, FALSE, &noWait));
    Record(PollHandle(event));

    // A semaphore signalled below its limit.
    Record(NtSignalAndWaitForSingleObjectEx(semaphore, other, KernelMode, FALSE, &noWait));
    NtQuerySemaphore(semaphore, &counts);
    Record(counts.CurrentCount);
    CloseHandle(event);
    CloseHandle(other);
    CloseHandle(semaphore);
    CloseHandle(mutant);
    CloseHandle(timer);
}

void CheckSignalAndWaitFullSemaphore() {
    HANDLE event = CreateEvent(SYNCHRONIZATION_EVENT);
    HANDLE semaphore = nullptr;
    NtCreateSemaphore(&semaphore, nullptr, 1, 1);
    NtSetEvent(event, nullptr);
    LARGE_INTEGER noWait = {};
    Record(NtSignalAndWaitForSingleObjectEx(semaphore, event, KernelMode, FALSE, &noWait));
    Record(PollHandle(event));
    SEMAPHORE_BASIC_INFORMATION counts = {};
    NtQuerySemaphore(semaphore, &counts);
    Record(counts.CurrentCount);
    CloseHandle(event);
    CloseHandle(semaphore);
}

// --- Mutants

void CheckMutantReleaseAndQuery() {
    HANDLE mutant = nullptr;
    Record(NtCreateMutant(&mutant, nullptr, TRUE));
    if (!mutant)
        return;
    MUTANT_BASIC_INFORMATION information = {};
    Record(NtQueryMutant(mutant, &information));
    Record(information.CurrentCount);
    Record(information.OwnedByCaller);
    Record(information.AbandonedState);
    Record(PollHandle(mutant));
    NtQueryMutant(mutant, &information);
    Record(information.CurrentCount);
    LONG previous = 0x5555;
    Record(NtReleaseMutant(mutant, &previous));
    Record(previous);
    previous = 0x5555;
    Record(NtReleaseMutant(mutant, &previous));
    Record(previous);
    NtQueryMutant(mutant, &information);
    Record(information.CurrentCount);
    Record(information.OwnedByCaller);
    previous = 0x5555;
    Record(NtReleaseMutant(mutant, &previous));
    Record(previous);
    CloseHandle(mutant);
}

// The mutant a thread takes and never releases.
HANDLE AbandonedMutant;
// The status of that thread's wait for it.
volatile NTSTATUS AbandonedMutantTaken;

void TakeMutantAndEnd(void *) {
    AbandonedMutantTaken = NtWaitForSingleObject(AbandonedMutant, FALSE, nullptr);
}

// A thread ends while it owns a mutant. Its handle stays open until the mutant is closed, so the thread object outlives everything that refers to it.
void CheckMutantAbandonedByExit() {
    NtCreateMutant(&AbandonedMutant, nullptr, FALSE);
    AbandonedMutantTaken = 0x5555;
    HANDLE thread = StartThread(TakeMutantAndEnd, nullptr);
    Record(thread != nullptr);
    if (!thread)
        return;
    LARGE_INTEGER timeout = MakeInterval(5000);
    Record(NtWaitForSingleObject(thread, FALSE, &timeout));
    Record(AbandonedMutantTaken);
    timeout = MakeInterval(500);
    NTSTATUS status = NtWaitForSingleObject(AbandonedMutant, FALSE, &timeout);
    Record(status);
    MUTANT_BASIC_INFORMATION information = {};
    Record(NtQueryMutant(AbandonedMutant, &information));
    Record(information.CurrentCount);
    Record(information.OwnedByCaller);
    Record(information.AbandonedState);
    LONG previous = 0x5555;
    Record(NtReleaseMutant(AbandonedMutant, &previous));
    Record(previous);
    Record(NtClose(AbandonedMutant));
    NtClose(thread);
}

// --- Events

void CheckEventSetQueryPulse() {
    HANDLE event = nullptr;
    Record(NtCreateEvent(&event, nullptr, NOTIFICATION_EVENT, FALSE));
    if (!event)
        return;
    LONG previous = 0x5555;
    Record(NtSetEvent(event, &previous));
    Record(previous);
    previous = 0x5555;
    Record(NtSetEvent(event, &previous));
    Record(previous);
    EVENT_BASIC_INFORMATION information = {};
    Record(NtQueryEvent(event, &information));
    Record(information.EventType);
    Record(information.EventState);
    previous = 0x5555;
    Record(NtPulseEvent(event, &previous));
    Record(previous);
    NtQueryEvent(event, &information);
    Record(information.EventState);
    Record(NtClearEvent(event));
    CloseHandle(event);

    HANDLE automatic = nullptr;
    Record(NtCreateEvent(&automatic, nullptr, SYNCHRONIZATION_EVENT, TRUE));
    NtQueryEvent(automatic, &information);
    Record(information.EventType);
    Record(PollHandle(automatic));
    Record(PollHandle(automatic));
    CloseHandle(automatic);
    HANDLE invalid = nullptr;
    Record(NtCreateEvent(&invalid, nullptr, 2, FALSE));
    CloseHandle(invalid);
}

// --- Timers

// How a timer's remaining time reads: 0 none, 1 in the future, 2 negative.
ULONG ClassifyRemainingTime(const TIMER_BASIC_INFORMATION &information) {
    if (information.RemainingTime.QuadPart == 0)
        return 0;
    return information.RemainingTime.QuadPart > 0 ? 1 : 2;
}

void CheckTimerSetQueryCancel() {
    HANDLE timer = nullptr;
    Record(NtCreateTimer(&timer, nullptr, NOTIFICATION_EVENT));
    if (!timer)
        return;
    TIMER_BASIC_INFORMATION information = {};
    Record(NtQueryTimer(timer, &information));
    Record(information.TimerState);
    Record(ClassifyRemainingTime(information));

    // One second away: about ten tenths of a second remain.
    LARGE_INTEGER due = MakeInterval(1000);
    BOOLEAN previous = 0x55;
    Record(NtSetTimerEx(timer, &due, nullptr, KernelMode, nullptr, FALSE, 0, &previous));
    Record(previous);
    NtQueryTimer(timer, &information);
    Record(information.TimerState);
    Record(static_cast<ULONG>((information.RemainingTime.QuadPart + 500000) / 1000000));
    previous = 0x55;
    Record(NtCancelTimer(timer, &previous));
    Record(previous);
    previous = 0x55;
    Record(NtCancelTimer(timer, &previous));
    Record(previous);
    NtQueryTimer(timer, &information);
    Record(information.TimerState);
    Record(ClassifyRemainingTime(information));

    // Expired.
    due = MakeInterval(20);
    NtSetTimerEx(timer, &due, nullptr, KernelMode, nullptr, FALSE, 0, nullptr);
    LARGE_INTEGER timeout = MakeInterval(2000);
    Record(NtWaitForSingleObject(timer, FALSE, &timeout));
    SleepMilliseconds(20);
    NtQueryTimer(timer, &information);
    Record(information.TimerState);
    Record(ClassifyRemainingTime(information));
    previous = 0x55;
    due = MakeInterval(1000);
    Record(NtSetTimerEx(timer, &due, nullptr, KernelMode, nullptr, FALSE, 0, &previous));
    Record(previous);
    NtQueryTimer(timer, &information);
    Record(information.TimerState);

    // Arguments.
    due = MakeInterval(1000);
    Record(NtSetTimerEx(timer, &due, nullptr, KernelMode, nullptr, TRUE, 0, nullptr));
    Record(NtSetTimerEx(timer, &due, nullptr, KernelMode, nullptr, FALSE, -1, nullptr));
    Record(NtSetTimerEx(timer, &due, nullptr, 2, nullptr, FALSE, 0, nullptr));
    NtCancelTimer(timer, nullptr);
    CloseHandle(timer);
    HANDLE invalid = nullptr;
    Record(NtCreateTimer(&invalid, nullptr, 2));
    CloseHandle(invalid);
}

// What the timer APC routine saw: how often it ran, and its arguments the last time.
volatile ULONG TimerApcCalls;
volatile ULONG TimerApcContext;
volatile ULONG TimerApcTimeHigh;

void NTAPI CountTimerApc(PVOID timerContext, ULONG, LONG timerHighValue) {
    TimerApcContext = reinterpret_cast<ULONG>(timerContext);
    TimerApcTimeHigh = static_cast<ULONG>(timerHighValue);
    TimerApcCalls = TimerApcCalls + 1;
}

// Sets timer to expire in ten milliseconds with the counting APC routine; the status.
NTSTATUS SetTimerWithApc(HANDLE timer, KPROCESSOR_MODE mode, ULONG context) {
    LARGE_INTEGER due = MakeInterval(10);
    return NtSetTimerEx(timer, &due, CountTimerApc, mode, reinterpret_cast<PVOID>(context), FALSE, 0, nullptr);
}

void CheckTimerApcDelivery() {
    HANDLE timer = nullptr;
    NtCreateTimer(&timer, nullptr, NOTIFICATION_EVENT);
    HANDLE never = CreateEvent(NOTIFICATION_EVENT);
    Record(timer && never);
    if (!timer || !never)
        return;

    // A user-mode APC: the routine runs inside a wait that takes them.
    TimerApcCalls = 0;
    Record(SetTimerWithApc(timer, USER_MODE, 0x1111));
    Record(WaitForUserApc(never, 1000));
    Record(TimerApcCalls);
    Record(TimerApcContext);
    Record(TimerApcTimeHigh != 0);
    Record(PollHandle(timer));

    // The timer expires while the thread takes no APCs, and is cancelled before the thread does.
    TimerApcCalls = 0;
    SetTimerWithApc(timer, USER_MODE, 0x2222);
    SleepMilliseconds(60);
    Record(TimerApcCalls);
    BOOLEAN state = 0x55;
    Record(NtCancelTimer(timer, &state));
    Record(state);
    Record(WaitForUserApc(never, 100));
    Record(TimerApcCalls);

    // A kernel-mode APC: no wait that takes user APCs is needed.
    TimerApcCalls = 0;
    Record(SetTimerWithApc(timer, KernelMode, 0x3333));
    SleepMilliseconds(60);
    Record(TimerApcCalls);
    Record(TimerApcContext);
    NtCancelTimer(timer, nullptr);
    DrainUserApcs();
    CloseHandle(timer);
    CloseHandle(never);
}

void CheckTimerApcClosePending() {
    HANDLE timer = nullptr;
    NtCreateTimer(&timer, nullptr, NOTIFICATION_EVENT);
    HANDLE never = CreateEvent(NOTIFICATION_EVENT);
    Record(timer && never);
    if (!timer || !never)
        return;
    TimerApcCalls = 0;
    SetTimerWithApc(timer, USER_MODE, 0x4444);
    SleepMilliseconds(60);
    Record(NtClose(timer));
    Record(WaitForUserApc(never, 100));
    Record(TimerApcCalls);
    DrainUserApcs();
    CloseHandle(never);
}

void CheckTimerApcSetAgainPending() {
    HANDLE timer = nullptr;
    NtCreateTimer(&timer, nullptr, NOTIFICATION_EVENT);
    HANDLE never = CreateEvent(NOTIFICATION_EVENT);
    Record(timer && never);
    if (!timer || !never)
        return;
    TimerApcCalls = 0;
    SetTimerWithApc(timer, USER_MODE, 0x5555);
    SleepMilliseconds(60);
    Record(SetTimerWithApc(timer, USER_MODE, 0x6666));
    Record(WaitForUserApc(never, 300));
    Record(TimerApcCalls);
    Record(TimerApcContext);
    Record(WaitForUserApc(never, 100));
    Record(TimerApcCalls);
    NtCancelTimer(timer, nullptr);
    DrainUserApcs();
    CloseHandle(timer);
    CloseHandle(never);
}

// --- APCs queued to a thread

// What the queued APC routine saw: how often it ran, its three arguments the last time, and the first arguments of the calls in order, a hex digit each.
volatile ULONG QueuedApcCalls;
volatile ULONG QueuedApcArguments[3];
volatile ULONG QueuedApcOrder;

void NTAPI CountQueuedApc(PVOID argument1, PVOID argument2, PVOID argument3) {
    QueuedApcArguments[0] = reinterpret_cast<ULONG>(argument1);
    QueuedApcArguments[1] = reinterpret_cast<ULONG>(argument2);
    QueuedApcArguments[2] = reinterpret_cast<ULONG>(argument3);
    QueuedApcOrder = QueuedApcOrder << 4 | (reinterpret_cast<ULONG>(argument1) & 0xF);
    QueuedApcCalls = QueuedApcCalls + 1;
}

NTSTATUS QueueCountingApc(HANDLE thread, ULONG tag) {
    return NtQueueApcThread(thread, CountQueuedApc, reinterpret_cast<PVOID>(tag), reinterpret_cast<PVOID>(0xA2), reinterpret_cast<PVOID>(0xA3));
}

void CheckWaitUserApcModes() {
    HANDLE never = CreateEvent(NOTIFICATION_EVENT);
    Record(never != nullptr);
    if (!never)
        return;
    QueuedApcCalls = 0;
    QueuedApcOrder = 0;
    Record(QueueCountingApc(CURRENT_THREAD, 1));

    // An alertable wait as NtWaitForSingleObject makes it, then one that names user mode.
    LARGE_INTEGER timeout = MakeInterval(50);
    Record(NtWaitForSingleObject(never, TRUE, &timeout));
    Record(QueuedApcCalls);
    timeout = MakeInterval(50);
    Record(NtWaitForSingleObjectEx(never, KernelMode, TRUE, &timeout));
    Record(QueuedApcCalls);
    Record(WaitForUserApc(never, 50));
    Record(QueuedApcCalls);
    Record(QueuedApcArguments[0]);
    Record(QueuedApcArguments[1]);
    Record(QueuedApcArguments[2]);
    Record(WaitForUserApc(never, 20));

    // A user-mode wait that is not alertable.
    QueueCountingApc(CURRENT_THREAD, 2);
    timeout = MakeInterval(20);
    Record(NtWaitForSingleObjectEx(never, USER_MODE, FALSE, &timeout));
    Record(QueuedApcCalls);
    DrainUserApcs();
    CloseHandle(never);
}

void CheckApcDeliveryOrder() {
    HANDLE never = CreateEvent(NOTIFICATION_EVENT);
    Record(never != nullptr);
    if (!never)
        return;
    QueuedApcCalls = 0;
    QueuedApcOrder = 0;
    QueueCountingApc(CURRENT_THREAD, 1);
    QueueCountingApc(CURRENT_THREAD, 2);
    QueueCountingApc(CURRENT_THREAD, 3);
    Record(WaitForUserApc(never, 100));
    Record(QueuedApcCalls);
    Record(QueuedApcOrder);
    Record(WaitForUserApc(never, 20));
    Record(QueuedApcCalls);

    // A sleep that takes user APCs.
    QueuedApcCalls = 0;
    QueueCountingApc(CURRENT_THREAD, 4);
    LARGE_INTEGER interval = MakeInterval(20);
    Record(KeDelayExecutionThread(USER_MODE, TRUE, &interval));
    Record(QueuedApcCalls);
    interval = MakeInterval(20);
    Record(KeDelayExecutionThread(USER_MODE, TRUE, &interval));

    // Handles that name no thread.
    Record(QueueCountingApc(reinterpret_cast<HANDLE>(0x12345678), 5));
    Record(QueueCountingApc(never, 6));
    DrainUserApcs();
    CloseHandle(never);
}

// --- Waits on several handles

void CheckWaitMultiple() {
    constexpr LONG WAIT_ALL = 0, WAIT_ANY = 1;
    HANDLE first = CreateEvent(NOTIFICATION_EVENT);
    HANDLE second = CreateEvent(NOTIFICATION_EVENT);
    Record(first && second);
    if (!first || !second)
        return;
    NtSetEvent(second, nullptr);
    LARGE_INTEGER noWait = {};
    HANDLE handles[4] = {first, second};
    Record(NtWaitForMultipleObjectsEx(2, handles, WAIT_ANY, KernelMode, FALSE, &noWait));
    Record(NtWaitForMultipleObjectsEx(2, handles, WAIT_ALL, KernelMode, FALSE, &noWait));
    NtSetEvent(first, nullptr);
    Record(NtWaitForMultipleObjectsEx(2, handles, WAIT_ALL, KernelMode, FALSE, &noWait));
    Record(NtWaitForMultipleObjectsEx(2, handles, WAIT_ANY, KernelMode, FALSE, &noWait));

    // The same handle twice, the calling thread's own handle, and counts and kinds no wait has.
    handles[1] = first;
    Record(NtWaitForMultipleObjectsEx(2, handles, WAIT_ALL, KernelMode, FALSE, &noWait));
    Record(NtWaitForMultipleObjectsEx(2, handles, WAIT_ANY, KernelMode, FALSE, &noWait));
    handles[1] = CURRENT_THREAD;
    Record(NtWaitForMultipleObjectsEx(2, handles, WAIT_ANY, KernelMode, FALSE, &noWait));
    handles[1] = second;
    Record(NtWaitForMultipleObjectsEx(0, handles, WAIT_ANY, KernelMode, FALSE, &noWait));
    Record(NtWaitForMultipleObjectsEx(2, handles, 2, KernelMode, FALSE, &noWait));
    handles[1] = reinterpret_cast<HANDLE>(0x12345678);
    Record(NtWaitForMultipleObjectsEx(2, handles, WAIT_ANY, KernelMode, FALSE, &noWait));
    CloseHandle(first);
    CloseHandle(second);
}

// --- Handles

void CheckDuplicate() {
    constexpr ULONG DUPLICATE_CLOSE_SOURCE = 1;
    HANDLE event = CreateEvent(NOTIFICATION_EVENT);
    Record(event != nullptr);
    if (!event)
        return;
    HANDLE copy = nullptr;
    Record(NtDuplicateObject(event, &copy, 0));
    Record(copy == event);
    Record(NtSetEvent(copy, nullptr));
    Record(PollHandle(event));
    Record(NtClose(copy));
    Record(NtClose(copy));
    Record(PollHandle(event));

    // The source closed by the call.
    HANDLE moved = nullptr;
    Record(NtDuplicateObject(event, &moved, DUPLICATE_CLOSE_SOURCE));
    Record(moved == event);
    Record(NtSetEvent(moved, nullptr));
    if (moved != event)
        Record(NtSetEvent(event, nullptr));
    else
        Record(0xFFFFFFFF);
    Record(NtDuplicateObject(reinterpret_cast<HANDLE>(0x12345678), &copy, 0));
    HANDLE thread = nullptr;
    Record(NtDuplicateObject(CURRENT_THREAD, &thread, 0));
    CloseHandle(thread);
    CloseHandle(moved);
}

void CheckInvalidHandles() {
    HANDLE garbage = reinterpret_cast<HANDLE>(0x12345678);
    Record(NtClose(nullptr));
    Record(NtClose(garbage));
    Record(NtClose(CURRENT_THREAD));
    Record(NtClose(reinterpret_cast<HANDLE>(-1)));
    Record(PollHandle(garbage));
    Record(PollHandle(nullptr));
    HANDLE event = CreateEvent(NOTIFICATION_EVENT);
    HANDLE semaphore = nullptr, mutant = nullptr;
    NtCreateSemaphore(&semaphore, nullptr, 0, 1);
    NtCreateMutant(&mutant, nullptr, FALSE);
    Record(NtSetEvent(semaphore, nullptr));
    EVENT_BASIC_INFORMATION information = {};
    Record(NtQueryEvent(mutant, &information));
    Record(NtReleaseMutant(event, nullptr));
    Record(NtReleaseSemaphore(event, 1, nullptr));
    Record(NtCancelTimer(event, nullptr));
    Record(NtSuspendThread(event, nullptr));
    Record(NtSetEvent(garbage, nullptr));
    CloseHandle(event);
    CloseHandle(semaphore);
    CloseHandle(mutant);
}

// --- Named objects and symbolic links

void CheckNamedObjects() {
    STRING name = MakeString("OxosConformanceEvent");
    STRING otherCase = MakeString("OXOSCONFORMANCEEVENT");
    STRING empty = MakeString("");
    OBJECT_ATTRIBUTES object = NameObject(name);
    HANDLE first = nullptr, second = nullptr, third = nullptr;
    Record(NtCreateEvent(&first, &object, NOTIFICATION_EVENT, FALSE));
    Record(NtCreateEvent(&second, &object, NOTIFICATION_EVENT, FALSE));
    CloseHandle(second);

    // The name again, asking for the object that has it.
    object = NameObject(name, OBJ_OPENIF);
    Record(NtCreateEvent(&second, &object, NOTIFICATION_EVENT, FALSE));
    if (second) {
        NtSetEvent(second, nullptr);
        Record(PollHandle(first));
    } else {
        Record(0xFFFFFFFF);
    }
    Record(NtCreateMutant(&third, &object, FALSE));
    CloseHandle(third);
    Record(NtCreateSemaphore(&third, &object, 0, 1));
    CloseHandle(third);

    // The name in other letter case, with and without asking for that.
    object = NameObject(otherCase, OBJ_OPENIF);
    Record(NtCreateEvent(&third, &object, NOTIFICATION_EVENT, FALSE));
    CloseHandle(third);
    object = NameObject(otherCase, OBJ_OPENIF | OBJ_CASE_INSENSITIVE);
    Record(NtCreateEvent(&third, &object, NOTIFICATION_EVENT, FALSE));
    CloseHandle(third);

    // No name at all, the name once every handle is closed, and names with a path.
    object = NameObject(empty);
    Record(NtCreateEvent(&third, &object, NOTIFICATION_EVENT, FALSE));
    CloseHandle(third);
    CloseHandle(first);
    CloseHandle(second);
    object = NameObject(name);
    Record(NtCreateEvent(&first, &object, NOTIFICATION_EVENT, FALSE));
    CloseHandle(first);
    STRING missingFolder = MakeString("\\OxosConformanceNoSuchFolder\\Event");
    STRING trailing = MakeString("OxosConformanceEvent\\");
    InitializeObjectAttributes(&object, &missingFolder, 0, nullptr, nullptr);
    Record(NtCreateEvent(&first, &object, NOTIFICATION_EVENT, FALSE));
    CloseHandle(first);
    object = NameObject(trailing);
    Record(NtCreateEvent(&first, &object, NOTIFICATION_EVENT, FALSE));
    CloseHandle(first);
}

void CheckSymbolicLinkQuery() {
    STRING link = MakeString("\\??\\D:");
    OBJECT_ATTRIBUTES object;
    InitializeObjectAttributes(&object, &link, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    HANDLE handle = nullptr;
    Record(NtOpenSymbolicLinkObject(&handle, &object));
    if (handle) {
        char text[128];
        std::memset(text, 0xAA, sizeof(text));
        STRING target = MakeString(text, 0);
        target.MaximumLength = sizeof(text);
        ULONG returned = 0x5555;
        Record(NtQuerySymbolicLinkObject(handle, &target, &returned));
        Record(target.Length);
        Record(returned);
        Record(HashBytes(text, target.Length < sizeof(text) ? target.Length : 0));
        Record(target.Length < sizeof(text) ? static_cast<UCHAR>(text[target.Length]) : 0xFFFFFFFF);

        // Room for three characters.
        std::memset(text, 0xAA, sizeof(text));
        target = MakeString(text, 0);
        target.MaximumLength = 3;
        returned = 0x5555;
        Record(NtQuerySymbolicLinkObject(handle, &target, &returned));
        Record(target.Length);
        Record(returned);
        RecordBytes(text, 4, 1);
        Record(NtQuerySymbolicLinkObject(handle, &target, nullptr));
        CloseHandle(handle);
    }
    STRING missing = MakeString("\\??\\Q:");
    InitializeObjectAttributes(&object, &missing, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    Record(NtOpenSymbolicLinkObject(&handle, &object));
    CloseHandle(handle);

    // The directory the links are in: waits on its handle, and a query with room for nothing.
    STRING directory = MakeString("\\??");
    InitializeObjectAttributes(&object, &directory, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    Record(NtOpenDirectoryObject(&handle, &object));
    if (handle) {
        Record(PollHandle(handle));
        Record(PollHandle(handle));
        UCHAR small[64]; // the kernel is told of eight bytes only
        ULONG context = 0, length = 0x5555;
        Record(NtQueryDirectoryObject(handle, small, 8, TRUE, &context, &length));
        CloseHandle(handle);
    }
}

// --- I/O completion ports

void CheckCompletionQueue() {
    constexpr ACCESS_MASK COMPLETION_ALL_ACCESS = 0x1F0003;
    HANDLE port = nullptr;
    Record(NtCreateIoCompletion(&port, COMPLETION_ALL_ACCESS, nullptr, 0));
    if (!port)
        return;
    IO_COMPLETION_BASIC_INFORMATION information = {};
    Record(NtQueryIoCompletion(port, &information));
    Record(information.Depth);
    Record(NtSetIoCompletion(port, reinterpret_cast<PVOID>(0x11), reinterpret_cast<PVOID>(0x22), 0x33, 0x44));
    NtQueryIoCompletion(port, &information);
    Record(information.Depth);

    // A wait on the port's handle, which is not how a packet is taken.
    Record(PollHandle(port));
    NtQueryIoCompletion(port, &information);
    Record(information.Depth);
    PVOID key = nullptr, context = nullptr;
    IO_STATUS_BLOCK iosb = {};
    LARGE_INTEGER noWait = {};
    Record(NtRemoveIoCompletion(port, &key, &context, &iosb, &noWait));
    Record(reinterpret_cast<ULONG>(key));
    Record(reinterpret_cast<ULONG>(context));
    Record(iosb.Status);
    Record(iosb.Information);
    Record(NtRemoveIoCompletion(port, &key, &context, &iosb, &noWait));
    CloseHandle(port);
}

const CHECK CHECKS[] = {
    {"ob.semaphore.release_past_limit",
     "create_status,release_status,release_previous,past_limit_status,past_limit_previous,release_zero_status,release_zero_previous,"
     "release_negative_status,release_no_previous_status,query_status,count,limit,first_wait,second_wait,third_wait",
     CheckSemaphoreReleasePastLimit},
    {"ob.semaphore.create_arguments", "count_3_limit_2,count_0_limit_0,count_negative,limit_negative,limit_largest,count_at_limit",
     CheckSemaphoreCreateArguments},
    {"ob.signal_and_wait.basics",
     "event_then_semaphore_status,event_wait_status,semaphore_count,timeout_status,event_wait_after_timeout_status,mutant_not_owned_status,timer_status,"
     "invalid_signal_handle_status,invalid_wait_handle_status,event_wait_after_invalid_wait_status,semaphore_status,semaphore_count_after",
     CheckSignalAndWaitBasics},
    {"ob.mutant.release_and_query",
     "create_status,query_status,count,owned_by_caller,abandoned,second_acquire_status,count_after_second_acquire,release_status,release_previous,"
     "second_release_status,second_release_previous,count_when_free,owned_when_free,release_not_owned_status,release_not_owned_previous",
     CheckMutantReleaseAndQuery},
    {"ob.event.set_query_pulse",
     "create_status,set_status,set_previous,set_again_status,set_again_previous,query_status,type,state,pulse_status,pulse_previous,state_after_pulse,"
     "clear_status,create_signalled_status,automatic_type,automatic_first_wait,automatic_second_wait,create_type_2_status",
     CheckEventSetQueryPulse},
    {"ob.timer.set_query_cancel",
     "create_status,query_status,state_when_new,remaining_when_new,set_status,set_previous,state_when_set,remaining_tenths_of_second,cancel_status,"
     "cancel_was_signalled,cancel_again_status,cancel_again_was_signalled,state_after_cancel,remaining_after_cancel,wait_status,state_when_expired,"
     "remaining_when_expired,set_expired_status,set_expired_previous,state_after_set_again,resume_status,negative_period_status,mode_2_status,"
     "create_type_2_status",
     CheckTimerSetQueryCancel},
    {"ob.timer.apc_delivery",
     "created,set_status,wait_status,calls,context,time_high_not_zero,timer_wait_status,calls_before_any_wait,cancel_status,cancel_was_signalled,"
     "wait_after_cancel_status,calls_after_cancel,kernel_mode_set_status,kernel_mode_calls,kernel_mode_context",
     CheckTimerApcDelivery},
    {"ob.wait.user_apc_modes",
     "created,queue_status,alertable_wait_status,calls_after_alertable_wait,kernel_mode_alertable_status,calls_after_kernel_mode_wait,user_mode_wait_status,"
     "calls_after_user_mode_wait,argument_1,argument_2,argument_3,nothing_queued_status,user_mode_not_alertable_status,calls_after_not_alertable",
     CheckWaitUserApcModes},
    {"ob.apc.delivery_order",
     "created,wait_status,calls,order,second_wait_status,calls_after_second_wait,alertable_sleep_status,calls_after_sleep,sleep_nothing_queued_status,"
     "invalid_handle_status,event_handle_status",
     CheckApcDeliveryOrder},
    {"ob.wait.multiple",
     "created,any_second_signalled,all_one_signalled,all_both_signalled,any_both_signalled,all_same_handle_twice,any_same_handle_twice,any_own_thread,"
     "count_zero,wait_type_2,invalid_handle",
     CheckWaitMultiple},
    {"ob.handle.duplicate",
     "created,status,same_handle,set_through_copy_status,wait_source_status,close_copy_status,close_copy_again_status,wait_source_after_close_status,"
     "close_source_status,close_source_same_handle,set_through_moved_status,set_through_old_source_status,invalid_source_status,own_thread_status",
     CheckDuplicate},
    {"ob.handle.invalid",
     "close_null,close_garbage,close_own_thread,close_minus_one,wait_garbage,wait_null,set_event_on_semaphore,query_event_on_mutant,release_mutant_on_event,"
     "release_semaphore_on_event,cancel_timer_on_event,suspend_thread_on_event,set_event_on_garbage",
     CheckInvalidHandles},
    {"ob.named.create",
     "create_status,same_name_status,open_if_status,wait_first_after_set_through_second,mutant_open_if_status,semaphore_open_if_status,other_case_status,"
     "other_case_insensitive_status,empty_name_status,create_after_close_status,missing_folder_status,trailing_separator_status",
     CheckNamedObjects},
    {"ob.symbolic_link.query",
     "open_status,query_status,target_length,returned_length,target_hash,byte_after_target,small_status,small_length,small_returned_length,small_text,"
     "no_returned_length_status,missing_link_status,open_directory_status,directory_first_wait,directory_second_wait,directory_query_small_status",
     CheckSymbolicLinkQuery},
    {"io.completion.queue",
     "create_status,query_status,depth_when_new,set_status,depth_after_set,wait_on_handle_status,depth_after_wait,remove_status,key,context,io_status,"
     "information,remove_when_empty_status",
     CheckCompletionQueue},
    {"ob.mutant.abandoned_by_exit",
     "thread_started,thread_ended_status,thread_took_mutant_status,wait_status,query_status,count,owned_by_caller,abandoned,release_status,"
     "release_previous,close_status",
     CheckMutantAbandonedByExit, LATE},
    {"ob.timer.apc_set_again_pending",
     "created,set_again_status,wait_status,calls,context,second_wait_status,calls_after_second_wait", CheckTimerApcSetAgainPending, LATE},
    {"ob.timer.apc_close_pending", "created,close_status,wait_status,calls", CheckTimerApcClosePending, LATE},
    {"ob.signal_and_wait.full_semaphore", "status,event_wait_status,semaphore_count", CheckSignalAndWaitFullSemaphore, LATE},
};

} // namespace

const CHECK_BLOCK ObjectChecks = {CHECKS, sizeof(CHECKS) / sizeof(CHECKS[0])};

} // namespace conformance
