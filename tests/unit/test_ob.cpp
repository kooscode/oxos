// Object manager and executive objects: names, directories, handles, references, links, and the Nt object calls.
#include "kernel_test.h"
#include <objects/objects.h>

#include <atomic>
#include <string>
#include <vector>

using namespace xk; // the kernel's subsystems as storage::, objects::, ...

typedef void(NTAPI *PTIMER_APC_ROUTINE)(PVOID TimerContext, ULONG TimerLowValue, LONG TimerHighValue);

namespace {
constexpr NTSTATUS NAME_COLLISION = (NTSTATUS)0xC0000035, NAME_NOT_FOUND = (NTSTATUS)0xC0000034, PATH_NOT_FOUND = (NTSTATUS)0xC000003A,
                   NAME_EXISTS = (NTSTATUS)0x40000000, INVALID_HANDLE = (NTSTATUS)0xC0000008, TYPE_MISMATCH = (NTSTATUS)0xC0000024;

struct Name {
    OBJECT_STRING s;
    OBJECT_ATTRIBUTES a;
    explicit Name(const char *path, ULONG attributes = OBJ_CASE_INSENSITIVE, HANDLE root = nullptr) {
        RtlInitAnsiString(&s, path);
        a = {root, &s, attributes};
    }
};

HANDLE MakeDirectory(const char *path, ULONG attributes = OBJ_CASE_INSENSITIVE) {
    Name n(path, attributes);
    HANDLE h = nullptr;
    EXPECT_EQ(NtCreateDirectoryObject(&h, &n.a), STATUS_SUCCESS) << path;
    return h;
}

HANDLE MakeEvent(const char *path, ULONG attributes = OBJ_CASE_INSENSITIVE, NTSTATUS expect = STATUS_SUCCESS) {
    HANDLE h = nullptr;
    if (path) {
        Name n(path, attributes);
        EXPECT_EQ(NtCreateEvent(&h, &n.a, NotificationEvent, FALSE), expect) << path;
    } else {
        EXPECT_EQ(NtCreateEvent(&h, nullptr, NotificationEvent, FALSE), expect);
    }
    return h;
}
} // namespace

// Named objects are found in any case and leave with their last handle.
TEST(Ob, NamedObjects) {
    HANDLE dir = MakeDirectory("\\ObTest1");
    HANDLE ev = MakeEvent("\\ObTest1\\Alpha");
    PVOID o = nullptr;
    Name upper("\\OBTEST1\\ALPHA");
    ASSERT_EQ(ObReferenceObjectByName(&upper.s, OBJ_CASE_INSENSITIVE, &ExEventObjectType, nullptr, &o), STATUS_SUCCESS);
    PVOID byHandle = nullptr;
    ASSERT_EQ(ObReferenceObjectByHandle(ev, &ExEventObjectType, &byHandle), STATUS_SUCCESS);
    EXPECT_EQ(o, byHandle);
    EXPECT_EQ(ObReferenceObjectByHandle(ev, &ObDirectoryObjectType, &byHandle), TYPE_MISMATCH);
    ObfDereferenceObject(o);
    ObfDereferenceObject(o);
    // Relative to a root directory handle.
    Name rel("alpha", OBJ_CASE_INSENSITIVE, dir);
    HANDLE again = nullptr;
    ASSERT_EQ(ObOpenObjectByName(&rel.a, &ExEventObjectType, nullptr, &again), STATUS_SUCCESS);
    NtClose(again);
    // Not permanent: closing the last handle removes the name.
    EXPECT_EQ(NtClose(ev), STATUS_SUCCESS);
    EXPECT_EQ(ObReferenceObjectByName(&upper.s, OBJ_CASE_INSENSITIVE, nullptr, nullptr, &o), NAME_NOT_FOUND);
    NtClose(dir);
}

