// tests/conformance_title: the run-time library's checks (Rtl*): the status-to-error sweep and its list on the hard disk, the case mappings swept over
// every character, string compares, the formatting engine, and the number, time and string conversions.
#include "conformance.h"

#include <cstring>
#include <initializer_list>

namespace conformance {
namespace {

// A counted wide string over text (not copied).
UNICODE_STRING MakeWideString(const WCHAR *text) {
    ULONG length = 0;
    while (text[length])
        length++;
    UNICODE_STRING string;
    string.Length = static_cast<USHORT>(length * sizeof(WCHAR));
    string.MaximumLength = string.Length;
    string.Buffer = const_cast<PWSTR>(text);
    return string;
}

// A wide text's characters as the kernel's WCHAR.
const WCHAR *CastToWide(const char16_t *text) {
    return reinterpret_cast<const WCHAR *>(text);
}

// --- Status to error

// What RtlNtStatusToDosError answers for a status it has no error for.
constexpr ULONG DEFAULT_ERROR = 317;

// The high words swept: every status the mapping can know, the customer and Win32 forms, and the 0xD forms of the 0xC ones.
constexpr USHORT SWEPT_HIGH_WORDS[] = {0x0000, 0x4000, 0x4002, 0x8000, 0x8009, 0xC000, 0xC002, 0xC003, 0xC098,
                                       0xD000, 0xD002, 0xD003, 0xD098, 0x8007, 0xC001, 0xC007, 0xE000};

// Room for the list of statuses with an error of their own: about a quarter of the swept statuses, sixteen characters a line.
constexpr ULONG STATUS_LIST_BYTES = 6 * 1024 * 1024;

// Appends "XXXXXXXX=N\n" to the list.
char *AppendStatusLine(char *at, ULONG status, ULONG error) {
    for (int shift = 28; shift >= 0; shift -= 4)
        *at++ = "0123456789ABCDEF"[status >> shift & 0xF];
    *at++ = '=';
    char digits[10];
    ULONG count = 0;
    do {
        digits[count++] = static_cast<char>('0' + error % 10);
        error /= 10;
    } while (error);
    while (count)
        *at++ = digits[--count];
    *at++ = '\n';
    return at;
}

// Writes the list to STATUS_LIST_FILE; the status of the step that failed, or success.
NTSTATUS WriteStatusList(const char *list, ULONG length) {
    constexpr ULONG PIECE = 0x10000;
    OPEN_RESULT file = OpenPath(STATUS_LIST_FILE, WRITE_ACCESS, FILE_ATTRIBUTE_NORMAL, 0, FILE_OVERWRITE_IF, FILE_NON_DIRECTORY_FILE);
    if (!file.Handle)
        return file.Status;
    NTSTATUS status = STATUS_SUCCESS;
    IO_STATUS_BLOCK iosb = {};
    for (ULONG at = 0; at < length && NT_SUCCESS(status); at += PIECE)
        status = NtWriteFile(file.Handle, nullptr, nullptr, nullptr, &iosb, const_cast<char *>(list + at), length - at < PIECE ? length - at : PIECE, nullptr);
    if (NT_SUCCESS(status))
        status = NtFlushBuffersFile(file.Handle, &iosb);
    CloseHandle(file.Handle);
    return status;
}

void CheckStatusToErrorSweep() {
    PVOID list = nullptr;
    SIZE_T listBytes = STATUS_LIST_BYTES;
    if (!NT_SUCCESS(NtAllocateVirtualMemory(&list, 0, &listBytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)))
        list = nullptr;
    char *at = static_cast<char *>(list);
    char *end = at ? at + STATUS_LIST_BYTES - 32 : nullptr;
    Sha1 digest;
    ULONG swept = 0, notDefault = 0;
    ULONG perHighWord[sizeof(SWEPT_HIGH_WORDS) / sizeof(SWEPT_HIGH_WORDS[0])] = {};
    ULONG group = 0;
    for (USHORT high : SWEPT_HIGH_WORDS) {
        for (ULONG low = 0; low < 0x10000; low++) {
            ULONG status = static_cast<ULONG>(high) << 16 | low;
            ULONG error = RtlNtStatusToDosError(static_cast<NTSTATUS>(status));
            digest.Add(&error, sizeof(error));
            swept++;
            if (error == DEFAULT_ERROR)
                continue;
            notDefault++;
            perHighWord[group]++;
            if (at && at < end)
                at = AppendStatusLine(at, status, error);
        }
        group++;
    }
    Record(swept);
    Record(notDefault);
    ULONG words[5];
    digest.Finish(words);
    RecordDigest(words);
    for (ULONG count : perHighWord)
        Record(count);
    Record(list ? static_cast<ULONG>(WriteStatusList(static_cast<char *>(list), static_cast<ULONG>(at - static_cast<char *>(list)))) : 0xFFFFFFFF);
    if (list) {
        listBytes = 0;
        NtFreeVirtualMemory(&list, &listBytes, MEM_RELEASE);
    }
}

void CheckStatusToErrorSamples() {
    constexpr ULONG STATUSES[] = {0x00000000, 0x00000102, 0x00000103, 0x40000000, 0x80000005, 0x80000006, 0x8000001A, 0xC0000001,
                                  0xC0000005, 0xC0000008, 0xC000000D, 0xC000000F, 0xC0000011, 0xC0000017, 0xC0000022, 0xC0000023,
                                  0xC0000034, 0xC0000035, 0xC000003A, 0xC0000043, 0xC000007F, 0xC00000BA, 0xC0000101, 0xC0000135,
                                  0xC000014F, 0xD0000034, 0x80070005, 0xC0070005, 0xC0010005, 0xE0001234, 0x20000005, 0xFFFFFFFF};
    for (ULONG status : STATUSES)
        Record(RtlNtStatusToDosError(static_cast<NTSTATUS>(status)));
}

// --- RtlNtStatusToDosError from several threads at once, and above PASSIVE_LEVEL

// What the threads ask, in four kinds: statuses that kernel calls return all the time, statuses that only a full table knows (more of them than a kernel
// that keeps a few recent answers can hold), statuses no table has, and statuses answered by rule.
constexpr ULONG THREAD_STATUSES[] = {
    0x00000000, 0x00000103, 0x80000005, 0x80000006, 0xC0000001, 0xC0000008, 0xC000000D, 0xC000000F, // returned by kernel calls
    0xC0000022, 0xC0000034, 0xC0000035, 0xC000003A, 0xC0000043, 0xC000007F, 0xC00000BA, 0xC0000101,
    0xC000000A, 0xC0000052, 0xC0000065, 0xC0000077, 0xC000008B, 0xC00000A4, 0xC00000BD, 0xC00000CF, // only in a full table
    0xC00000E5, 0xC00000FB, 0xC0000124, 0xC0000142, 0xC000015D, 0xC000017F, 0xC0000195, 0xC000020D,
    0xC000022D, 0xC0000247, 0xC0000279, 0xC0000135, 0x80090300, 0x8009030A, 0x80090320, 0xC0020001,
    0xC0020016, 0xC002002E, 0xC0020043, 0xC0030001, 0xC0030007, 0xC0030059, 0xC0980001, 0xC0980002,
    0x40000002, 0x40000009, 0x40020056, 0xD0000135,
    0xC0FFEE00, 0xC0000FFF, 0x00000102, 0x40000000, 0x8000FFFF, 0xC0020FFF, 0xC0070005,             // in no table
    0x80070005, 0xC0010005, 0xE0001234, 0x20000005, 0xFFFFFFFF,                                     // answered by rule
};
constexpr ULONG THREAD_STATUS_COUNT = sizeof(THREAD_STATUSES) / sizeof(THREAD_STATUSES[0]);
static_assert(THREAD_STATUS_COUNT == 64, "the threads' odd steps reach every status only in a list of a power of two");
constexpr ULONG STATUS_THREADS = 6, STATUS_SLEEPERS = 3, STATUS_SLEEPER_ROUNDS = 4;
// Each thread's step through the list: odd, so that it reaches all 64 statuses, and each thread in another order.
constexpr ULONG STATUS_THREAD_STEPS[STATUS_THREADS] = {1, 3, 5, 7, 11, 13};
// The first three threads' priorities, above the title's own 8: each of them sleeps a millisecond after every question, so it wakes on a clock tick
// and takes the processor from whichever thread is running, in the middle of whatever that one is doing.
constexpr LONG STATUS_SLEEPER_PRIORITIES[STATUS_SLEEPERS] = {9, 10, 11};
constexpr LONG STATUS_THREADS_LIMIT_MS = 60000;
constexpr ULONG STATUS_RUNNER_LIMIT = 4000000; // a runner's questions at most: it ends even when no sleeper ever does

struct STATUS_THREAD {
    const ULONG *Expected; // every status's error, as one thread alone got it before the threads started
    ULONG Step;            // this thread's step through the list
    LONG Priority;         // a sleeper's priority; 0: a runner, at the title's own priority, asking without a pause until the sleepers are done
    HANDLE Go;             // the event all the threads start on
    ULONG Calls, Wrong;    // how many it asked, and how many answers were not the expected one
};
// The threads' records and expected answers: not on the check's stack, which a thread that outlives the check's wait would still write to.
STATUS_THREAD StatusThreads[STATUS_THREADS];
ULONG ExpectedErrors[THREAD_STATUS_COUNT];
volatile LONG StatusSleepersAsking; // the sleepers that have not asked all their questions yet

void AskStatusesFromThread(void *context) {
    STATUS_THREAD *thread = static_cast<STATUS_THREAD *>(context);
    bool sleeper = thread->Priority != 0;
    if (sleeper)
        KeSetPriorityThread(KeGetCurrentThread(), thread->Priority);
    NtWaitForSingleObject(thread->Go, FALSE, nullptr);
    ULONG at = thread->Step;
    ULONG questions = sleeper ? STATUS_SLEEPER_ROUNDS * THREAD_STATUS_COUNT : STATUS_RUNNER_LIMIT;
    while (thread->Calls < questions && (sleeper || StatusSleepersAsking != 0)) {
        ULONG error = RtlNtStatusToDosError(static_cast<NTSTATUS>(THREAD_STATUSES[at]));
        thread->Calls++;
        if (error != thread->Expected[at])
            thread->Wrong++;
        at = (at + thread->Step) % THREAD_STATUS_COUNT;
        if (sleeper)
            SleepMilliseconds(1);
    }
    if (sleeper)
        InterlockedDecrement(&StatusSleepersAsking);
}

// Six threads ask the same 64 statuses at the same time, each in another order: three above the title's priority that sleep a millisecond after every
// question (four times round the list each) and so cut into the other three, which ask without a pause until those are done. Every answer must be the
// one a thread alone got. The words: the SHA-1 of those 64 answers, the threads started and ended, the sleepers' questions, whether each of the other
// three got round the list at least once, the answers that were wrong, and how many of the 64 are wrong when one thread asks again afterwards.
void CheckStatusToErrorFromThreads() {
    Sha1 digest;
    for (ULONG i = 0; i < THREAD_STATUS_COUNT; i++) {
        ExpectedErrors[i] = RtlNtStatusToDosError(static_cast<NTSTATUS>(THREAD_STATUSES[i]));
        digest.Add(&ExpectedErrors[i], sizeof(ExpectedErrors[i]));
    }
    ULONG words[5];
    digest.Finish(words);
    RecordDigest(words);

    HANDLE go = CreateEvent(NOTIFICATION_EVENT);
    HANDLE threads[STATUS_THREADS] = {};
    ULONG started = 0, ended = 0, sleepersAsked = 0, runnersWentRound = 0, wrong = 0;
    StatusSleepersAsking = 0;
    for (ULONG i = 0; i < STATUS_THREADS; i++) {
        LONG priority = i < STATUS_SLEEPERS ? STATUS_SLEEPER_PRIORITIES[i] : 0;
        StatusThreads[i] = {ExpectedErrors, STATUS_THREAD_STEPS[i], priority, go, 0, 0};
        threads[i] = StartThread(AskStatusesFromThread, &StatusThreads[i]);
        started += threads[i] != nullptr;
        if (threads[i] && priority)
            InterlockedIncrement(&StatusSleepersAsking);
    }
    NtSetEvent(go, nullptr);
    for (ULONG i = 0; i < STATUS_THREADS; i++) {
        if (!threads[i])
            continue;
        LARGE_INTEGER limit = MakeInterval(STATUS_THREADS_LIMIT_MS);
        ended += NtWaitForSingleObject(threads[i], FALSE, &limit) == STATUS_SUCCESS;
        CloseHandle(threads[i]);
        if (i < STATUS_SLEEPERS)
            sleepersAsked += StatusThreads[i].Calls;
        else
            runnersWentRound += StatusThreads[i].Calls >= THREAD_STATUS_COUNT;
        wrong += StatusThreads[i].Wrong;
    }
    CloseHandle(go);
    Record(started);
    Record(ended);
    Record(sleepersAsked);
    Record(runnersWentRound);
    Record(wrong);
    ULONG wrongAfterwards = 0;
    for (ULONG i = 0; i < THREAD_STATUS_COUNT; i++)
        wrongAfterwards += RtlNtStatusToDosError(static_cast<NTSTATUS>(THREAD_STATUSES[i])) != ExpectedErrors[i];
    Record(wrongAfterwards);
}

// A status that only a full table knows, asked above PASSIVE_LEVEL: first when nothing has asked it lately (ten other such statuses were asked since),
// then, back at PASSIVE_LEVEL, once more, and then above PASSIVE_LEVEL again. With it a status kernel calls return, also above PASSIVE_LEVEL.
void CheckStatusToErrorAtDispatchLevel() {
    constexpr ULONG ASKED_BEFORE[] = {0xC0000057, 0xC0000058, 0xC0000059, 0xC000005A, 0xC000005B, 0xC000005C, 0xC000005D, 0xC000005E, 0xC000005F, 0xC0000060};
    constexpr ULONG STATUS = 0xC0000062;
    for (ULONG status : ASKED_BEFORE)
        RtlNtStatusToDosError(static_cast<NTSTATUS>(status));
    KIRQL irql = KeRaiseIrqlToDpcLevel();
    ULONG raisedFirst = RtlNtStatusToDosError(static_cast<NTSTATUS>(STATUS));
    ULONG raisedCommon = RtlNtStatusToDosError(static_cast<NTSTATUS>(0xC0000034));
    KfLowerIrql(irql);
    ULONG passive = RtlNtStatusToDosError(static_cast<NTSTATUS>(STATUS));
    irql = KeRaiseIrqlToDpcLevel();
    ULONG raisedAgain = RtlNtStatusToDosError(static_cast<NTSTATUS>(STATUS));
    KfLowerIrql(irql);
    Record(raisedFirst);
    Record(raisedCommon);
    Record(passive);
    Record(raisedAgain);
}

// --- Case mappings

// Sweeps one of the wide case mappings over every character: how many change, the SHA-1 of all 65 536 results (two bytes each, low byte first), the first
// and last character that changes, and how many change in each range of RANGE_STARTS.
void SweepWideCase(WCHAR(NTAPI *convert)(WCHAR)) {
    constexpr ULONG RANGE_STARTS[] = {0x0000, 0x0080, 0x0100, 0x0400, 0x0600, 0x2000};
    constexpr ULONG RANGES = sizeof(RANGE_STARTS) / sizeof(RANGE_STARTS[0]);
    Sha1 digest;
    ULONG changed = 0, first = 0xFFFFFFFF, last = 0xFFFFFFFF;
    ULONG perRange[RANGES] = {};
    for (ULONG character = 0; character < 0x10000; character++) {
        WCHAR result = convert(static_cast<WCHAR>(character));
        digest.Add(&result, sizeof(result));
        if (result == character)
            continue;
        changed++;
        if (first == 0xFFFFFFFF)
            first = character;
        last = character;
        ULONG range = RANGES - 1;
        while (character < RANGE_STARTS[range])
            range--;
        perRange[range]++;
    }
    Record(changed);
    ULONG words[5];
    digest.Finish(words);
    RecordDigest(words);
    Record(first);
    Record(last);
    for (ULONG count : perRange)
        Record(count);
}

void CheckUpcaseUnicodeSweep() {
    SweepWideCase(RtlUpcaseUnicodeChar);
}

void CheckDowncaseUnicodeSweep() {
    SweepWideCase(RtlDowncaseUnicodeChar);
}

// Sweeps one of the 8-bit case mappings over every byte: how many change, the SHA-1 of the 256 results, and a bit for each byte that changes (the bytes
// 0x00-0x1F in the first word, bit 0 for the lowest).
void SweepByteCase(CHAR(NTAPI *convert)(CHAR)) {
    Sha1 digest;
    ULONG changed = 0;
    ULONG bits[8] = {};
    for (ULONG byte = 0; byte < 256; byte++) {
        auto result = static_cast<UCHAR>(convert(static_cast<CHAR>(byte)));
        digest.Add(&result, 1);
        if (result == byte)
            continue;
        changed++;
        bits[byte / 32] |= 1u << (byte % 32);
    }
    Record(changed);
    ULONG words[5];
    digest.Finish(words);
    RecordDigest(words);
    for (ULONG word : bits)
        Record(word);
}

void CheckUpperCharSweep() {
    SweepByteCase(RtlUpperChar);
}

void CheckLowerCharSweep() {
    SweepByteCase(RtlLowerChar);
}

// --- Compares

void CheckCompareStrings() {
    struct PAIR {
        const char *First, *Second;
        BOOLEAN IgnoreCase;
    };
    // 0xE9 and 0xC9 are e and E with an acute accent, 0xE0 and 0xC0 a and A with a grave one, 0xF7 and 0xD7 the division and multiplication signs (0x20
    // apart, like a letter's two cases), 0xFF y with a diaeresis, whose capital no 8-bit character holds.
    constexpr PAIR PAIRS[] = {
        {"abc", "ABC", FALSE},   {"abc", "ABC", TRUE},   {"\xE9", "\xC9", FALSE}, {"\xE9", "\xC9", TRUE}, {"\xE0", "\xC0", TRUE}, {"\xF7", "\xD7", TRUE},
        {"\xFF", "?", TRUE},     {"\xFF", "Y", TRUE},    {"a", "ab", TRUE},       {"", "", TRUE},         {"\x80", "\x7F", FALSE}, {"abd", "ABC", TRUE},
    };
    for (const PAIR &pair : PAIRS) {
        STRING first = MakeString(pair.First), second = MakeString(pair.Second);
        Record(RtlCompareString(&first, &second, pair.IgnoreCase));
        Record(RtlEqualString(&first, &second, pair.IgnoreCase));
    }
}

void CheckCompareUnicodeStrings() {
    struct PAIR {
        const char16_t *First, *Second;
        BOOLEAN IgnoreCase;
    };
    // Letters with two cases from Latin-1, Latin Extended-A, Greek, Cyrillic and Armenian; the signs 0x20 apart; y with a diaeresis and its capital.
    constexpr PAIR PAIRS[] = {
        {u"abc", u"ABC", FALSE},     {u"abc", u"ABC", TRUE},       {u"é", u"É", TRUE}, {u"ā", u"Ā", TRUE}, {u"α", u"Α", TRUE},
        {u"а", u"А", TRUE}, {u"ա", u"Ա", TRUE}, {u"÷", u"×", TRUE}, {u"ÿ", u"Ÿ", TRUE}, {u"￿", u"\u0001", FALSE},
        {u"a", u"ab", TRUE},         {u"abd", u"ABC", TRUE},
    };
    for (const PAIR &pair : PAIRS) {
        UNICODE_STRING first = MakeWideString(CastToWide(pair.First)), second = MakeWideString(CastToWide(pair.Second));
        Record(RtlCompareUnicodeString(&first, &second, pair.IgnoreCase));
        Record(RtlEqualUnicodeString(&first, &second, pair.IgnoreCase));
    }
}

// --- Formatting

// The texts the format checks print, with zeros after them: a kernel that reads one in the other width stops at once.
constexpr char NARROW_TEXT[16] = "abc";
constexpr WCHAR WIDE_TEXT[16] = {'a', 'b', 'c'};

// Room for a formatted text; the kernel is told of a little less.
constexpr ULONG FORMAT_BYTES = 256;

// Four result words for one format: what the call returns, a fingerprint of the text up to its end, and its first eight characters.
template <typename... Arguments> void RecordFormat(const char *format, Arguments... arguments) {
    char text[FORMAT_BYTES];
    std::memset(text, 0xAA, sizeof(text));
    int returned = RtlSnprintf(text, FORMAT_BYTES - 16, format, arguments..., 0, 0, 0, 0);
    ULONG length = 0;
    while (length < FORMAT_BYTES && text[length])
        length++;
    Record(static_cast<ULONG>(returned));
    Record(HashBytes(text, length));
    RecordBytes(text, length < 8 ? length : 8, 2);
}

void CheckFormatStrings() {
    STRING counted = MakeString(NARROW_TEXT);
    UNICODE_STRING countedWide = MakeWideString(WIDE_TEXT);
    RecordFormat("[%s]", NARROW_TEXT);
    RecordFormat("[%hs]", NARROW_TEXT);
    RecordFormat("[%ws]", WIDE_TEXT);
    RecordFormat("[%ls]", WIDE_TEXT);
    RecordFormat("[%S]", WIDE_TEXT);
    RecordFormat("[%c%hc%wc]", 'x', 'y', static_cast<int>(L'z'));
    RecordFormat("[%Z]", &counted);
    RecordFormat("[%wZ]", &countedWide);
}

void CheckFormatNullStrings() {
    RecordFormat("[%s]", static_cast<const char *>(nullptr));
    RecordFormat("[%ws]", static_cast<const WCHAR *>(nullptr));
    RecordFormat("[%Z]", static_cast<STRING *>(nullptr));
}

void CheckFormatIntegers() {
    constexpr LONGLONG WIDE_VALUE = 0x123456789AB;
    RecordFormat("%d|%i|%u", -1, -1, -1);
    RecordFormat("%x|%X|%o", 0xABCDEF, 0xABCDEF, 8);
    RecordFormat("%I64d|%d", WIDE_VALUE, 7);
    RecordFormat("%I64x|%I64u|%d", WIDE_VALUE, WIDE_VALUE, 7);
    RecordFormat("%lld|%d", WIDE_VALUE, 7);
    RecordFormat("%Id|%Iu|%d", 5, 6, 7);
    RecordFormat("%5d|%-5d|%05d|", 42, 42, 42);
    RecordFormat("%#x|%#X|%#o|%#x", 255, 255, 8, 0);
}

void CheckFormatFlags() {
    RecordFormat("%+d|% d|%+d", 5, 5, -5);
    RecordFormat("%.3d|%8.3d|%-8.3d|", 7, 7, 7);
    RecordFormat("%hd|%hu|%hx", 0x12345, 0x12345, 0x12345);
    RecordFormat("%p|%P", reinterpret_cast<void *>(0x1234ABCD), reinterpret_cast<void *>(0x1234ABCD));
    RecordFormat("%ld|%lu|%lx", -2L, -2L, -2L);
    RecordFormat("%%|%c|%5c|%-5c|", 'a', 'b', 'c');
    RecordFormat("%10s|%-10s|%.2s|", NARROW_TEXT, NARROW_TEXT, NARROW_TEXT);
    RecordFormat("%*d|%-*d|%.*s|", 5, 42, 5, 42, 2, NARROW_TEXT);
}

void CheckFormatFloats() {
    RecordFormat("%f|%d", 1.5, 7);
    RecordFormat("%e|%d", 1.5, 7);
    RecordFormat("%g|%d", 1.5, 7);
    RecordFormat("%.2f|%d", 2.25, 7);
}

void CheckFormatUnknownConversions() {
    RecordFormat("%q|%d", 1, 2);
    RecordFormat("abc%");
    RecordFormat("%y%d", 3);
    RecordFormat("%5|%d", 4);
    RecordFormat("%lq|%d", 5, 6);
    RecordFormat("%hhd|%d", 0x1234, 7);
}

void CheckFormatTruncation() {
    constexpr ULONG SIZES[] = {4, 8, 9, 1, 0};
    char text[32];
    for (ULONG size : SIZES) {
        std::memset(text, 0xAA, sizeof(text));
        Record(static_cast<ULONG>(RtlSnprintf(text, size, "%s", "abcdefgh")));
        RecordBytes(text, 12, 3);
    }
    std::memset(text, 0xAA, sizeof(text));
    Record(static_cast<ULONG>(RtlSnprintf(text, 4, "%d", 123456)));
    RecordBytes(text, 8, 2);
    std::memset(text, 0xAA, sizeof(text));
    Record(static_cast<ULONG>(RtlSprintf(text, "%s", "abcdefgh")));
    RecordBytes(text, 12, 3);
}

// --- Numbers

void CheckCharToInteger() {
    struct REQUEST {
        const char *Text;
        ULONG Base;
    };
    constexpr REQUEST REQUESTS[] = {{"123", 0}, {"0x1F", 0}, {"0o17", 0},  {"0b101", 0},      {"017", 0},  {"-5", 10}, {"  42", 10}, {"12abc", 10},
                                    {"", 10},   {"ff", 16},  {"zz", 36},   {"4294967296", 10}, {"+7", 10},  {"9", 8},   {"\t5", 10},  {"0x", 0}};
    for (const REQUEST &request : REQUESTS) {
        ULONG value = 0x5555;
        Record(RtlCharToInteger(request.Text, request.Base, &value));
        Record(value);
    }
}

void CheckIntegerToChar() {
    struct REQUEST {
        ULONG Value, Base;
        LONG Length;
    };
    constexpr REQUEST REQUESTS[] = {{255, 16, 8}, {255, 2, 4}, {255, 2, 8},          {255, 2, 9},   {0, 10, 2},
                                    {123, 0, 8},  {123, 7, 8}, {0xFFFFFFFF, 10, 16}, {255, 16, -2}, {255, 16, 0}};
    for (const REQUEST &request : REQUESTS) {
        char text[40];
        std::memset(text, 0xAA, sizeof(text));
        Record(RtlIntegerToChar(request.Value, request.Base, request.Length, text));
        RecordBytes(text, 8, 2);
    }
}

void CheckUnicodeIntegers() {
    struct REQUEST {
        const char16_t *Text;
        ULONG Base;
    };
    // The empty text has zeros after it: what a kernel that reads past a text's end finds there is the same on every run.
    constexpr REQUEST REQUESTS[] = {{u"0x10", 0}, {u"-0x10", 0}, {u"  7", 0}, {u"0b11", 0}, {u"12", 16}, {u"\0\0\0\0\0\0\0", 0}, {u"z", 10}};
    for (const REQUEST &request : REQUESTS) {
        UNICODE_STRING text = MakeWideString(CastToWide(request.Text));
        ULONG value = 0x5555;
        Record(RtlUnicodeStringToInteger(&text, request.Base, &value));
        Record(value);
    }

    // 1234 into room for two characters, for exactly four, and for more; then a base that is none.
    struct OUTPUT {
        ULONG Base, Bytes;
    };
    constexpr OUTPUT OUTPUTS[] = {{10, 4}, {10, 8}, {10, 20}, {3, 20}};
    for (const OUTPUT &output : OUTPUTS) {
        WCHAR characters[16];
        std::memset(characters, 0xAA, sizeof(characters));
        UNICODE_STRING text;
        text.Length = 0;
        text.MaximumLength = static_cast<USHORT>(output.Bytes);
        text.Buffer = characters;
        Record(RtlIntegerToUnicodeString(1234, output.Base, &text));
        Record(text.Length);
        RecordBytes(characters, 8, 2);
    }
}

void CheckExtendedArithmetic() {
    LARGE_INTEGER value, result;
    value.QuadPart = 0x0000000100000000;
    result = RtlExtendedIntegerMultiply(value, -3);
    Record(result.LowPart);
    Record(result.HighPart);
    value.QuadPart = 0x7FFFFFFFFFFFFFFF;
    result = RtlExtendedIntegerMultiply(value, 2);
    Record(result.LowPart);
    Record(result.HighPart);
    value.QuadPart = 0x1234567890ABCDEF;
    ULONG remainder = 0x5555;
    result = RtlExtendedLargeIntegerDivide(value, 1000, &remainder);
    Record(result.LowPart);
    Record(result.HighPart);
    Record(remainder);
    result = RtlExtendedLargeIntegerDivide(value, 7, nullptr);
    Record(result.LowPart);
    Record(result.HighPart);

    // A division by 10 000 as a multiplication and a shift, of a positive and of a negative number.
    LARGE_INTEGER magic;
    magic.QuadPart = static_cast<LONGLONG>(0xD1B71758E219652C);
    value.QuadPart = 1000000000000;
    result = RtlExtendedMagicDivide(value, magic, 13);
    Record(result.LowPart);
    Record(result.HighPart);
    value.QuadPart = -1000000000000;
    result = RtlExtendedMagicDivide(value, magic, 13);
    Record(result.LowPart);
    Record(result.HighPart);
    Record(RtlUlongByteSwap(0x11223344));
    Record(RtlUshortByteSwap(0x1122));
}

// --- Times

// Three result words for a time's fields.
void RecordTimeFields(const TIME_FIELDS &fields) {
    auto word = [](CSHORT field) {
        return static_cast<ULONG>(static_cast<USHORT>(field));
    };
    auto byte = [](CSHORT field) {
        return static_cast<ULONG>(static_cast<UCHAR>(field));
    };
    Record(word(fields.Year) | word(fields.Month) << 16);
    Record(byte(fields.Day) | byte(fields.Hour) << 8 | byte(fields.Minute) << 16 | byte(fields.Second) << 24);
    Record(word(fields.Millisecond) | word(fields.Weekday) << 16);
}

void CheckTimeFields() {
    // The first moment, 2004-02-29 23:59:59.999, and the last positive time.
    for (LONGLONG moment : {0LL, 0x01C3FF2023BAD8F0LL, 0x7FFFFFFFFFFFFFFFLL}) {
        LARGE_INTEGER time;
        time.QuadPart = moment;
        TIME_FIELDS fields = {};
        RtlTimeToTimeFields(&time, &fields);
        RecordTimeFields(fields);
    }
    // Year, month, day, hour, minute, second, millisecond: a leap day, then fields no date has.
    constexpr CSHORT FIELDS[][7] = {
        {2004, 2, 29, 23, 59, 59, 999}, {2001, 2, 29, 0, 0, 0, 0},  {1601, 1, 1, 0, 0, 0, 0},  {1600, 12, 31, 0, 0, 0, 0}, {2004, 13, 1, 0, 0, 0, 0},
        {2004, 1, 0, 0, 0, 0, 0},       {2004, 1, 1, 24, 0, 0, 0},  {2004, 1, 1, 0, 60, 0, 0}, {2004, 1, 1, 0, 0, 0, 1000}, {30827, 1, 1, 0, 0, 0, 0},
        {30828, 1, 1, 0, 0, 0, 0},
    };
    for (const CSHORT *values : FIELDS) {
        TIME_FIELDS fields = {values[0], values[1], values[2], values[3], values[4], values[5], values[6], 0};
        LARGE_INTEGER time;
        time.QuadPart = 0x5555555555555555;
        Record(RtlTimeFieldsToTime(&fields, &time));
        Record(time.HighPart);
    }
}

// --- Strings

void CheckConversionsToMultiByte() {
    char bytes[16];
    ULONG length;
    // No room for all, exactly room, characters no byte holds, a source of half a character more, no room at all.
    struct REQUEST {
        const char16_t *Text;
        ULONG TextBytes, Room;
    };
    constexpr REQUEST REQUESTS[] = {{u"abcd", 8, 2}, {u"abcd", 8, 4}, {u"\u0100\u00E9\u20AC", 6, 8}, {u"ab", 3, 8}, {u"abcd", 8, 0}};
    for (const REQUEST &request : REQUESTS) {
        std::memset(bytes, 0xAA, sizeof(bytes));
        length = 0x5555;
        Record(RtlUnicodeToMultiByteN(bytes, request.Room, &length, CastToWide(request.Text), request.TextBytes));
        Record(length);
        RecordBytes(bytes, 8, 1);
    }
    std::memset(bytes, 0xAA, sizeof(bytes));
    length = 0x5555;
    Record(RtlUpcaseUnicodeToMultiByteN(bytes, 8, &length, CastToWide(u"a\u00E9\u0101\u00FF"), 8));
    Record(length);
    RecordBytes(bytes, 8, 1);
    length = 0x5555;
    Record(RtlUnicodeToMultiByteSize(&length, CastToWide(u"ab\u0100"), 6));
    Record(length);
}

void CheckConversionsToUnicode() {
    WCHAR characters[8];
    ULONG length;
    // No room for all, exactly room, room that is no whole character, bytes above 0x7F.
    struct REQUEST {
        const char *Text;
        ULONG TextBytes, Room;
    };
    constexpr REQUEST REQUESTS[] = {{"abcd", 4, 4}, {"abcd", 4, 8}, {"abcd", 4, 3}, {"\x80\xFF", 2, 8}};
    for (const REQUEST &request : REQUESTS) {
        std::memset(characters, 0xAA, sizeof(characters));
        length = 0x5555;
        Record(RtlMultiByteToUnicodeN(characters, request.Room, &length, request.Text, request.TextBytes));
        Record(length);
        RecordBytes(characters, 8, 2);
    }
    length = 0x5555;
    Record(RtlMultiByteToUnicodeSize(&length, "abc", 3));
    Record(length);
}

void CheckStringConversions() {
    STRING narrow = MakeString("abcd");
    UNICODE_STRING wide = MakeWideString(CastToWide(u"abcd"));

    // To a wide string with room for two characters, for exactly four, and for four and the zero after them; then one the kernel allocates.
    for (USHORT room : {4, 8, 10}) {
        WCHAR characters[8];
        std::memset(characters, 0xAA, sizeof(characters));
        UNICODE_STRING destination = {0, room, characters};
        Record(RtlAnsiStringToUnicodeString(&destination, &narrow, FALSE));
        Record(destination.Length);
        Record(characters[4]);
    }
    UNICODE_STRING allocatedWide = {};
    Record(RtlAnsiStringToUnicodeString(&allocatedWide, &narrow, TRUE));
    Record(allocatedWide.Length);
    Record(allocatedWide.MaximumLength);
    if (allocatedWide.Buffer)
        RtlFreeUnicodeString(&allocatedWide);

    // The same the other way.
    for (USHORT room : {2, 4, 5}) {
        char bytes[8];
        std::memset(bytes, 0xAA, sizeof(bytes));
        STRING destination = {0, room, bytes};
        Record(RtlUnicodeStringToAnsiString(&destination, &wide, FALSE));
        Record(destination.Length);
        Record(static_cast<UCHAR>(bytes[4]));
    }
    STRING allocated = {};
    Record(RtlUnicodeStringToAnsiString(&allocated, &wide, TRUE));
    Record(allocated.Length);
    Record(allocated.MaximumLength);
    if (allocated.Buffer)
        RtlFreeAnsiString(&allocated);

    // Case conversions into room for two characters.
    WCHAR characters[8];
    std::memset(characters, 0xAA, sizeof(characters));
    UNICODE_STRING destination = {0, 4, characters};
    Record(RtlUpcaseUnicodeString(&destination, &wide, FALSE));
    Record(destination.Length);
    destination = {0, 4, characters};
    Record(RtlDowncaseUnicodeString(&destination, &wide, FALSE));
    Record(destination.Length);
}

void CheckStringAppendAndCopy() {
    char bytes[16] = "abc";
    STRING destination = {3, 5, bytes};
    STRING two = MakeString("de"), three = MakeString("def"), four = MakeString("a\xE9z\xFF");
    Record(RtlAppendStringToString(&destination, &two));
    Record(destination.Length);
    Record(RtlAppendStringToString(&destination, &three));
    Record(destination.Length);
    WCHAR characters[8] = {'a'};
    UNICODE_STRING wide = {2, 6, characters};
    UNICODE_STRING wideTwo = MakeWideString(CastToWide(u"bc"));
    Record(RtlAppendUnicodeToString(&wide, CastToWide(u"bc")));
    Record(wide.Length);
    Record(RtlAppendUnicodeToString(&wide, CastToWide(u"d")));
    Record(wide.Length);
    wide.Length = 2;
    Record(RtlAppendUnicodeStringToString(&wide, &wideTwo));
    Record(wide.Length);

    // Copies into less room, and of nothing.
    destination = {0, 2, bytes};
    RtlCopyString(&destination, &four);
    Record(destination.Length);
    RtlCopyString(&destination, nullptr);
    Record(destination.Length);
    std::memset(bytes, 0xAA, sizeof(bytes));
    destination = {0, 8, bytes};
    RtlUpperString(&destination, &four);
    Record(destination.Length);
    RecordBytes(bytes, 8, 2);

    // Counted strings made from text.
    STRING made = {0x55, 0x55, bytes};
    RtlInitAnsiString(&made, nullptr);
    Record(made.Length | static_cast<ULONG>(made.MaximumLength) << 16);
    RtlInitAnsiString(&made, "abc");
    Record(made.Length | static_cast<ULONG>(made.MaximumLength) << 16);
    UNICODE_STRING madeWide = {0x55, 0x55, characters};
    RtlInitUnicodeString(&madeWide, nullptr);
    Record(madeWide.Length | static_cast<ULONG>(madeWide.MaximumLength) << 16);
    RtlInitUnicodeString(&madeWide, CastToWide(u"abc"));
    Record(madeWide.Length | static_cast<ULONG>(madeWide.MaximumLength) << 16);
    UNICODE_STRING created = {};
    Record(RtlCreateUnicodeString(&created, CastToWide(u"abc")));
    Record(created.Length | static_cast<ULONG>(created.MaximumLength) << 16);
    if (created.Buffer)
        RtlFreeUnicodeString(&created);
}

void CheckMemoryHelpers() {
    UCHAR first[8] = {1, 2, 3, 4, 5, 6, 7, 8}, second[8] = {1, 2, 3, 4, 5, 9, 7, 8};
    Record(RtlCompareMemory(first, second, 8));
    Record(RtlCompareMemory(first, first, 8));
    Record(RtlCompareMemory(first, second, 0));
    ULONG words[4] = {0x11223344, 0x11223344, 0x11223344, 0x55667788};
    Record(RtlCompareMemoryUlong(words, 16, 0x11223344));
    Record(RtlCompareMemoryUlong(words, 6, 0x11223344));
    Record(RtlCompareMemoryUlong(words, 16, 0x99999999));

    // A fill of ten bytes with a 32-bit pattern: how many bytes change.
    UCHAR bytes[16];
    std::memset(bytes, 0xAA, sizeof(bytes));
    RtlFillMemoryUlong(bytes, 10, 0x11223344);
    ULONG filled = 0;
    for (UCHAR byte : bytes) {
        if (byte != 0xAA)
            filled++;
    }
    Record(filled);
    std::memset(bytes, 0xAA, sizeof(bytes));
    RtlFillMemory(bytes, 5, 0x11);
    RtlZeroMemory(bytes + 8, 3);
    RecordBytes(bytes, 12, 3);
    UCHAR moved[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    RtlMoveMemory(moved + 2, moved, 6);
    RecordBytes(moved, 8, 2);
    RtlMoveMemory(moved, moved + 2, 6);
    RecordBytes(moved, 8, 2);
}

const CHECK CHECKS[] = {
    {"rtl.status_to_error.sweep",
     "statuses_swept,not_default,sha1_0,sha1_1,sha1_2,sha1_3,sha1_4,not_default_0000,not_default_4000,not_default_4002,not_default_8000,not_default_8009,"
     "not_default_c000,not_default_c002,not_default_c003,not_default_c098,not_default_d000,not_default_d002,not_default_d003,not_default_d098,"
     "not_default_8007,not_default_c001,not_default_c007,not_default_e000,list_file_status",
     CheckStatusToErrorSweep},
    {"rtl.status_to_error.samples",
     "status_00000000,status_00000102,status_00000103,status_40000000,status_80000005,status_80000006,status_8000001a,status_c0000001,status_c0000005,"
     "status_c0000008,status_c000000d,status_c000000f,status_c0000011,status_c0000017,status_c0000022,status_c0000023,status_c0000034,status_c0000035,"
     "status_c000003a,status_c0000043,status_c000007f,status_c00000ba,status_c0000101,status_c0000135,status_c000014f,status_d0000034,status_80070005,"
     "status_c0070005,status_c0010005,status_e0001234,status_20000005,status_ffffffff",
     CheckStatusToErrorSamples},
    {"rtl.status_to_error.threads",
     "sha1_0,sha1_1,sha1_2,sha1_3,sha1_4,threads_started,threads_ended,sleepers_asked,runners_went_round,wrong_answers,wrong_afterwards",
     CheckStatusToErrorFromThreads},
    {"rtl.status_to_error.raised_irql", "raised_first,raised_common_status,passive,raised_again", CheckStatusToErrorAtDispatchLevel},
    {"rtl.case.upcase_unicode_sweep",
     "changed,sha1_0,sha1_1,sha1_2,sha1_3,sha1_4,first_changed,last_changed,changed_0000_007f,changed_0080_00ff,changed_0100_03ff,changed_0400_05ff,"
     "changed_0600_1fff,changed_2000_ffff",
     CheckUpcaseUnicodeSweep},
    {"rtl.case.downcase_unicode_sweep",
     "changed,sha1_0,sha1_1,sha1_2,sha1_3,sha1_4,first_changed,last_changed,changed_0000_007f,changed_0080_00ff,changed_0100_03ff,changed_0400_05ff,"
     "changed_0600_1fff,changed_2000_ffff",
     CheckDowncaseUnicodeSweep},
    {"rtl.case.upper_char_sweep",
     "changed,sha1_0,sha1_1,sha1_2,sha1_3,sha1_4,bytes_00_1f,bytes_20_3f,bytes_40_5f,bytes_60_7f,bytes_80_9f,bytes_a0_bf,bytes_c0_df,bytes_e0_ff",
     CheckUpperCharSweep},
    {"rtl.case.lower_char_sweep",
     "changed,sha1_0,sha1_1,sha1_2,sha1_3,sha1_4,bytes_00_1f,bytes_20_3f,bytes_40_5f,bytes_60_7f,bytes_80_9f,bytes_a0_bf,bytes_c0_df,bytes_e0_ff",
     CheckLowerCharSweep},
    {"rtl.compare.strings",
     "abc_cased_compare,abc_cased_equal,abc_compare,abc_equal,e_acute_cased_compare,e_acute_cased_equal,e_acute_compare,e_acute_equal,a_grave_compare,"
     "a_grave_equal,signs_compare,signs_equal,y_diaeresis_question_compare,y_diaeresis_question_equal,y_diaeresis_y_compare,y_diaeresis_y_equal,"
     "shorter_compare,shorter_equal,empty_compare,empty_equal,byte_80_7f_compare,byte_80_7f_equal,abd_abc_compare,abd_abc_equal",
     CheckCompareStrings},
    {"rtl.compare.unicode_strings",
     "abc_cased_compare,abc_cased_equal,abc_compare,abc_equal,e_acute_compare,e_acute_equal,latin_extended_compare,latin_extended_equal,greek_compare,"
     "greek_equal,cyrillic_compare,cyrillic_equal,armenian_compare,armenian_equal,signs_compare,signs_equal,y_diaeresis_compare,y_diaeresis_equal,"
     "ffff_0001_cased_compare,ffff_0001_cased_equal,shorter_compare,shorter_equal,abd_abc_compare,abd_abc_equal",
     CheckCompareUnicodeStrings},
    {"rtl.format.strings",
     "s_returns,s_hash,s_text,s_more_text,hs_returns,hs_hash,hs_text,hs_more_text,ws_returns,ws_hash,ws_text,ws_more_text,ls_returns,ls_hash,ls_text,"
     "ls_more_text,capital_s_returns,capital_s_hash,capital_s_text,capital_s_more_text,characters_returns,characters_hash,characters_text,"
     "characters_more_text,counted_returns,counted_hash,counted_text,counted_more_text,counted_wide_returns,counted_wide_hash,counted_wide_text,"
     "counted_wide_more_text",
     CheckFormatStrings},
    {"rtl.format.null_strings",
     "s_returns,s_hash,s_text,s_more_text,ws_returns,ws_hash,ws_text,ws_more_text,counted_returns,counted_hash,counted_text,counted_more_text",
     CheckFormatNullStrings},
    {"rtl.format.integers",
     "d_i_u_returns,d_i_u_hash,d_i_u_text,d_i_u_more_text,x_o_returns,x_o_hash,x_o_text,x_o_more_text,i64d_returns,i64d_hash,i64d_text,i64d_more_text,"
     "i64x_i64u_returns,i64x_i64u_hash,i64x_i64u_text,i64x_i64u_more_text,lld_returns,lld_hash,lld_text,lld_more_text,id_iu_returns,id_iu_hash,id_iu_text,"
     "id_iu_more_text,widths_returns,widths_hash,widths_text,widths_more_text,alternate_returns,alternate_hash,alternate_text,alternate_more_text",
     CheckFormatIntegers},
    {"rtl.format.flags",
     "signs_returns,signs_hash,signs_text,signs_more_text,precision_returns,precision_hash,precision_text,precision_more_text,short_returns,short_hash,"
     "short_text,short_more_text,pointer_returns,pointer_hash,pointer_text,pointer_more_text,long_returns,long_hash,long_text,long_more_text,"
     "characters_returns,characters_hash,characters_text,characters_more_text,string_widths_returns,string_widths_hash,string_widths_text,"
     "string_widths_more_text,star_returns,star_hash,star_text,star_more_text",
     CheckFormatFlags},
    {"rtl.format.floats",
     "f_returns,f_hash,f_text,f_more_text,e_returns,e_hash,e_text,e_more_text,g_returns,g_hash,g_text,g_more_text,precision_returns,precision_hash,"
     "precision_text,precision_more_text",
     CheckFormatFloats},
    {"rtl.format.unknown_conversions",
     "q_returns,q_hash,q_text,q_more_text,lone_percent_returns,lone_percent_hash,lone_percent_text,lone_percent_more_text,y_returns,y_hash,y_text,"
     "y_more_text,width_only_returns,width_only_hash,width_only_text,width_only_more_text,lq_returns,lq_hash,lq_text,lq_more_text,hhd_returns,hhd_hash,"
     "hhd_text,hhd_more_text",
     CheckFormatUnknownConversions},
    {"rtl.format.truncation",
     "room_4_returns,room_4_text,room_4_more_text,room_4_last_text,room_8_returns,room_8_text,room_8_more_text,room_8_last_text,room_9_returns,"
     "room_9_text,room_9_more_text,room_9_last_text,room_1_returns,room_1_text,room_1_more_text,room_1_last_text,room_0_returns,room_0_text,"
     "room_0_more_text,room_0_last_text,number_room_4_returns,number_room_4_text,number_room_4_more_text,sprintf_returns,sprintf_text,"
     "sprintf_more_text,sprintf_last_text",
     CheckFormatTruncation},
    {"rtl.char_to_integer",
     "decimal_status,decimal_value,hex_prefix_status,hex_prefix_value,octal_prefix_status,octal_prefix_value,binary_prefix_status,binary_prefix_value,"
     "leading_zero_status,leading_zero_value,negative_status,negative_value,spaces_status,spaces_value,letters_after_status,letters_after_value,"
     "empty_status,empty_value,hex_status,hex_value,base_36_status,base_36_value,too_large_status,too_large_value,plus_status,plus_value,"
     "digit_9_base_8_status,digit_9_base_8_value,tab_status,tab_value,prefix_alone_status,prefix_alone_value",
     CheckCharToInteger},
    {"rtl.integer_to_char",
     "hex_status,hex_text,hex_more_text,binary_room_4_status,binary_room_4_text,binary_room_4_more_text,binary_room_8_status,binary_room_8_text,"
     "binary_room_8_more_text,binary_room_9_status,binary_room_9_text,binary_room_9_more_text,zero_status,zero_text,zero_more_text,base_0_status,"
     "base_0_text,base_0_more_text,base_7_status,base_7_text,base_7_more_text,largest_status,largest_text,largest_more_text,negative_room_status,"
     "negative_room_text,negative_room_more_text,no_room_status,no_room_text,no_room_more_text",
     CheckIntegerToChar},
    {"rtl.unicode_integers",
     "hex_prefix_status,hex_prefix_value,negative_hex_status,negative_hex_value,spaces_status,spaces_value,binary_prefix_status,binary_prefix_value,"
     "base_16_status,base_16_value,empty_status,empty_value,letter_status,letter_value,room_2_status,room_2_length,room_2_text,room_2_more_text,"
     "room_4_status,room_4_length,room_4_text,room_4_more_text,room_10_status,room_10_length,room_10_text,room_10_more_text,base_3_status,"
     "base_3_length,base_3_text,base_3_more_text",
     CheckUnicodeIntegers},
    {"rtl.extended_arithmetic",
     "multiply_low,multiply_high,multiply_overflow_low,multiply_overflow_high,divide_low,divide_high,divide_remainder,divide_no_remainder_low,"
     "divide_no_remainder_high,magic_divide_low,magic_divide_high,magic_divide_negative_low,magic_divide_negative_high,byte_swap_32,byte_swap_16",
     CheckExtendedArithmetic},
    {"rtl.time_fields",
     "zero_year_month,zero_day_time,zero_millisecond_weekday,leap_day_year_month,leap_day_day_time,leap_day_millisecond_weekday,last_year_month,"
     "last_day_time,last_millisecond_weekday,leap_day_ok,leap_day_time_high,february_29_2001_ok,february_29_2001_time_high,first_day_ok,"
     "first_day_time_high,year_1600_ok,year_1600_time_high,month_13_ok,month_13_time_high,day_0_ok,day_0_time_high,hour_24_ok,hour_24_time_high,"
     "minute_60_ok,minute_60_time_high,millisecond_1000_ok,millisecond_1000_time_high,year_30827_ok,year_30827_time_high,year_30828_ok,"
     "year_30828_time_high",
     CheckTimeFields},
    {"rtl.conversions.to_multibyte",
     "room_2_status,room_2_length,room_2_text,exact_status,exact_length,exact_text,no_byte_status,no_byte_length,no_byte_text,odd_source_status,"
     "odd_source_length,odd_source_text,room_0_status,room_0_length,room_0_text,upcase_status,upcase_length,upcase_text,size_status,size",
     CheckConversionsToMultiByte},
    {"rtl.conversions.to_unicode",
     "room_4_status,room_4_length,room_4_text,room_4_more_text,exact_status,exact_length,exact_text,exact_more_text,room_3_status,room_3_length,"
     "room_3_text,room_3_more_text,high_bytes_status,high_bytes_length,high_bytes_text,high_bytes_more_text,size_status,size",
     CheckConversionsToUnicode},
    {"rtl.string_conversions",
     "wide_room_2_status,wide_room_2_length,wide_room_2_fifth,wide_room_4_status,wide_room_4_length,wide_room_4_fifth,wide_room_5_status,"
     "wide_room_5_length,wide_room_5_fifth,wide_allocated_status,wide_allocated_length,wide_allocated_room,narrow_room_2_status,narrow_room_2_length,"
     "narrow_room_2_fifth,narrow_room_4_status,narrow_room_4_length,narrow_room_4_fifth,narrow_room_5_status,narrow_room_5_length,narrow_room_5_fifth,"
     "narrow_allocated_status,narrow_allocated_length,narrow_allocated_room,upcase_room_2_status,upcase_room_2_length,downcase_room_2_status,"
     "downcase_room_2_length",
     CheckStringConversions},
    {"rtl.string_append_and_copy",
     "append_exact_status,append_exact_length,append_too_long_status,append_too_long_length,append_wide_text_status,append_wide_text_length,"
     "append_wide_text_too_long_status,append_wide_text_too_long_length,append_wide_string_status,append_wide_string_length,copy_room_2_length,"
     "copy_nothing_length,upper_length,upper_text,upper_more_text,init_nothing_lengths,init_lengths,init_wide_nothing_lengths,init_wide_lengths,"
     "create_wide_ok,create_wide_lengths",
     CheckStringAppendAndCopy},
    {"rtl.memory_helpers",
     "compare_differs_at_5,compare_same,compare_nothing,compare_pattern,compare_pattern_6_bytes,compare_pattern_none,fill_pattern_10_bytes_filled,"
     "fill_text,fill_more_text,fill_last_text,move_up_text,move_up_more_text,move_down_text,move_down_more_text",
     CheckMemoryHelpers},
};

} // namespace

const CHECK_BLOCK RuntimeChecks = {CHECKS, sizeof(CHECKS) / sizeof(CHECKS[0])};

} // namespace conformance
