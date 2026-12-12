# Spec 13 — Runtime exports: Rtl, Interlocked, Ex locks, debugger stubs, HAL extras

Evidence: batch_decompile `ev_77d5fe3c…` (ERWLOCK and RTL_CRITICAL_SECTION routines), `ev_9587c92e…` (HalRegisterShutdownNotification,
HalIsResetOrShutdownPending, HalInitiateShutdown, HalWriteSMCScratchRegister, HalEnableSecureTrayEject, ExReadWriteRefurbInfo, KeSetEventBoostPriority,
KeSaveFloatingPointState, NtSetSystemTime, RtlRip), `ev_14f9dcdb…` (RTC read/write). Runtime functions this spec does not describe are expected to behave
as NT documents them; where the reference is known to differ (the debugger exports, the formatter, the case tables, the string conversions' statuses, the
status table) the difference is described below. **Status: implemented (milestone 5a).**

## Layouts (Xbox ABI)
- **RTL_CRITICAL_SECTION** (0x1C):
  - an inline synchronization-event header (Type 1, Size 4); LockCount (−1 free); RecursionCount; OwningThread
  - Enter: increment LockCount; if it isn't now 0, recurse when owned, else wait on the event. Leave: if RecursionCount drops to 0, clear the owner and signal
    the event when LockCount stays ≥ 0
  - TryEnter claims a free lock (−1 → 0) or recurses
- **ERWLOCK** (0x34): LockCount (−1 free), WritersWaitingCount, ReadersWaitingCount, ReadersEntryCount, WriterEvent (synchronization), ReaderSemaphore (limit
  0x7FFFFFFF).
  - Shared acquire waits only when the lock is held and (no readers inside or a writer is waiting).
  - Release by the last holder resets ReadersEntryCount. A writer leaving admits all waiting readers at once; the last reader leaving (or a writer with no
    readers waiting) hands the lock to one writer.
- **HAL_SHUTDOWN_REGISTRATION**:
  - {NotificationRoutine, Priority, ListEntry}, kept in priority order (highest first; equal priorities first-come)
  - HalReturnToFirmware (not quick reboot) removes each one and calls it before resetting
- **KFLOATING_SAVE** (0x18): flags, IRQL, …, +8 save buffer (or saved control word / MXCSR), +0x14 thread. Ours keeps an FXSAVE copy in pool and gives the
  caller a fresh FPU state (FNINIT, MXCSR 0x1F80).

## Behaviour
- **S-lists** (InterlockedFlushSList 56 at 0x80012ca4, InterlockedPopEntrySList 57 at 0x80012c60, InterlockedPushEntrySList 58 at 0x80012c84; fastcall, the
  header in ECX; evidence: REA procedure_assembly `ev_31ebd6be…` (pop), `ev_553e6d78…` (push), `ev_e123a5bf…` (flush)). The 8-byte SLIST_HEADER is {Next
  (DWORD: the first entry), Depth (WORD), Sequence (WORD)}; each function reads it (the second DWORD, then Next) and replaces all 8 bytes with one `cmpxchg8b`,
  starting over from the compare's result when another update came first. No LOCK prefix: one CPU.
  - **Push(header, entry)** (entry in EDX): entry->Next = the first entry; Depth + 1 and Sequence + 1 (one add of 0x10001 to the second DWORD). Returns the old
    first entry.
  - **Pop(header)**: NULL when the list is empty. Otherwise the new first entry is the first entry's Next, read at **0x80012c76**, and the second DWORD gets
    0xFFFF added: **Depth − 1 and Sequence + 1**. Returns the entry taken. Between the header read and that read of Next the thread can be preempted, and
    another can pop the same entry and free its memory; the read then faults, and the page-fault handler starts the pop over from its header read
    (**0x80012c64**; spec 14, "Page faults"). Callers such as the pool's lookaside lists (spec 09 §5) pop without any lock and rely on this.
  - **Flush(header)**: NULL when the list is empty, else the whole header becomes 0 (Next, Depth **and Sequence**) and the old first entry is returned.
- KeSetEventBoostPriority(event, &thread): no waiter → set the event; otherwise the first waiter gets a new quantum and is released with increment 1 (the event
  stays non-signalled). The woken thread is returned.
- ExReadWriteRefurbInfo(info, 16, write): sector 3 (offset 0x600) of `\Device\Harddisk0\partition0`: {'RBRF' 0x52465242, first-boot time, power-cycle count}. A
  missing signature reads as zeros; other lengths → INVALID_PARAMETER.