// Name collisions, open-if, and bad paths.
TEST(Ob, CollisionsAndBadPaths) {
    HANDLE dir = MakeDirectory("\\ObTest2");
    HANDLE a = MakeEvent("\\ObTest2\\Same");
    MakeEvent("\\ObTest2\\Same", OBJ_CASE_INSENSITIVE, NAME_COLLISION);
    HANDLE b = MakeEvent("\\ObTest2\\SAME", OBJ_CASE_INSENSITIVE | OBJ_OPENIF, NAME_EXISTS);
    PVOID oa, ob;
    ObReferenceObjectByHandle(a, nullptr, &oa);
    ObReferenceObjectByHandle(b, nullptr, &ob);
    EXPECT_EQ(oa, ob) << "OBJ_OPENIF returns the existing object";
    ObfDereferenceObject(oa);
    ObfDereferenceObject(ob);
    MakeEvent("\\NoSuchDirectory\\X", OBJ_CASE_INSENSITIVE, PATH_NOT_FOUND);
    MakeEvent("\\ObTest2\\Same\\Below", OBJ_CASE_INSENSITIVE, PATH_NOT_FOUND) ; // an event is no directory
    NtClose(b);
    NtClose(a);
    NtClose(dir);
}

// Directories list their entries.
TEST(Ob, DirectoryEntries) {
    HANDLE dir = MakeDirectory("\\ObTest3");
    std::vector<HANDLE> evs;
    for (const char *n : {"\\ObTest3\\one", "\\ObTest3\\two", "\\ObTest3\\three"})
        evs.push_back(MakeEvent(n));
    Name n("\\ObTest3");
    HANDLE opened;
    ASSERT_EQ(NtOpenDirectoryObject(&opened, &n.a), STATUS_SUCCESS);
    std::vector<std::string> names;
    ULONG context = 0, needed = 0;
    alignas(4) char buffer[128];
    NTSTATUS st = NtQueryDirectoryObject(opened, buffer, sizeof(buffer), TRUE, &context, &needed);
    while (st == STATUS_SUCCESS) {
        auto info = (POBJECT_DIRECTORY_INFORMATION)buffer;
        names.emplace_back(info->Name.Buffer, info->Name.Length);
        EXPECT_EQ(info->Type, (ULONG)'vevE');
        st = NtQueryDirectoryObject(opened, buffer, sizeof(buffer), FALSE, &context, &needed);
    }
    EXPECT_EQ(st, (NTSTATUS)0x8000001A) << "STATUS_NO_MORE_ENTRIES";
    std::sort(names.begin(), names.end());
    EXPECT_EQ(names, (std::vector<std::string>{"one", "three", "two"}));
    EXPECT_EQ(NtQueryDirectoryObject(opened, buffer, 13, TRUE, &context, &needed), (NTSTATUS)0xC0000023) << "buffer too small";
    for (HANDLE h : evs)
        NtClose(h);
    NtClose(opened);
    NtClose(dir);
}

// The stock kernel's answers (spec/stock/30): the bucket order with the newest entry of a bucket first, the name without a terminating zero, a cut name
// that still moves the index on, and nothing written past the end or for a buffer smaller than the structure.
TEST(Ob, DirectoryQueries) {
    constexpr NTSTATUS INVALID_PARAMETER = (NTSTATUS)0xC000000D, BUFFER_TOO_SMALL = (NTSTATUS)0xC0000023, NO_MORE_ENTRIES = (NTSTATUS)0x8000001A;
    constexpr ULONG HEADER = sizeof(OBJECT_DIRECTORY_INFORMATION);
    constexpr UCHAR UNTOUCHED = 0xAA;
    auto bucketOf = [](const std::string &name) {
        ULONG h = 0;
        for (unsigned char c : name) {
            if (c < 0x80)
                h = h * 3 + (h >> 1) + (c | 0x20);
        }
        return h % 11;
    };
    const std::vector<std::string> created = {"one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten", "eleven", "twelve"};
    HANDLE dir = MakeDirectory("\\ObTest9");
    std::vector<HANDLE> events;
    for (const std::string &name : created) {
        events.push_back(MakeEvent(("\\ObTest9\\" + name).c_str()));
    }
    // Expected order: bucket 0 to 10, and within a bucket the last created first.
    std::vector<std::string> expected;
    for (ULONG bucket = 0; bucket < 11; bucket++) {
        for (auto it = created.rbegin(); it != created.rend(); ++it) {
            if (bucketOf(*it) == bucket)
                expected.push_back(*it);
        }
    }

    alignas(4) UCHAR buffer[64];
    auto info = (POBJECT_DIRECTORY_INFORMATION)buffer;
    ULONG context = 0;
    ULONG returned = 0;
    std::vector<std::string> listed;
    for (;;) {
        memset(buffer, UNTOUCHED, sizeof(buffer));
        ULONG before = context;
        NTSTATUS status = NtQueryDirectoryObject(dir, buffer, sizeof(buffer), listed.empty(), &context, &returned);
        if (status == NO_MORE_ENTRIES) {
            EXPECT_EQ(context, before) << "the index stays at the end";
            EXPECT_EQ(returned, 0u);
            EXPECT_EQ(buffer[0], UNTOUCHED) << "nothing written past the end";
            break;
        }
        ASSERT_EQ(status, STATUS_SUCCESS);
        listed.emplace_back(info->Name.Buffer, info->Name.Length);
        EXPECT_EQ(context, listed.size());
        EXPECT_EQ(returned, HEADER + info->Name.Length);
        EXPECT_EQ(info->Name.MaximumLength, info->Name.Length);
        EXPECT_EQ((PUCHAR)info->Name.Buffer, buffer + HEADER);
        EXPECT_EQ(info->Type, (ULONG)'vevE');
        EXPECT_EQ(buffer[HEADER + info->Name.Length], UNTOUCHED) << "no terminating zero";
    }
    EXPECT_EQ(listed, expected);

    // A buffer too small for the name: the structure and the start of the name, the length it needs, and the index moved on.
    memset(buffer, UNTOUCHED, sizeof(buffer));
    EXPECT_EQ(NtQueryDirectoryObject(dir, buffer, HEADER + 2, TRUE, &context, &returned), BUFFER_TOO_SMALL);
    EXPECT_EQ(context, 1u);
    EXPECT_EQ(returned, HEADER + expected[0].size());
    EXPECT_EQ(info->Name.Length, expected[0].size());
    EXPECT_EQ(std::string((PCHAR)buffer + HEADER, 2), expected[0].substr(0, 2));
    EXPECT_EQ(buffer[HEADER + 2], UNTOUCHED);
    // Calling again with the same small buffer walks on to the end.
    ULONG calls = 1;
    while (NtQueryDirectoryObject(dir, buffer, HEADER, FALSE, &context, &returned) == BUFFER_TOO_SMALL) {
        calls++;
    }
    EXPECT_EQ(calls, created.size());
    EXPECT_EQ(context, created.size());

    // Smaller than the structure: refused before the handle is looked at, nothing written.
    context = 77;
    returned = 77;
    EXPECT_EQ(NtQueryDirectoryObject(dir, buffer, HEADER - 1, TRUE, &context, &returned), INVALID_PARAMETER);
    EXPECT_EQ(NtQueryDirectoryObject((HANDLE)0x7FFC, buffer, HEADER - 1, TRUE, &context, &returned), INVALID_PARAMETER);
    EXPECT_EQ(context, 77u);
    EXPECT_EQ(returned, 77u);
    EXPECT_EQ(NtQueryDirectoryObject(dir, buffer, sizeof(buffer), TRUE, &context, nullptr), STATUS_SUCCESS) << "ReturnLength may be NULL";

    // Closing an entry's last handle takes it out and leaves the others in their order.
    const std::string removed = expected[expected.size() / 2];
    for (size_t i = 0; i < created.size(); i++) {
        if (created[i] == removed) {
            NtClose(events[i]);
            events.erase(events.begin() + i);
            break;
        }
    }
    std::erase(expected, removed);
    listed.clear();
    while (NtQueryDirectoryObject(dir, buffer, sizeof(buffer), listed.empty(), &context, &returned) == STATUS_SUCCESS) {
        listed.emplace_back(info->Name.Buffer, info->Name.Length);
    }
    EXPECT_EQ(listed, expected);

    for (HANDLE h : events) {
        NtClose(h);
    }
    NtClose(dir);
}