- **HAL extras:**
  - HalWriteSMCScratchRegister: SMC 0x1B
  - HalEnableSecureTrayEject: if reset-on-eject is enabled, SMC 0x19 ← 0, retried until it succeeds
  - HalIsResetOrShutdownPending: the SMC reset/shutdown state
  - HalInitiateShutdown: start the power-off sequence
- **RTC:** BCD registers 0/2/4/6/7/8/9 plus century 0x7F, read when register A shows no update in progress. Years 1900–1919 read as 2000–2019. System time is
  initialised from the RTC; NtSetSystemTime (high part 0…0x20000000) sets both.
- **Debugger exports** (a retail kernel has no kernel debugger; its debug-service stub takes only services 1, 3, 4, 7, 8 and 0xB, spec 14):
  - `DbgBreakPoint` is a breakpoint instruction and `DbgBreakPointWithStatus(status)` the same with EAX = status: STATUS_BREAKPOINT {0, ECX, EDX},
    which a frame handler may take; unhandled, bug check 0x1E.
  - `DbgPrint` formats into 512 bytes (too long: 512 characters, the last a line feed) and issues service 1 (printed on the serial port); an answer
    of STATUS_BREAKPOINT breaks with status 1 and returns 0, otherwise the answer is returned.
  - `DbgPrompt(prompt, response, max)` issues service 2 and returns its EAX; `RtlAssert` issues service 5 (in a loop: B breaks, I returns, T ends the
    thread, anything else asks again); `RtlRip` issues service 6 once. Services 2, 5 and 6 are not taken by the stub: each is a STATUS_BREAKPOINT
    exception {service, …}, bug check 0x1E unless a frame handler takes it.
  - Addresses 4627 0x80021CE8, 0x80021CEC, 0x80021CF4, 0x80021D4E, 0x800227FD, 0x8002289B; 5838 0x80021F38, 0x80021F3C, 0x80021F44, 0x80021F9E,
    0x80022A61, 0x80022AFF.
  **Ours:** without a debugger these return and the title goes on (a deliberate difference, user 2026-12-11).
- **Strings:** ANSI for STRING, UTF-16 for UNICODE_STRING. Multibyte conversions are Latin-1; characters above 0xFF become '?'.
- **RtlSprintf family** (RtlSnprintf, RtlSprintf, RtlVsnprintf, RtlVsprintf; cdecl; 4627 0x8002D8FE, 0x8002D955, 0x8002D9AD, 0x8002DA03, one engine
  0x8002DFF9): MS C runtime syntax: flags `- + space # 0`, width and precision (digits or `*`), sizes `h`, `l`, `w`, `I64`, `I32` and `I` before
  d i o u x X (`ll` is two `l`s: 32 bits), conversions d i u o x X p c C s S Z n e E f g G. `%p` is eight upper-case hex digits; `%Z` a counted string
  (`%wZ` wide), Length bytes, precision not applied; a NULL `%Z`, `%s` or `%S` prints "(null)".
  - Shorter than Count: the text, a 0, its length. Exactly Count: the text, no 0, its length. Longer: Count characters, no 0, −1, and the rest of
    the format is not read (no later `%n`). A NULL buffer: nothing written, the whole length returned, whatever Count. RtlSprintf/RtlVsprintf: no limit.
  - Observed on the 4627 kernel with OXOS's conformance title (2026-12-10): `h` makes a string or character 8-bit whatever the conversion's letter
    (`%hs`, `%hS`, `%hc`), `w` and `l` make it wide, `%S` and `%C` alone are wide; a second `h` (`%hhd`) is still a short; `I` alone (`%Id`, `%Iu`) is
    an int; `ll` is read as `l` (`%lld` prints the low 32 bits and the next conversion gets the high ones); `%#x` of 0 prints `0`; `%f`, `%e` and
    `%g` print nothing and take their 8 bytes of arguments; a letter that is no conversion prints itself and takes nothing. `RtlSnprintf` into room
    for exactly the text returns its length and writes no 0 after it; into less it returns -1 with the room filled.
- **8-bit case** (observed the same way, every byte): `RtlUpperChar` changes 57 bytes: a-z, and 0xE0-0xFE but 0xF7, to the byte 0x20 below, and 0xFF
  to `?` (its capital, U+0178, is in no byte); `RtlLowerChar` changes 56: A-Z, and 0xC0-0xDE but 0xD7, to the byte 0x20 above. `RtlCompareString`
  and `RtlEqualString` ignoring case, and `RtlUpperString`, fold the same way (0xE9 equals 0xC9; 0xFF equals `?`), comparing bytes as unsigned.
  `RtlUpcaseUnicodeToMultiByteN` turns U+00FF into `?`.