// Permanent objects stay until made temporary.
TEST(Ob, PermanentObjects) {
    HANDLE dir = MakeDirectory("\\ObTest4", OBJ_CASE_INSENSITIVE | OBJ_PERMANENT);
    HANDLE ev = MakeEvent("\\ObTest4\\Keep", OBJ_CASE_INSENSITIVE | OBJ_PERMANENT);
    PVOID o;
    ObReferenceObjectByHandle(ev, nullptr, &o);
    NtClose(ev);
    Name n("\\ObTest4\\Keep");
    PVOID found;
    ASSERT_EQ(ObReferenceObjectByName(&n.s, OBJ_CASE_INSENSITIVE, nullptr, nullptr, &found), STATUS_SUCCESS);
    EXPECT_EQ(found, o);
    ObfDereferenceObject(found);
    ObMakeTemporaryObject(o); // no handles left: leaves the namespace now
    EXPECT_EQ(ObReferenceObjectByName(&n.s, OBJ_CASE_INSENSITIVE, nullptr, nullptr, &found), NAME_NOT_FOUND);
    ObfDereferenceObject(o);
    PVOID d;
    ObReferenceObjectByHandle(dir, nullptr, &d);
    NtClose(dir);
    ObMakeTemporaryObject(d);
    ObfDereferenceObject(d);
}

// Objects are freed with their last reference.
TEST(Ob, LastReference) {
    ULONG blocks = memory::PoolBlocks;
    HANDLE ev = MakeEvent(nullptr); // unnamed
    EXPECT_GT(memory::PoolBlocks, blocks);
    PVOID o;
    ObReferenceObjectByHandle(ev, nullptr, &o);
    NtClose(ev);
    EXPECT_GT(memory::PoolBlocks, blocks) << "still referenced";
    ObfDereferenceObject(o);
    EXPECT_EQ(memory::PoolBlocks, blocks) << "freed with the last reference";
}

// The handle table grows, and handles are reused.
TEST(Ob, HandleTable) {
    HANDLE ev = MakeEvent(nullptr);
    std::vector<HANDLE> dups;
    for (int i = 0; i < 700; i++) { // past one sub-table (64) and the built-in root table (8 x 64)
        HANDLE h;
        ASSERT_EQ(NtDuplicateObject(ev, &h, 0), STATUS_SUCCESS) << i;
        ASSERT_EQ((ULONG)h & 3, 0u);
        dups.push_back(h);
    }
    std::vector<HANDLE> sorted = dups;
    std::sort(sorted.begin(), sorted.end());
    EXPECT_EQ(std::unique(sorted.begin(), sorted.end()), sorted.end()) << "distinct handles";
    HANDLE freed = dups[350];
    EXPECT_EQ(NtClose(freed), STATUS_SUCCESS);
    EXPECT_EQ(NtClose(freed), INVALID_HANDLE) << "closed twice";
    HANDLE reused;
    NtDuplicateObject(ev, &reused, 0);
    EXPECT_EQ(reused, freed) << "the freed slot comes back first";
    dups[350] = reused;
    HANDLE moved;
    ASSERT_EQ(NtDuplicateObject(dups[0], &moved, 1 /*DUPLICATE_CLOSE_SOURCE*/), STATUS_SUCCESS);
    EXPECT_EQ(moved, dups[0]) << "the copy takes the source's place: the same handle value, as on the stock kernel";
    dups[0] = moved;
    for (HANDLE h : dups)
        EXPECT_EQ(NtClose(h), STATUS_SUCCESS);
    NtClose(ev);
    EXPECT_EQ(NtClose((HANDLE)0x00FFFFF0), INVALID_HANDLE);
    EXPECT_EQ(NtClose(nullptr), INVALID_HANDLE);
}