- **Unicode case** (`RtlUpcaseUnicodeChar` 0x8002206B, `RtlDowncaseUnicodeChar` 0x800220B6, and the same tables read by the Unicode string calls,
  RtlUpcaseUnicodeToMultiByteN, RtlUpperChar and RtlLowerChar): one UTF-16 unit to one, a three-level table (high byte, bits 4–7, a 16-bit
  difference per low nibble; 0x80010F28, 0x80011028 / 0x800110F8, 0x800111C8). 636 units have an upper case and 673 a lower case: Latin-1, Latin
  Extended-A/B, IPA (to upper only), Greek, Cyrillic, Armenian, Georgian (to lower only), Latin Extended Additional, Greek Extended, Roman numerals,
  circled and fullwidth letters. U+00FF → U+0178, U+03C2 → U+03A3; U+00DF, U+00B5, U+0131, U+0130, U+017F, U+01C5 unchanged. 5838: the same tables.
- **String conversions into the caller's buffer** (observed the same way, "abcd"): `RtlAnsiStringToUnicodeString` needs room for the text and its
  terminator; without it the status is STATUS_BUFFER_OVERFLOW and Length is still set to the whole text's (8, into room for 4 and for 8 bytes).
  `RtlUnicodeStringToAnsiString` into too little room cuts the text to one character less than the room (Length 1 in room 2, 3 in room 4) and returns
  STATUS_BUFFER_OVERFLOW. `RtlUpcaseUnicodeString` and `RtlDowncaseUnicodeString` into too little room are STATUS_BUFFER_OVERFLOW with Length 0.
- **RtlNtStatusToDosError(status)** (4627 0x80023653; 5838 0x800238b3, same code and byte-identical tables). Checks in this order:
  1. customer bit (0x20000000) set → return the status unchanged;
  2. high word 0x8007 (HRESULT_FROM_WIN32 warning form) → return the low word. Only 0x8007xxxx: 0xC007xxxx is not special (it goes through the table and ends at
     step 5);
  3. top nibble 0xD (error with the facility-NT bit 0x10000000) → clear bits 0x30000000, so it is looked up as 0xC…;
  4. table lookup (below); a hit returns the table value;
  5. a miss: high word 0xC001 → the low word; otherwise ERROR_MR_MID_NOT_FOUND (317, 0x13D).
  - Table: a run table of 8-byte entries {first status (DWORD), run length (WORD), entry size in words (WORD: 1 = WORD values, 2 = DWORD values)} (4627
    0x80011F88, 5838 0x80011F80), sorted ascending, 101 runs (613 statuses) and a sentinel run starting at 0xFFFFFFFF; the scan is bounded at 0x67 entries. The
    values are one array of 16-bit words (4627 0x80011988, 5838 0x80011980; 764 words), the runs' values stored back to back. The lookup walks runs while the
    status is not below the next run's first status, adding each skipped run's length × entry size to the word offset; at the first run whose successor starts
    above the status it hits if status − first < run length (word offset += entry size × that difference) and misses otherwise. DWORD entries exist (runs at
    0x80000001, 0xC000000D, 0xC000002A, 0xC0000039, 0xC000022A); 0x80000001 maps to itself.
  - Key results: STATUS_SUCCESS → 0; STATUS_PENDING 0x103 → ERROR_IO_PENDING 997; STATUS_TIMEOUT 0x102 → 317 (not in the table); other small success codes such
    as 1, 0x101, 0x104 → 317; 0x105 → 234; 0x10C → 1022; 0x80000005 → 234; 0x80000006 → 18; 0x8007001F → 31; 0xC007001F → 317; 0xC0010005 → 5; 0xD0000034 → 2
    (as 0xC0000034); STATUS_END_OF_FILE → 38; STATUS_INVALID_PARAMETER → 87; STATUS_INSUFFICIENT_RESOURCES → 1450; STATUS_INVALID_DEVICE_REQUEST → 1;
    STATUS_DISK_FULL → 112; STATUS_FILE_CLOSED → 6; STATUS_VOLUME_DISMOUNTED → 21; STATUS_FILE_CORRUPT_ERROR → 1392; STATUS_CANCELLED → 995.