// Symbolic links resolve and report their target.
TEST(Ob, SymbolicLinks) {
    HANDLE dir = MakeDirectory("\\ObTest5", OBJ_CASE_INSENSITIVE | OBJ_PERMANENT);
    HANDLE ev = MakeEvent("\\ObTest5\\Target", OBJ_CASE_INSENSITIVE | OBJ_PERMANENT);
    Name link("\\??\\Q:"), target("\\ObTest5");
    ASSERT_EQ(objects::CreateSymbolicLink(&link.s, &target.s), STATUS_SUCCESS);
    // Through the drive letter (the \?? fast path) and down into the target directory.
    Name via("\\??\\q:\\TARGET");
    PVOID o, direct;
    ASSERT_EQ(ObReferenceObjectByName(&via.s, OBJ_CASE_INSENSITIVE, &ExEventObjectType, nullptr, &o), STATUS_SUCCESS);
    ObReferenceObjectByHandle(ev, nullptr, &direct);
    EXPECT_EQ(o, direct);
    ObfDereferenceObject(o);
    ObfDereferenceObject(direct);
    // A link to a link-free path that is not a drive letter.
    Name link2("\\ObTest5\\ToTarget"), target2("\\ObTest5\\Target");
    ASSERT_EQ(objects::CreateSymbolicLink(&link2.s, &target2.s), STATUS_SUCCESS);
    ASSERT_EQ(ObReferenceObjectByName(&link2.s, OBJ_CASE_INSENSITIVE, &ExEventObjectType, nullptr, &o), STATUS_SUCCESS);
    ObfDereferenceObject(o);
    HANDLE lh;
    ASSERT_EQ(NtOpenSymbolicLinkObject(&lh, &link.a), STATUS_SUCCESS);
    char buf[64];
    OBJECT_STRING out = {0, sizeof(buf), buf};
    ULONG len = 0;
    ASSERT_EQ(NtQuerySymbolicLinkObject(lh, &out, &len), STATUS_SUCCESS);
    EXPECT_EQ(std::string(out.Buffer, out.Length), "\\ObTest5");
    EXPECT_EQ(len, 8u);
    OBJECT_STRING tiny = {0, 3, buf};
    EXPECT_EQ(NtQuerySymbolicLinkObject(lh, &tiny, &len), (NTSTATUS)0xC0000023);
    NtClose(lh);
    Name missing("\\??\\Z:"), nowhere("\\NoSuchThing");
    EXPECT_NE(objects::CreateSymbolicLink(&missing.s, &nowhere.s), STATUS_SUCCESS);
    NtClose(ev);
    NtClose(dir);
}

// --- Executive objects through handles

TEST(ExObjects, EventsThroughHandles) {
    HANDLE e = MakeEvent(nullptr);
    LONG prev = -1;
    LARGE_INTEGER zero;
    zero.QuadPart = 0;
    EXPECT_EQ(NtWaitForSingleObject(e, FALSE, &zero), STATUS_TIMEOUT);
    EXPECT_EQ(NtSetEvent(e, &prev), STATUS_SUCCESS);
    EXPECT_EQ(prev, 0);
    EXPECT_EQ(NtWaitForSingleObject(e, FALSE, &zero), STATUS_SUCCESS);
    EXPECT_EQ(NtClearEvent(e), STATUS_SUCCESS);
    EXPECT_EQ(NtWaitForSingleObject(e, FALSE, &zero), STATUS_TIMEOUT);
    EXPECT_EQ(NtPulseEvent(e, &prev), STATUS_SUCCESS);
    EXPECT_EQ(NtWaitForSingleObject(e, FALSE, &zero), STATUS_TIMEOUT);
    EXPECT_EQ(NtSetEvent((HANDLE)0x00FFFFF0, &prev), INVALID_HANDLE);
    NtClose(e);
}

// Asking for the object that has a name (OBJ_OPENIF) when that object is of another type is STATUS_OBJECT_TYPE_MISMATCH, not a name collision (the stock
// kernel's answer to the conformance title's ob.named.create: the caller is not handed an object of a type it did not ask for). A name that is given
// but empty makes an object without a name: the stock kernel refuses it (STATUS_OBJECT_NAME_INVALID), and OXOS refuses nothing that it can serve.
TEST(ObNames, MismatchAndEmptyName) {
    HANDLE dir = MakeDirectory("\\ObNamesTest");
    HANDLE event = MakeEvent("\\ObNamesTest\\Thing");
    HANDLE other = nullptr;
    Name openIf("\\ObNamesTest\\Thing", OBJ_CASE_INSENSITIVE | OBJ_OPENIF);
    EXPECT_EQ(NtCreateEvent(&other, &openIf.a, NotificationEvent, FALSE), NAME_EXISTS) << "the same type: the object that has the name";
    EXPECT_EQ(NtClose(other), STATUS_SUCCESS);
    EXPECT_EQ(NtCreateMutant(&other, &openIf.a, FALSE), TYPE_MISMATCH);
    EXPECT_EQ(NtCreateSemaphore(&other, &openIf.a, 0, 1), TYPE_MISMATCH);
    Name plain("\\ObNamesTest\\Thing");
    EXPECT_EQ(NtCreateMutant(&other, &plain.a, FALSE), NAME_COLLISION) << "without OBJ_OPENIF it is a collision";
    Name empty("", OBJ_CASE_INSENSITIVE, dir);
    EXPECT_EQ(NtCreateEvent(&other, &empty.a, NotificationEvent, FALSE), STATUS_SUCCESS) << "an empty name is an object without one";
    NtClose(other);
    EXPECT_EQ(NtCreateEvent(&other, &empty.a, NotificationEvent, FALSE), STATUS_SUCCESS) << "and a second one: neither took a name";
    NtClose(other);
    EXPECT_EQ(NtCreateEvent(&other, nullptr, NotificationEvent, FALSE), STATUS_SUCCESS) << "no name at all is an object without one";
    NtClose(other);
    NtClose(event);
    NtClose(dir);
}

// NtDuplicateObject that closes its source (option 1) hands back the source's own handle value, which goes on naming the object (the stock kernel's
// answers to the conformance title's ob.handle.duplicate); without the option the copy is another handle.
TEST(ObHandles, DuplicateCloseSource) {
    HANDLE event = nullptr, copy = nullptr, moved = nullptr;
    ASSERT_EQ(NtCreateEvent(&event, nullptr, NotificationEvent, FALSE), STATUS_SUCCESS);
    ASSERT_EQ(NtDuplicateObject(event, &copy, 0), STATUS_SUCCESS);
    EXPECT_NE(copy, event);
    EXPECT_EQ(NtClose(copy), STATUS_SUCCESS);
    ASSERT_EQ(NtDuplicateObject(event, &moved, 1), STATUS_SUCCESS);
    EXPECT_EQ(moved, event);
    EXPECT_EQ(NtSetEvent(moved, nullptr), STATUS_SUCCESS);
    EXPECT_EQ(NtClose(moved), STATUS_SUCCESS);
    EXPECT_EQ(NtClose(event), STATUS_INVALID_HANDLE) << "one handle, closed once";
}

// A wait for all of several objects cannot name the same object twice (STATUS_INVALID_PARAMETER_MIX, as the stock kernel answers the conformance title's
// ob.wait.multiple): served, the object would be taken twice, which drives a semaphore's count below zero. A wait for any may. The calling thread's own
// pseudo handle is taken as any thread handle (the stock kernel refuses it in this call; OXOS refuses nothing that it can serve).
TEST(ObWait, SameObjectTwice) {
    HANDLE event = nullptr;
    ASSERT_EQ(NtCreateEvent(&event, nullptr, NotificationEvent, TRUE), STATUS_SUCCESS);
    LARGE_INTEGER noWait;
    noWait.QuadPart = 0;
    HANDLE twice[2] = {event, event};
    EXPECT_EQ(NtWaitForMultipleObjectsEx(2, twice, WaitAll, KernelMode, FALSE, &noWait), (NTSTATUS)0xC0000030) << "STATUS_INVALID_PARAMETER_MIX";
    EXPECT_EQ(NtWaitForMultipleObjectsEx(2, twice, WaitAny, KernelMode, FALSE, &noWait), STATUS_SUCCESS);
    HANDLE withOwnThread[2] = {NtCurrentThread(), event};
    EXPECT_EQ(NtWaitForMultipleObjectsEx(2, withOwnThread, WaitAny, KernelMode, FALSE, &noWait), (NTSTATUS)1) << "the event, second in the list";
    EXPECT_EQ(NtWaitForMultipleObjectsEx(1, withOwnThread, WaitAny, KernelMode, FALSE, &noWait), (NTSTATUS)0x102) << "a running thread: a timeout";
    EXPECT_EQ(NtClose(event), STATUS_SUCCESS) << "no reference was left on the event";
}

// Semaphores and mutants through handles.
TEST(ExObjects, SemaphoresAndMutants) {
    HANDLE s, m;
    ASSERT_EQ(NtCreateSemaphore(&s, nullptr, 1, 2), STATUS_SUCCESS);
    LONG prev;
    EXPECT_EQ(NtReleaseSemaphore(s, 1, &prev), STATUS_SUCCESS);
    EXPECT_EQ(prev, 1);
    EXPECT_NE(NtReleaseSemaphore(s, 1, &prev), STATUS_SUCCESS) << "above the maximum";
    EXPECT_NE(NtCreateSemaphore(&s, nullptr, 3, 2), STATUS_SUCCESS) << "initial above maximum";
    ASSERT_EQ(NtCreateMutant(&m, nullptr, TRUE), STATUS_SUCCESS);
    EXPECT_EQ(NtReleaseMutant(m, &prev), STATUS_SUCCESS);
    EXPECT_EQ(prev, 0);
    EXPECT_NE(NtReleaseMutant(m, &prev), STATUS_SUCCESS) << "not owned";
    HANDLE both[2] = {s, m};
    EXPECT_EQ(NtWaitForMultipleObjectsEx(2, both, WaitAll, KernelMode, FALSE, nullptr), STATUS_SUCCESS);
    NtReleaseMutant(m, &prev);
    NtClose(s);
    NtClose(m);
}

TEST(ExObjects, TimersThroughHandles) {
    HANDLE t;
    ASSERT_EQ(NtCreateTimer(&t, nullptr, NotificationTimer), STATUS_SUCCESS);
    LARGE_INTEGER due = RelativeMs(5), zero;
    zero.QuadPart = 0;
    BOOLEAN state = TRUE;
    ASSERT_EQ(NtSetTimerEx(t, &due, nullptr, KernelMode, nullptr, FALSE, 0, &state), STATUS_SUCCESS);
    EXPECT_FALSE(state);
    EXPECT_EQ(NtWaitForSingleObject(t, FALSE, &zero), STATUS_TIMEOUT);
    EXPECT_EQ(NtWaitForSingleObject(t, FALSE, nullptr), STATUS_SUCCESS);
    NtSetTimerEx(t, &due, nullptr, KernelMode, nullptr, FALSE, 0, nullptr);
    EXPECT_EQ(NtCancelTimer(t, &state), STATUS_SUCCESS);
    EXPECT_FALSE(state);
    NtClose(t);
}

// Signal-and-wait, and yield.
TEST(ExObjects, SignalWaitYield) {
    HANDLE a = MakeEvent(nullptr), b = MakeEvent(nullptr);
    std::atomic<int> seen{0};
    PVOID ao;
    ObReferenceObjectByHandle(a, nullptr, &ao);
    PKTHREAD t = Spawn([&] {
        KeWaitForSingleObject(ao, Executive, KernelMode, FALSE, nullptr);
        seen = 1;
    });
    SleepMs(1);
    LARGE_INTEGER to = RelativeMs(5);
    EXPECT_EQ(NtSignalAndWaitForSingleObjectEx(a, b, KernelMode, FALSE, &to), STATUS_TIMEOUT);
    Join(t);
    EXPECT_EQ(seen, 1);
    ObfDereferenceObject(ao);
    EXPECT_EQ(NtYieldExecution(), (NTSTATUS)0x40000024) << "STATUS_NO_YIELD_PERFORMED: nothing else ready";
    NtClose(a);
    NtClose(b);
}

// A signal that cannot be made is a status for the caller, never a halt, and then nothing is waited for.
TEST(ExObjects, SignalAndWaitFails) {
    constexpr NTSTATUS LIMIT_EXCEEDED = (NTSTATUS)0xC0000047, NOT_OWNED = (NTSTATUS)0xC0000046;
    HANDLE full, taken, e;
    ASSERT_EQ(NtCreateSemaphore(&full, nullptr, 2, 2), STATUS_SUCCESS); // at its maximum
    ASSERT_EQ(NtCreateMutant(&taken, nullptr, FALSE), STATUS_SUCCESS);
    ASSERT_EQ(NtCreateEvent(&e, nullptr, SynchronizationEvent, TRUE), STATUS_SUCCESS); // signalled: a wait would take it
    EXPECT_EQ(NtSignalAndWaitForSingleObjectEx(full, e, KernelMode, FALSE, nullptr), LIMIT_EXCEEDED);
    SEMAPHORE_BASIC_INFORMATION si;
    NtQuerySemaphore(full, &si);
    EXPECT_EQ(si.CurrentCount, 2);
    LONG previous = -1;
    EXPECT_EQ(NtReleaseSemaphore(full, 1, &previous), LIMIT_EXCEEDED);
    // A mutant another thread owns.
    PVOID mutant;
    ASSERT_EQ(ObReferenceObjectByHandle(taken, &ExMutantObjectType, &mutant), STATUS_SUCCESS);
    KEVENT owned, release;
    KeInitializeEvent(&owned, NotificationEvent, FALSE);
    KeInitializeEvent(&release, NotificationEvent, FALSE);
    PKTHREAD owner = Spawn([&] {
        KeWaitForSingleObject(mutant, Executive, KernelMode, FALSE, nullptr);
        KeSetEvent(&owned, 0, FALSE);
        KeWaitForSingleObject(&release, Executive, KernelMode, FALSE, nullptr);
        KeReleaseMutant((PKMUTANT)mutant, 0, FALSE, FALSE);
    });
    KeWaitForSingleObject(&owned, Executive, KernelMode, FALSE, nullptr);
    EXPECT_EQ(NtSignalAndWaitForSingleObjectEx(taken, e, KernelMode, FALSE, nullptr), NOT_OWNED);
    EXPECT_EQ(NtReleaseMutant(taken, &previous), NOT_OWNED);
    EVENT_BASIC_INFORMATION ei;
    NtQueryEvent(e, &ei);
    EXPECT_EQ(ei.EventState, 1) << "no wait happened";
    KeSetEvent(&release, 0, FALSE);
    Join(owner);
    ObfDereferenceObject(mutant);
    for (HANDLE h : {full, taken, e})
        NtClose(h);
}

// A yield gives the CPU even to a lower-priority thread.
TEST(ExObjects, YieldToLowerPriority) {
    // A thread spinning on NtYieldExecution (SwitchToThread) while a lower-priority thread does the work must let it run (a zero-length delay would not: it
    // only yields to equal or higher priorities).
    std::atomic<int> done{0};
    PKTHREAD low = Spawn([&] { done = 1; }, 4);
    int spins = 0;
    while (!done && spins < 1000) {
        NtYieldExecution();
        spins++;
    }
    EXPECT_EQ(done, 1) << "the priority-4 thread never ran";
    EXPECT_LT(spins, 1000);
    Join(low);
    EXPECT_EQ(KeGetCurrentThread()->Priority, KeGetCurrentThread()->BasePriority);
}
