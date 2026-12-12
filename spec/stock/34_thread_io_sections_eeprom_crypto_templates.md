# Spec 34 — Thread termination with outstanding I/O, the section-load lock, saving EEPROM settings, the crypto vector update, directory search templates and FATX names (xboxkrnl 1.0.4627.1; 5838 compared)

Clean-room behavioural spec. Sources: Ghidra 12.1.4 analysis (REA) and disassembly (objdump) of the shipped binaries below. Addresses are 4627 unless marked.
No code is reproduced: every statement describes what the kernel does (order, conditions, constants, offsets, statuses), not how it is written. Names marked
(inferred) are not symbols in the binary; exported names come from the export table. **Status: OXOS follows §1 to §5 since 2026-12-11
(kernel/src/io/io_requests.cpp, kernel/src/titles/title_loader.cpp, kernel/src/hardware/chipset/eeprom.cpp, kernel/src/crypto/public_key.cpp,
kernel/src/filesystems/name_pattern.cpp), with the differences specs 05, 11 and 12 give under "Ours". Static analysis: nothing here was run on a console or an
emulator, except the directory-template answers of §5.5, observed on a console (tests/conformance_title, `io.directory.patterns`).**

| Binary | Version | sha256 | Role |
|---|---|---|---|
| `xboxkrnl-4627.exe` | 1.0.4627.1 | 6bf7aecdbea49ed67a44214366520b56649f6b395b75ff346d7dd3d7115c407f | primary, every address below |
| `5838-unpacked/xboxkrnl.exe` | 1.0.5838.1 | 20adec79555237362a6df1838f69a12a1f7a4b614b099b6fa49889e0e96c1dde | compared (§6), the file specs 06, 23, 25 and 33 cite |

REA evidence records (4627): `ev_d4379087…` (PsTerminateSystemThread), `ev_f1e46cba…` (request-list step, timer and mutant rundown, APC flush,
KeTerminateThread), `ev_484aaa08…` (disassociation), `ev_58c460c9…` (IoMarkIrpMustComplete, IoQueueThreadIrp, IofCompleteRequest, KeSetPriorityThread),
`ev_b8f7a471…` (request drop, completion APC, HalIsResetOrShutdownPending, final SMC write), `ev_ab10e8a6…` (references to the must-complete count),
`ev_5d05a391…` (KeInsertQueueApc, KeInitializeApc), `ev_d199084e…` (XeLoadSection, XeUnloadSection and their helpers), `ev_21f4806e…` (critical-section
entry and exit, halt routine, HalReturnToFirmware), `ev_5555f966…` (ExSaveNonVolatileSetting, ExQueryNonVolatileSetting), `ev_32a08898…` (EEPROM read,
write, lookup, checksum helpers), `ev_54f41502…` (whole-EEPROM read, HalReadSMBusValue, HalWriteSMBusValue, transaction start), `ev_8b30d17a…` (FATX
directory control and find-next), `ev_e503ea94…` (FATX create), `ev_891a0750…` (XDVDFS directory control and find-next), `ev_7ae55836…`
(NtQueryDirectoryFile).

**What was searched** (4627):
- Code read in full: 0x80021B78–0x80021C8F (PsTerminateSystemThread), 0x8001598C–0x800159F4, 0x80018015–0x8001807D, 0x80013E8F, 0x800193A7, 0x80019045,
  0x80019081, 0x8001A172, 0x800192CB, 0x80021B34–0x80021B77 (reaper), 0x8001601A, 0x80016070, 0x8001647E–0x80016666 (IofCompleteRequest), 0x80017CA1,
  0x80017E40, 0x8001A1B5, 0x80014820–0x80014888 and 0x800147DB (SMC shutdown continuation), 0x8002456E–0x800245F5 and 0x80024BD8 (hard-disk start routine),
  0x8002E8F6–0x8002EBB9 (section open, read, commit, protect, unload, load, XeLoadSection, XeUnloadSection), 0x8002F0A6–0x8002F15C (the image loader's
  preload loop), 0x80023100–0x800231CF (critical-section entry and exit), 0x80013459–0x80013926 (EEPROM helpers, query, save), 0x8001460C–0x800147A7 and
  0x80014BB6–0x80014CA5 (SMBus transactions, completion, retry), 0x8002F84C–0x8002F9FA (XcUpdateCrypto and the 16 export stubs), 0x80030CE4–0x80030E31
  (template validator, search-context creation, matcher), 0x80016BDC (NtQueryDirectoryFile), 0x800285F2–0x800289D9 (FATX find-next and directory control),
  0x8002A37A–0x8002A8EF (FATX create), 0x8002A8F0–0x8002A94D (FATX name test), 0x80028E0A–0x80028EC6 (FATX rename, name part), 0x8002AF32–0x8002B24E (XDVDFS
  find-next and directory control), 0x8002C524–0x8002C582 and 0x8002C91F–0x8002CAC7 (UDF identifier conversion, find-next, start of directory control).
- Whole-image searches (every instruction of .text and INIT, by operand): references to the must-complete count 0x80036834 (three: 0x8001484D, 0x8001602D,
  0x800164C0); calls of IoMarkIrpMustComplete (one: 0x80024584); calls of the request-list step (one: 0x80021BCB), of the disassociation (one: 0x800159DA),
  of the request drop (one: 0x8001664B); byte accesses at offset 0x1B of a register-held structure (the IRP's Cancel byte: one reader, 0x800165D1; every
  other hit is a stack-frame byte or another structure) and stores of 1 at offset 0x13 through a list link (one: 0x800159A5); references to the section
  lock 0x80036240 (two: 0x8002EB16, 0x8002EB80) and to the EEPROM lock 0x80035900 (five, all inside the query and save routines); calls of the template
  context creation (three), the matcher (three), the validator (one) and the FATX name test (three); data words holding the addresses of the directory
  control routines (the three driver objects of §5.1).

Structure offsets used below are those of spec 07 (KTHREAD, ETHREAD) and spec 11 (IRP, IO_STACK_LOCATION, FILE_OBJECT, DRIVER_OBJECT); each was re-checked
against the field accesses in the routines read here.

---

## 1. Thread termination and the thread's outstanding I/O requests

### 1.1 Fields
| Object | Offset | Field | Use here |
|---|---|---|---|
| KTHREAD | 0x10 | MutantListHead | owned mutants, abandoned in step 6 |
| KTHREAD | 0x32 | Priority | raised to 16 when below |
| KTHREAD | 0x34 / 0x3C | ApcState list heads, kernel mode / user mode | flushed in steps 13 and 14 |
| KTHREAD | 0x49 | KernelApcPending | set when the critical region is left with kernel APCs queued |
| KTHREAD | 0x4B | ApcQueueable | cleared in step 10; KeInsertQueueApc refuses a thread with 0 here |
| KTHREAD | 0x68 | KernelApcDisable | −1 / +1 around steps 10–11 |
| KTHREAD | 0x75 | SuspendCount | forced to 0 in step 11 |
| KTHREAD | 0x77 | HasTerminated | set first |
| ETHREAD | 0x118 / 0x120 | ExitTime / ExitStatus | step 7 |
| ETHREAD | 0x124 | list head of the thread's timers that carry an APC while the thread lives; the reaper-list link once it has terminated | steps 5 and 15 |
| ETHREAD | 0x12C | UniqueThread (the thread's own handle) | notify routines, closed in step 8 |
| ETHREAD | 0x134 | IrpList (requests this thread started that are not finished) | step 4 |
| IRP | 0x08 | ThreadListEntry | link in IrpList |
| IRP | 0x18 / 0x19 | StackCount / CurrentLocation | CurrentLocation = StackCount + 2 once IofCompleteRequest has walked every stack location |
| IRP | 0x1B | Cancel | set to 1 by step 4; read only by IofCompleteRequest |
| IRP | 0x50 | Tail.Thread | cleared by the disassociation (§1.4) |
| IRP | 0x5C | Tail.CurrentStackLocation | IoMarkIrpMustComplete (§1.7) |
| IRP | 0x60 | Tail.OriginalFileObject | passed to the completion APC or the drop |
| IO_STACK_LOCATION | 0x03 | Control: 0x01 pending returned, **0x02 must complete**, 0x20 / 0x40 / 0x80 invoke completion routine on cancel / success / error | §1.7 |

An Xbox IRP has no cancel routine and no cancel IRQL field, and nothing in the kernel image calls a driver to cancel a request: the Cancel byte is only a
mark that the completion path tests (§1.5).

### 1.2 `PsTerminateSystemThread(ExitStatus)` (export 258, 0x80021B78): the order of steps
The routine acts on the current thread. IRQL is the level at which the step runs.
| # | Address | Step | IRQL |
|---|---|---|---|
| 1 | 0x80021B83 | HasTerminated ← 1 | caller's |
| 2 | 0x80021B87 | IRQL lowered to PASSIVE_LEVEL (0), whatever it was | → 0 |
| 3a | 0x80021B8E–0x80021BBA | Only when UniqueThread ≠ 0 **and** the notify-routine count (0x8003ACC0) ≠ 0: each of the 8 slots at 0x8003ACA0 that is not null is called with (thread, UniqueThread, FALSE), in slot order | 0 |
| 3b | 0x80021BBC–0x80021BC5 | Priority < 16 → `KeSetPriorityThread(thread, 16)` (export 148; it also refills the quantum and clears the decrement fields) | 0 |
| 4 | 0x80021BCB | **Request-list step** (§1.3): mark every request on IrpList cancelled, then wait until IrpList is empty | 2, then 0 / 1 |
| 5 | 0x80021BD0 | Timer rundown (0x80013E8F, §1.6): timers this thread set with an APC are cancelled and released | 0 / 2 |
| 6 | 0x80021BD5 | Mutant rundown (0x800193A7, §1.6): every mutant the thread owns is released as abandoned | 2 |
| 7 | 0x80021BDA–0x80021BEB | ExitStatus ← the argument; ExitTime ← `KeQuerySystemTime` | 0 |
| 8 | 0x80021BF0–0x80021C00 | UniqueThread ≠ 0 → `NtClose(UniqueThread)`, then UniqueThread ← 0 | 0 |
| 9 | 0x80021C06 | Critical region entered: KernelApcDisable − 1 | 0 |
| 10 | 0x80021C0F | ApcQueueable ← 0 (0x80019045, under the dispatcher lock): no APC can be queued to the thread from here on | 2 |
| 11 | 0x80021C15 | Forced resume (0x80019081): SuspendCount ≠ 0 → SuspendCount ← 0, the suspend semaphore's count + 1 and its waiters tested | 2 |
| 12 | 0x80021C1A–0x80021C37 | Critical region left: KernelApcDisable + 1; when it reaches 0 and the kernel-mode APC list is not empty → KernelApcPending ← 1 and an APC_LEVEL software interrupt is requested, which delivers the queued kernel APCs at once (the thread is at PASSIVE_LEVEL) | 0 |
| 13 | 0x80021C3C–0x80021C65 | User-mode APC queue flushed (0x8001A172 with mode 1): the whole list is detached, each APC's Inserted byte cleared; then for each APC in order: RundownRoutine (KAPC + 0x14) not null → it is called with the APC; null → the APC is freed with `ExFreePool` | 2, then 0 |
| 14 | 0x80021C67–0x80021C82 | Kernel-mode APC queue flushed (same routine, mode 0). **Any APC still there → `KeBugCheckEx(0x20, address of the first APC's list link, KernelApcDisable, current IRQL, 0)`** | 2, then 0 |
| 15 | 0x80021C87 | `KeTerminateThread` (0x800192CB, spec 07): never returns | 2 |

Bug-check conditions on this path: only step 14 (code 0x20, a kernel APC pending during exit). Owned mutants do not bug-check: step 6 abandons them.
A thread that never had a handle (UniqueThread = 0, the creation failure path of spec 07) gets no notify calls and no `NtClose`.

### 1.3 The request-list step (0x8001598C; inferred name: cancel thread I/O), argument = the thread
1. Raise to DISPATCH_LEVEL (the level before is remembered; from `PsTerminateSystemThread` it is PASSIVE_LEVEL).
2. Walk IrpList from the head and set **Cancel ← 1** in every request on it (0x800159A5). No driver routine is called, no request is completed, nothing is
   removed from the list.
3. Prepare a relative interval of **−1 000 000 × 100 ns = 100 ms** and a pass counter of 0.
4. While IrpList is not empty (the test is made at the raised level: DISPATCH_LEVEL the first time, APC_LEVEL afterwards):
   1. lower the IRQL to the remembered level (PASSIVE_LEVEL);
   2. `KeDelayExecutionThread(KernelMode, not alertable, 100 ms)`. During this wait the thread runs the special kernel APCs queued to it, which is how
      requests leave the list: the completion APC (§1.5) unlinks its request;
   3. when the counter's value **before** this pass was above 3000 (0xBB8), call the disassociation (§1.4); the counter is incremented on every pass. The first
      3001 passes (counter 0–3000, about 300 s) only wait; from the 3002nd pass on, one disassociation attempt is made per pass;
   4. raise to APC_LEVEL (the level before, PASSIVE_LEVEL, stays the remembered level).
5. Lower the IRQL to the remembered level and return.

There is no upper limit on the number of passes: the step ends only when the list is empty.

### 1.4 Disassociation (0x80018015; inferred name: disassociate thread request), acts on the current thread
1. Raise to APC_LEVEL. IrpList empty → lower and return.
2. Raise to DISPATCH_LEVEL and take the **first** request on the list (requests are inserted at the head: `IoQueueThreadIrp`, export 77, 0x80016070, links at
   the head at APC_LEVEL).
3. CurrentLocation = StackCount + 2 (every driver has finished with it; its completion APC is queued or about to be) → leave it alone.
4. Otherwise: Tail.Thread ← NULL, the request is unlinked from IrpList and its ThreadListEntry is made to point at itself. The request itself stays with
   whichever driver holds it.
5. Lower to APC_LEVEL, then to the level at entry.

One request per call, only ever the head: a head request in the state of step 3 blocks the ones behind it until its APC has run.

### 1.5 What completion does with such a request (`IofCompleteRequest`, export 87, 0x8001647E)
After the stack walk (spec 11 §3), for a request that is neither a close nor paging I/O and that is not left to its caller by DEFER_IO_COMPLETION:
| Cancel | Tail.Thread | Outcome | Address |
|---|---|---|---|
| 0 | (not tested) | the completion APC (0x80017E40, special kernel APC, no rundown routine) is initialised for Tail.Thread and queued with the file object and the priority boost; the result of the queuing is not looked at | 0x800165D1–0x800165FC |
| 1 | not null | the same, done at DISPATCH_LEVEL (raised for the test and the queuing, so it cannot interleave with §1.4 step 4) | 0x80016601–0x8001663F |
| 1 | NULL | **the request is dropped** (0x80017CA1): the caller's event reference is released when there is an event, a file object and the request is not a synchronous-API one; the file object reference is released unless it is a create; the IRP is freed. Nothing is written to the caller's status block, no event is set, no APC is queued, no completion port gets it | 0x80016644–0x8001664B |

The completion APC runs in the thread that started the request and unlinks the request from IrpList on both of its paths (spec 11 §3) before it frees or
re-uses the IRP; that is the only place a request leaves the list apart from §1.4.

### 1.6 Answers
| Question | Answer |
|---|---|
| Does termination wait for the list to empty? | Yes: a polling loop, `KeDelayExecutionThread` of 100 ms, kernel mode, not alertable, at PASSIVE_LEVEL; the list is tested at DISPATCH_LEVEL (first test) or APC_LEVEL. |
| Any limit? | None on the wait. After 3001 passes (about 5 minutes) each further pass gives up on one request (§1.4). |
| Is anything cancelled? | Every listed request gets Cancel = 1, once, before the wait. No cancel routine exists; no driver in the kernel image reads the byte. A request therefore completes when its driver completes it, as if nothing had been asked. |
| Are requests abandoned? | Only by §1.4: after about 5 minutes, one per 100 ms, head first, and only requests the drivers have not completed yet. |
| Can a request complete after the thread has gone? | A listed request: only after §1.4 gave up on it; it is then dropped at completion (§1.5, last row): its issuer's status block and event are never touched. A request that was never on the list (spec 11 §3: one built with `IoBuildAsynchronousFsdRequest` and left to default completion) is not waited for: its completion finds Cancel = 0 and queues the APC to the recorded thread; `KeInsertQueueApc` (export 118, 0x8001A1B5) queues nothing when the thread's ApcQueueable is 0 (step 10), so that request is never finished or freed. Nothing guards the thread pointer in that case. |

Timer rundown (0x80013E8F): for each timer on the list at ETHREAD + 0x124 (timers the thread set with an APC routine through `NtSetTimerEx`, which links
them there at 0x8001401B): the timer object is referenced; at DISPATCH_LEVEL, when it is still associated with an APC and that APC's thread is this thread,
it is unlinked, its association flag cleared, `KeCancelTimer` called, its DPC removed from the DPC queue (`KeRemoveQueueDpc`) and its APC removed from the
APC queue; then the association's reference and the rundown's own reference are released.
Mutant rundown (0x800193A7), at DISPATCH_LEVEL: each mutant on MutantListHead is unlinked, OwnerThread ← NULL, SignalState ← 1, Abandoned ← 1, and its waiters
are tested (the next owner's wait returns STATUS_ABANDONED, spec 07).
`KeTerminateThread` and the reaper are as spec 07 has them; the reaper DPC (0x80021B34, DPC object 0x8003AC80, list head 0x8003619C) unlinks each terminated
thread through ETHREAD + 0x124, frees its stack with `MmDeleteKernelStack(StackBase, StackLimit)`, clears StackBase and releases one reference.

### 1.7 `IoMarkIrpMustComplete(Irp)` (export 359, 0x8001601A)
| Item | Behaviour |
|---|---|
| What it does | Looks at the Control byte of the request's **current** stack location. Bit 0x02 clear → set it and add 1 to the must-complete count. Bit already set → nothing. No IRQL change, no lock, no return value. |
| Where the count lives | one 32-bit counter at **0x80036834** (`.data`), for the whole system. |
| Where it is decremented | `IofCompleteRequest`, 0x800164BB–0x800164D1: for every stack location the completion walks (from the current one upwards), bit 0x02 set → count − 1. When that brings the count to 0 and `HalIsResetOrShutdownPending` (export 358, 0x80014E29: the pending SMC command byte 0x80036820 is not 0) is true, the SMC continuation 0x800147DB is called from there. |
| Who waits for it | The SMC reset / power-off sequence (spec 12 §4 "Shutdown sequence", 0x80014867). After its first write (SMC 0x0B ← 1) completes, its callback (0x80014846) writes port 0x80D3 ← 5 and tests the count: **0 → continue now; not 0 → stop there**, keeping the SMBus for itself (the completion DPC returns without releasing the SMBus lock or serving other SMBus callers). The sequence resumes from `IofCompleteRequest` when the last marked request completes. It is a deferred continuation, not a thread wait, and it has no time limit. |
| The continuation (0x800147DB) | Only when no SMBus callback is outstanding: for the two power-off commands (SMC 0x0D ← 1, SMC 0x02 ← 0x80) the hard disk is flushed and put in standby (ATA commands 0xE7, then 0xE0, 0x800245F6) and 125 ticks (ms) are spun; then the final SMC write is started. |
| Who marks requests | One caller in the kernel image: the hard-disk driver's start routine (0x8002456E; the DriverStartIo of the driver object at 0x80012348, device `\Device\Harddisk0`), for every request it starts (read, write, flush, device control). Before marking it asks `HalIsResetOrShutdownPending`: true → the request is not started but completed with **STATUS_REQUEST_ABORTED (0xC0000240)** (0x80024BD8). The CD-ROM driver and the file systems do not mark. |
| Net effect | A reset or power-off asked for through the SMC is held until every disk request already started has completed, and no new disk request starts once it is pending. Any other caller of the export gets the same treatment for the requests it marks. |

### 1.8 What the other specs said before this study
The specs named here were corrected on 2026-12-11; the table keeps what they said, for the record.
| File, section | What it says | What the reference does |
|---|---|---|
| spec 07 "Termination" step 2 | notify routines called | only when UniqueThread ≠ 0 and the count at 0x8003ACC0 ≠ 0 (§1.2 step 3a). |
| spec 07 "Termination" step 3 | "Cancel the thread's IRPs; misc rundown." | **Wrong / missing:** nothing is cancelled in the NT sense. Cancel is set in each listed request, then the thread waits in 100 ms sleeps until the list is empty, giving up on one request per pass after 3001 passes (§1.3, §1.4). "Misc rundown" is two steps in this order: timer rundown, then mutant rundown (owned mutants abandoned). Both come before the exit status and time. |
| spec 07 "Termination" step 5 | "Disable APCs; run the mutant/APC rundown, flushing kernel APCs." | **Wrong order and content:** inside a critical region: ApcQueueable ← 0, forced resume; leaving the region delivers pending kernel APCs; then the **user-mode** queue is flushed with rundown routines (or freed). The mutant rundown is not here (step 6 of §1.2). |
| spec 07 "Termination" step 6 | "Owned mutants remaining → KeBugCheckEx(0x20, …)" | **Wrong:** the bug check 0x20 is for kernel-mode APCs still queued after the flush; its parameters are (APC list link, KernelApcDisable, IRQL, 0). Owned mutants never bug-check. |
| spec 07 layouts | "ReaperListEntry 0x124" | the same two pointers are the head of the thread's APC-timer list while it lives. |
| spec 11 §3, last bullet | "`IoMarkIrpMustComplete` is accepted (no-op — there is no cancellation of thread IRPs on the Xbox)" | **Wrong twice:** the export sets stack-location Control bit 0x02 and counts (§1.7), and the SMC shutdown sequence depends on the count; and thread termination does mark and wait for the thread's requests (§1.3). |
| spec 11 §3 `IofCompleteRequest` | bug check 0x44 when CurrentLocation > StackCount + 1 | also when the IRP's Type is not 6; parameters (IRP, 0x330, 0, 0). Missing: the must-complete decrement per stack location (§1.7) and the Cancel / Thread test with the drop (§1.5). |
| spec 12 §4 "Shutdown sequence" | 0x0B ← 1; port 0x80D3 ← 5; disk flush; final write | missing: between the port write and the disk flush the sequence waits for the must-complete count to be 0, holding the SMBus (§1.7). |

---

## 2. `XeLoadSection` (export 327, 0x8002EB0F) and `XeUnloadSection` (export 328, 0x8002EB7E)

### 2.1 Section header fields used (0x38 bytes, in the title's XBE header memory)
| Offset | Field | Use |
|---|---|---|
| 0x00 | Flags | bit 0 writable, 0x10 head page read-only, 0x20 tail page read-only |
| 0x04 / 0x08 | VirtualAddress / VirtualSize | the range committed, protected, decommitted |
| 0x0C / 0x10 | PointerToRawData / SizeOfRawData | file offset and length read |
| 0x18 | SectionReferenceCount (32-bit) | the load count |
| 0x1C / 0x20 | pointers to the head / tail shared-page counters (16-bit each, in the header) | pages shared with a neighbouring section |
| 0x24 | 20-byte digest | compared after the read |

### 2.2 The lock
| Item | Value |
|---|---|
| Kind | a kernel critical section (RTL_CRITICAL_SECTION, 0x1C bytes: a synchronization event header at +0, LockCount +0x10 with −1 = free, RecursionCount +0x14, OwningThread +0x18) |
| Where | **0x80036240**, in `.data`, statically initialised (event type 1 size 4, not signalled, empty wait list, LockCount −1, RecursionCount 0, no owner); no initialisation call exists |
| Taken with | `RtlEnterCriticalSectionAndRegion` (export 278, 0x80023100): KernelApcDisable − 1 first (normal kernel APCs, so suspension, are held off while it is owned), then LockCount + 1; free → owner = current thread, recursion 1; owned by the caller → recursion + 1; owned by another thread → `KeWaitForSingleObject` on the event, kernel mode, not alertable, **no timeout**, then ownership |
| Released with | `RtlLeaveCriticalSectionAndRegion` (export 295, 0x80023170): recursion − 1; at 0 the owner is cleared, LockCount − 1, a waiter is woken through the event when there is one, and KernelApcDisable + 1 (pending kernel APCs then delivered) |
| IRQL | not changed by either routine. The body waits (the lock itself, synchronous file I/O), so callers must be below DISPATCH_LEVEL; nothing checks it |
| Who takes it | only `XeLoadSection` (0x8002EB16) and `XeUnloadSection` (0x8002EB80). **The image loader does not** (§2.6) |
| What it covers | the whole body of both exports: the count test and change, the file open, the commit, the read, the zero fill, the digest, the protection change, the shared-page counters, the decommit and the file close. One lock for all sections of the title: two loads of different sections are serialised too |

### 2.3 `XeLoadSection(Section)`
1. Status ← STATUS_SUCCESS; take the lock.
2. SectionReferenceCount ≠ 0 → count + 1; go to 6. (No upper limit is tested; the count is 32 bits.)
3. Count = 0, the first load: open the title's image file (§2.5 open). Failure → status ← the open's status; go to 6. Nothing was committed.
4. Load the section from the file with "return failures" **off** (§2.5 load). Its outcomes: success (the count is now 1); the commit's failure status; or no
   return at all (§2.5).
5. On success, when the section is not writable (Flags bit 0 clear): apply the read-only protection (§2.5 protect).
6. Close the file handle when one was opened; release the lock; return the status.

### 2.4 `XeUnloadSection(Section)`
1. Take the lock.
2. SectionReferenceCount = 0 → status **STATUS_INVALID_PARAMETER (0xC000000D)**; nothing else.
3. Otherwise count − 1; when it reaches 0 → unload (§2.5 unload); status STATUS_SUCCESS.
4. Release the lock; return the status.

Sections loaded by the image loader start with a count of 1, so one `XeUnloadSection` frees them.

### 2.5 The helpers
| Helper | Address | Behaviour |
|---|---|---|
| open | 0x8002E8F6 | `NtOpenFile` of the name in `XeImageFileName` (export 326): desired access GENERIC_READ (0x80000000), no root directory, case-insensitive (attribute 0x40), share FILE_SHARE_READ (1), options 0x60 (synchronous non-alertable, not a directory). Returns that status |
| commit | 0x8002E96C | `NtAllocateVirtualMemory` on {VirtualAddress, VirtualSize}: MEM_COMMIT (0x1000), PAGE_EXECUTE_READWRITE (0x40). Failure → that status, the counters untouched. Success → head counter + 1 and tail counter + 1 (16-bit, no limit tested) |
| read | 0x8002E92B | `NtReadFile` of SizeOfRawData bytes at file offset PointerToRawData (high part 0) to VirtualAddress, no event, no APC. Failure → that status. Success with a byte count other than SizeOfRawData → **0xC0000102** (STATUS_FILE_CORRUPT_ERROR) |
| load | 0x8002EA65 (file handle, section, return-failures flag) | 1. commit; failure → return its status. 2. read. 3. on success: zero VirtualSize − SizeOfRawData bytes after the data; compute the digest (0x8002F4A4, spec 05 §7) and compare its 20 bytes with the header's; equal → SectionReferenceCount ← 1, return STATUS_SUCCESS; different → status **0xC0000190**. 4. on a read failure or a digest mismatch: **unload** (below), then: flag on → return the status; flag off → §2.5.1 |
| protect | 0x8002E9AD | range = [VirtualAddress, VirtualAddress + VirtualSize); without the tail flag (0x20) the end is rounded down to a page; without the head flag (0x10) the start becomes the next page boundary above VirtualAddress (VirtualAddress + 0x1000 rounded down: the page that holds the section's first byte is always left out, also when the section starts on a boundary). End > start → `NtProtectVirtualMemory` to PAGE_EXECUTE_READ (0x20); its status is ignored |
| unload | 0x8002EA00 | head counter − 1, tail counter − 1. End = VirtualAddress + VirtualSize, rounded down to a page when the tail counter is still not 0; start = VirtualAddress, moved to the next page boundary (as in protect) when the head counter is still not 0. End > start → `NtFreeVirtualMemory` of the range with MEM_DECOMMIT (0x4000); its status is ignored. SectionReferenceCount is not written here |

#### 2.5.1 A failed read or digest at run time (flag off: only `XeLoadSection`)
After the unload, the certificate's title ID (the dword 8 bytes into the certificate that the header field at 0x10118 points to) decides (0x8002EAE3):
| Title ID | Outcome |
|---|---|
| 0xFFFE0000 (the dashboard) | `HalReturnToFirmware(4)`: the fatal-error restart of spec 12 §2. It does not return |
| any other | the processor is halted for good with interrupts off (0x800151ED, the routine bug checks end in). The console freezes; no status is returned |

So `XeLoadSection` can only ever return: STATUS_SUCCESS, the status of the file open, or the status of the commit.

### 2.6 Failure table
| Failure | From | Status returned | Pages | Count |
|---|---|---|---|---|
| image file cannot be opened | `XeLoadSection` | `NtOpenFile`'s status | none committed | stays 0 |
| commit fails | both | `NtAllocateVirtualMemory`'s status | whatever the failed call left; nothing is undone | stays 0, counters unchanged |
| read fails or is short | image loader | `NtReadFile`'s status, or 0xC0000102 | both shared counters − 1; the range is decommitted, except a first or last page another loaded section still counts | stays 0 |
| digest differs | image loader | 0xC0000190 | as above | stays 0 |
| read fails, is short, or digest differs | `XeLoadSection` | never returns (§2.5.1) | decommitted as above before the halt or restart | stays 0 |
| unload of a section whose count is 0 | `XeUnloadSection` | 0xC000000D | untouched | stays 0 |

**The initial image load** (the preload loop of the image loader, 0x8002F0C0–0x8002F0F2, and its read-only pass 0x8002F133–0x8002F15B): calls the same load
helper for every section with the preload flag, with "return failures" **on**, on the file handle the loader already holds, and then the same protect helper
for every preloaded section that is not writable. It does **not** take the lock 0x80036240: it runs in the launching thread before the title has any thread.
A failure status ends the load of the image (spec 05 §4 "On error").

### 2.7 What the other specs said before this study
The specs named here were corrected on 2026-12-11; the table keeps what they said, for the record.
| File, section | What it says | What the reference does |
|---|---|---|
| spec 05 §7 "Section load" | "a mismatch → 0xC0000190 and the section is unloaded … On a boot-time mismatch, retail titles reboot to the firmware." | **The two cases are the other way round.** At image load the status (0xC0000190, a read status or 0xC0000102) goes back to the loader and the launch fails with it. At run time (`XeLoadSection`) the call never returns: the dashboard restarts through `HalReturnToFirmware(4)`, every other title halts the processor. |
| spec 05 §7 | (no lock mentioned) | both exports run under the critical section 0x80036240 inside a critical region; the image loader takes no lock. |
| spec 05 §7 "Section load" | "read the raw data" | a short read is 0xC0000102; a commit failure returns without touching the counters; only the first load opens the image file, by name, and closes it again. |
| spec 05 §7 "Section unload" | "decrement both counters, and decommit…" | missing: `XeUnloadSection` on a count of 0 returns STATUS_INVALID_PARAMETER and changes nothing; the count has no upper limit. |
| spec 05 §7 "After preload" | partial head / tail pages excluded unless the flags are set | the head exclusion is a whole page even when the section starts on a page boundary (§2.5 protect); the same rule moves the start in unload. |

---

## 3. `ExSaveNonVolatileSetting` (export 29, 0x80013750) and `ExQueryNonVolatileSetting` (export 24, 0x800135C3)

### 3.1 State
| Item | Where | Notes |
|---|---|---|
| EEPROM lock | critical section at **0x80035900** (`.data`, statically initialised like §2.2), taken with `RtlEnterCriticalSectionAndRegion`, released with `RtlLeaveCriticalSectionAndRegion` | referenced only by these two exports. Covers the read into the shadow, the comparison and every SMBus write of one save |
| Shadow valid flag | 32-bit at 0x8003AEE0 (first word of the STICKY section) | 0 = the shadow must be read from the chip first. Set after a successful whole read; cleared only by a failed write (§3.2) |
| Shadow | 256 bytes at 0x8003AEE8 (STICKY section) | flag and shadow are outside `.data`, which is the only section a quick reboot copies afresh (spec 23 §2.9): inferred, they carry over quick reboots |
| Setting tables | user: 20 entries at 0x80010930; factory: 5 entries at 0x80010918 | each entry 4 bytes: {type, index, size in bytes, offset inside its section}; looked up by index (0x800135A0) |
| Sections | factory: EEPROM offset 0x30, 0x30 bytes; user: offset 0x60, 0x60 bytes | the first dword of each is its checksum (§3.2) |

### 3.2 The helpers
| Helper | Address | Behaviour |
|---|---|---|
| whole read | 0x80013483 | 128 word reads, offsets 0, 2, … 0xFE: `HalReadSMBusValue(0xA9, offset, word, …)`, each stored into the shadow as it arrives. The first failing read ends it with that status (the words already stored stay). All 128 words equal to 0xFFFF → **STATUS_INVALID_DEVICE_STATE (0xC0000184)** |
| read | 0x800134D6 (offset, size, buffer, check) | flag 0 → whole read; failure → return its status (the buffer untouched, the flag stays 0); success → flag ← 1. Then copy size bytes of the shadow from offset to the buffer. With check on: the checksum of the copy must be 0xFFFFFFFF, else **STATUS_DEVICE_DATA_ERROR (0xC000009C)** (the buffer is already filled, the flag stays 1) |
| write | 0x80013537 (offset, size, data) | flag ≠ 0 → the data is first copied into the shadow. Then, word by word in rising order, `HalWriteSMBusValue(0xA8, offset, word, value)`. The first failing write ends it with that status and **clears the flag** (the shadow now holds data the chip may not have; the next read fetches the chip again). No retry here |
| checksum | 0x80013459 | 32-bit sum of the dwords with the carries added back in (end-around carry), over size ÷ 4 dwords |

SMBus transactions (`HalReadSMBusValue` export 45, 0x80014645; `HalWriteSMBusValue` export 50, 0x80014723): inside a critical region the caller waits for
the SMBus lock (a synchronization event at 0x80035988, initially signalled; no timeout), starts the cycle and waits, without timeout, for its own completion
event. The completion DPC (0x80014BFA) retries a cycle whose status has bit 0x02 or 0x04: the retry budget is set to **20** at each transaction start
(0x80036824), and each retry is issued 2 ms later by a timer (0x800359D0) and takes one from the budget: **up to 21 attempts** per word. Otherwise status
bit 0x10 → success; bit 0x20 → STATUS_IO_TIMEOUT (0xC00000B5); anything else, including a 0x02 / 0x04 status with the budget used up →
STATUS_IO_DEVICE_ERROR (0xC0000185).

### 3.3 `ExSaveNonVolatileSetting(ValueIndex, Type, Value, ValueLength)`: the flow
The Type argument is never read.
| # | Condition | Action / status |
|---|---|---|
| 1 | index = 0xFFFF and length ≠ 0x100 | **STATUS_INVALID_PARAMETER (0xC000000D)**, before the lock |
| 2 | index = 0xFFFF | take the lock; the caller's 256 bytes are the new image; range = offset 0, 0x100 bytes; read the range **without** checksum check. Read succeeded → step 9. Read failed → step 10 |
| 3 | index ≥ 0x100 (and not 0xFFFF): the factory settings 0x100–0x1FF, 0x104, 0xFFFE, anything else | **STATUS_OBJECT_NAME_NOT_FOUND (0xC0000034)**: only user settings and the whole image can be saved |
| 4 | index < 0x100 not in the user table | STATUS_OBJECT_NAME_NOT_FOUND |
| 5 | length > the setting's size | STATUS_INVALID_PARAMETER. A shorter length is accepted |
| 6 | otherwise | take the lock; range = the user section (offset 0x60, 0x60 bytes); read it **with** checksum check |
| 7a | read succeeded | new section ← a copy of the old one |
| 7b | read failed (the chip could not be read, the chip read as all 0xFFFF, or the section's checksum is wrong) | **new section ← 0x60 zero bytes**; remember that there is no old content. (A branch that would return the read's status for a range other than the user section exists at 0x8001383C but cannot be reached, since step 3 rejects those.) |
| 8 | | the setting's field (its size, at its offset) is zeroed, then the first `length` bytes of the value are copied into it; the section's first dword ← 0, then ← the bitwise complement of the section's checksum. With old content → step 9, without → step 10 |
| 9 | old content known | for each 16-bit word of the range, in rising order: old ≠ new → write that word (§3.2 write, 2 bytes). The first failing write ends the loop. Status = the last write's status, STATUS_SUCCESS when no word differed |
| 10 | no old content | write the whole range (§3.2 write: 0x30 words for the user section, 0x80 words for the whole image). Status = that write's status |
| 11 | | release the lock; return the status |

### 3.4 What a save does when the EEPROM cannot be read first
| Situation | Is the write made? | Contents written | Status returned |
|---|---|---|---|
| user setting, shadow not valid and the SMBus read fails | **yes**, all 0x30 words of the user section | zeros everywhere except the one setting being saved, with a correct checksum: every other user setting is lost | the write's status (success when the chip now answers; the read's failure is not reported) |
| user setting, chip reads as all 0xFFFF (0xC0000184) | yes, the same | the same | the write's status |
| user setting, section checksum wrong (0xC000009C) | yes, the same; the shadow (valid) is updated with the new section first | the same: the readable old contents are **not** kept | the write's status |
| whole image (0xFFFF), read fails | yes, all 0x80 words | the caller's 256 bytes | the write's status |
| any, a word write fails | the words before it are on the chip, the rest are not | — | that write's status (0xC0000185 or 0xC00000B5); the shadow is marked not valid |

The lock held throughout is the EEPROM critical section (with its critical region); each word transfer additionally takes and releases the SMBus lock.
No retry is made at this level; the only retries are the HAL's 20 per transaction.

### 3.5 `ExQueryNonVolatileSetting(ValueIndex, Type, Value, ValueLength, ResultLength)`
| Index | Behaviour |
|---|---|
| 0x104 | ResultLength (when given) ← 4. Length < 4 → STATUS_BUFFER_TOO_SMALL (0xC0000023). Else Type ← 4, value ← the game-region dword kept at 0x8003B158; STATUS_SUCCESS. The EEPROM is not touched and the lock not taken |
| 0xFFFF / 0xFFFE | size = 0x100 / 0x30. ResultLength (when given) ← size. Length < size → STATUS_BUFFER_TOO_SMALL. Else Type ← 3; under the lock, read offset 0 of that size straight into the caller's buffer, **no checksum check**; return the read's status |
| < 0x100 | user table, user section |
| 0x100–0x1FF | factory table (index − 0x100), factory section |
| anything else, or not in its table | STATUS_OBJECT_NAME_NOT_FOUND (0xC0000034) |
For a table setting: under the lock, read the section **with** checksum check into a local buffer; release the lock. A failed read → return its status; Type,
Value and ResultLength are not written. Otherwise: length < the setting's size → STATUS_BUFFER_TOO_SMALL (ResultLength **not** written in this case); else
Type ← the entry's type, ResultLength (when given) ← the setting's size, the caller's whole buffer (all `ValueLength` bytes) is zeroed and the setting copied
to its start; STATUS_SUCCESS.

When the EEPROM is unreadable a query therefore returns:
| Cause | Status | Caller's buffers |
|---|---|---|
| shadow not valid, an SMBus word read fails | STATUS_IO_DEVICE_ERROR (0xC0000185) or STATUS_IO_TIMEOUT (0xC00000B5) | untouched (for 0xFFFF / 0xFFFE: Type and ResultLength already written, the data not) |
| chip reads as all 0xFFFF | STATUS_INVALID_DEVICE_STATE (0xC0000184); the shadow stays not valid, so every later call reads the 128 words again | the same |
| section checksum wrong (table settings only) | STATUS_DEVICE_DATA_ERROR (0xC000009C) | untouched |
| whole-image queries with a wrong checksum | STATUS_SUCCESS, the bytes as stored | filled |

### 3.6 What the other specs said before this study
The specs named here were corrected on 2026-12-11; the table keeps what they said, for the record.
| File, section | What it says | What the reference does |
|---|---|---|
| spec 12 §3 | "Read once into a 256-byte shadow (byte reads)." | 128 **word** reads at address 0xA9; "once" holds until a write fails, which marks the shadow not valid; an all-0xFFFF image is STATUS_INVALID_DEVICE_STATE and is never accepted as valid. |
| spec 12 §3 | "Writes go word by word for the changed words, and update the shadow." | only when the read before succeeded; otherwise the whole range is written. The shadow is updated before the chip, and only while it is valid. |
| spec 12 §3 ExSave | "a corrupt section is rebuilt from zeros" | true, and the same happens when the chip could not be read at all (§3.4): the save still writes, and reports only the write's status. |
| spec 12 §3 ExSave | "0xFFFF writes all 256 bytes" | only the changed words when the image could be read; the length must be exactly 0x100. Missing: indexes ≥ 0x100 cannot be saved (STATUS_OBJECT_NAME_NOT_FOUND); Type is ignored; a shorter value zero-fills the rest of the field. |
| spec 12 §3 ExQuery | statuses listed | missing: for table settings the size test comes after the read, ResultLength is not written with STATUS_BUFFER_TOO_SMALL, and the caller's whole buffer is zeroed before the copy; 0xFFFF / 0xFFFE are not checksum-checked. |
| spec 12 §1 | "retry after 2 ms, up to 20 attempts" | up to 20 **retries** (21 attempts); a status of 0x02 / 0x04 with the budget used up ends as STATUS_IO_DEVICE_ERROR. |

---

## 4. `XcUpdateCrypto(NewVector, OutVector)` (export 351, 0x8002F84C)

| Item | Behaviour |
|---|---|
| The live vector | 16 function pointers at 0x80036270–0x800362AC (`.data`). The 16 exports 335–350 each call through one slot (stubs 0x8002F937–0x8002F9F5), slot n = export 335 + n: SHAInit, SHAUpdate, SHAFinal, RC4Key, RC4Crypt, HMAC, PKEncPublic, PKDecPrivate, PKGetKeyLen, VerifyPKCS1Signature, ModExp, DESKeyParity, KeyTable, BlockCrypt, BlockCryptCBC, CryptService |
| The default table | 16 function pointers at **0x80012818–0x80012857**, in `.text` (read-only, never written): the kernel's own 16 routines, in the same slot order. Its contents equal the live vector's initial image, entry for entry |
| First argument | a 16-entry table in the same slot order. It is read without a null test. For n = 0 … 15 in rising order: entry n not null → live slot n ← entry n; null → slot n keeps its current value |
| Second argument | tested for null after the 16 slots have been handled (0x8002F923). Not null → the **default table** (0x80012818), 16 dwords (64 bytes) in slot order 0 … 15, is copied to it. Null → nothing is copied |
| Which table goes out | always the fixed default one: never the live vector, neither as it was before the update nor as it is after it. A caller that chains to what it replaced therefore always chains to the kernel's own routines, also when another caller had hooked the slot earlier |
| When | after the replacement; since the source is the constant table the order makes no difference to the result (but the two arguments may be the same buffer: the caller's entries are consumed first, then overwritten with the defaults) |
| Null first argument | not handled: the routine reads the 16 entries from address 0. What the resulting fault does was not studied |
| Return value | none (the register it leaves is the last entry read) |
| Lifetime | the live vector is in `.data`, which a quick reboot copies afresh from the image (spec 23 §2.9), so every title starts with the defaults |

What spec 15 said before this study (corrected 2026-12-11): **spec 15 "Crypto vector"** says "The reference copies a 64-byte table out to romHash; ours
returns zeros." The second argument is not a hash: it receives the 16 default function pointers (the kernel's own implementations), which a caller needs in
order to call the originals from its replacements. Returning zeros gives such a caller 16 null pointers. Spec 15's evidence line also names 0x80036270 "the
default vector": that is the live vector; the constant default table is 0x80012818.

---

## 5. Directory search templates and FATX names

### 5.1 Where the template goes
| Stage | Address | Behaviour |
|---|---|---|
| `NtQueryDirectoryFile` (export 207) | 0x80016BDC | does not look at the template: the caller's pointer to the counted 8-bit string goes unchanged into the request (stack-location parameters: length +4, template +8, information class +0xC; the flags byte gets 0x01 for RestartScan) |
| FATX directory control | 0x800287BD (driver object 0x80012470) | serialised by the volume's own lock (taken 0x80027BBE, released 0x80027BEE) |
| XDVDFS (game disc) directory control | 0x8002B061 (driver object 0x800124F0) | serialised by a critical section at 0x800361EC |
| UDF directory control | 0x8002C9BE (driver object 0x800125E0) | serialised by a critical section at 0x80036208 |
| search-context creation, shared | 0x80030D33 | called by all three on the **first** query of a file object |
| template validator, shared | 0x80030CE4 | called only by the context creation |
| matcher, shared | 0x80030DBA | called by each file system's find-next routine (0x800285F2, 0x8002AF32, 0x8002C91F) |

All three directory-control routines have the same shape, in this order:
1. not a directory → STATUS_INVALID_PARAMETER (0xC000000D). (FATX also: volume dismounted → 0xC000026E, tested before this; directory delete-pending →
   0xC0000056, tested after it.)
2. information class 1 (FileDirectoryInformation, 0x40-byte header) or 0xC (FileNamesInformation, 0xC-byte header); any other → STATUS_INVALID_INFO_CLASS
   (0xC0000003).
3. stack-location flag 0x04 (index specified) → STATUS_NOT_IMPLEMENTED (0xC0000002).
4. the file object's FsContext2 is null → create the search context from the template (§5.2); failure → that status. Store it in FsContext2; this is the
   "first query". **FsContext2 not null → the template argument of this call is ignored**: a handle keeps the template of its first query for its lifetime,
   also across RestartScan.
5. flag 0x01 (restart scan) → the context's position ← 0.
6. find the next entry at or after the position that the template accepts. None → **STATUS_NO_SUCH_FILE (0xC000000F) on the first query,
   STATUS_NO_MORE_FILES (0x80000006) on later ones.**
7. one entry is returned per call: header zeroed and filled, name length stored in the dword before the name, the name copied as far as the buffer (rounded
   down to 4 bytes) allows: a cut name → STATUS_BUFFER_OVERFLOW (0x80000005); the position moves past the entry.

### 5.2 Search-context creation (0x80030D33): (e) null and empty templates
| Template argument | Result |
|---|---|
| null pointer, or Length 0, or Length 1 with the single character `*` | **match-all**: a context whose template string is empty (Length 0, no buffer). The three are the same |
| anything else | a context holding the validated, upper-cased copy (§5.3) |
The context is one pool block (tag `IoDe`) of 12 + Length bytes: position (dword, 0), template string {Length, MaximumLength, Buffer → the bytes that follow}.
No memory → STATUS_INSUFFICIENT_RESOURCES (0xC000009A). Validation failure → the block is freed and **STATUS_INVALID_PARAMETER (0xC000000D)** is returned.
Find-next treats a template string without a buffer as "every entry matches" and does not call the matcher for it; `*.*` is **not** special-cased, it goes
through the matcher like any other template.

### 5.3 Validation and case folding of the template (0x80030CE4): (a), (d)
The template is copied byte by byte, in order:
| Rule | Detail |
|---|---|
| after a `*` | the next byte **must be `.`**; any other byte (another `*` included) → the template is refused |
| a `*` as the last byte | accepted |
| so | every `*` is either the last character or is followed by `.`. `a*c`, `*a*`, `*x`, `**` are refused; `*`, `a*`, `*.`, `*.*`, `*.t*`, `*.*.*` are accepted |
| case | bytes 0x61–0x7A (`a`–`z`) are stored as 0x41–0x5A. Every other byte, 0x80–0xFF included, is stored unchanged. No table is used |
| `?` | stored as is; no placement rule |
| other characters | no character is refused: `<`, `>`, `"`, `\`, control bytes are ordinary literals here |
| length | no limit other than the 16-bit Length |
The refusal is the STATUS_INVALID_PARAMETER of §5.2; it happens in the file system's directory-control routine on the first query, after steps 1–3 of §5.1.

### 5.4 The matcher (0x80030DBA): (b), (c), (d)
Arguments: the stored template and one entry name. A name of Length 0 never matches. Template bytes are taken left to right against a position in the name:
| Template byte | Behaviour |
|---|---|
| `*` as the last template byte | **match**, whatever is left of the name (nothing included) |
| `*` followed by `.` | both template bytes are consumed together. Name bytes are consumed from the current position **up to and including the first `.`** found; when the rest of the name has no `.`, all of it is consumed. Matching then goes on with the template byte after the `.`. This step never fails |
| `?` | consumes exactly one name byte, **any byte, `.` included**. No name byte left → no match |
| any other byte | consumes one name byte, which must equal it after folding the name byte `a`–`z` (0x61–0x7A) to upper case; other name bytes (0x80–0xFF included) are compared as they are. No name byte left, or different → no match |
| end of template | match only when the whole name has been consumed |
Consequences:
- `*.` is "up to the first dot", not the last: `*.txt` matches `alpha.txt` but not `a.b.txt` (after the first dot `b.txt` is left); `*.*.*` consumes two
  dots at most.
- A name without a dot is swallowed whole by `*.`: `*.` matches every dot-less name (and a name whose only dot is its last character); `*.*` and `*.*.*`
  match every name; `*.x` matches no dot-less name.
- `?` does not match the end of a name: `????` matches only names of exactly 4 bytes; a run of `?` crosses dots (`?????????` matches `alpha.txt`).
- A literal trailing dot must be in the name: `beta.` does not match `beta`.
- Comparison is case-insensitive for ASCII letters only, by the rule above on both sides; there is no folding table and no code-page awareness.

### 5.5 The console's answers against these rules
Directory: `alpha.txt`, `beta`, `a.b.c`, `gamma.dat`, `sub`, `x`, `delta.t` (stock 4627, FATX). Every observation follows from §5.2–§5.4:
| Template | Observed | Rule |
|---|---|---|
| `*` | all seven | match-all context (§5.2) |
| `*.*`, `*.*.*` | all seven | `*.` swallows to the first dot or the whole name; the final `*` matches the rest |
| `*.` | `beta`, `sub`, `x` | names with a dot leave bytes after it; the template has ended |
| `*.txt` / `*.t` | `alpha.txt` / `delta.t` | the rest after the first dot must equal `TXT` / `T` exactly |
| `*.t*` | `alpha.txt`, `delta.t` | first byte after the first dot is `t`, then the final `*` |
| `a*` | `alpha.txt`, `a.b.c` | literal `A`, then the final `*` |
| `?` / `????` / `?.?.?` | `x` / `beta` / `a.b.c` | one byte each; lengths must agree |
| `beta.` | none, STATUS_NO_SUCH_FILE | the literal dot finds no name byte |
| `a*c`, `*a*`, `*x` | STATUS_INVALID_PARAMETER | a `*` followed by something other than `.` (§5.3) |
| `<.txt`, `s>b` | none, STATUS_NO_SUCH_FILE | `<` and `>` are literals; no name holds them |

### 5.6 (f) The same matcher for the three file systems; what differs
The context creation, validator and matcher are one set of routines for FATX, XDVDFS and UDF. What each file system does around them:
| File system | Find-next | Entries skipped before the matcher | Name given to the matcher |
|---|---|---|---|
| FATX | 0x800285F2 | name length above the cap (min(42, 249 − the directory's path length); a cap below 1 ends the listing at once), which also hides deleted entries (length byte 0xE5); attribute byte with any of 0x08, 0x40, 0x80; **a name that fails the FATX name test of §5.7** | the entry's stored bytes |
| XDVDFS | 0x8002AF32 | none (walks the directory's entries in on-disc order, sector by sector; an entry that overruns its sector → STATUS_DISK_CORRUPT_ERROR 0xC0000032) | the entry's stored bytes |
| UDF | 0x8002C91F | file identifiers of length 0 (the parent entry) | the identifier converted by 0x8002C524: only identifiers whose first byte (compression ID) is 8 are accepted, the bytes after it become the name; any other identifier **fails the query** with STATUS_INVALID_PARAMETER rather than being skipped |
End of directory: the find-next routines return STATUS_END_OF_FILE (0xC0000011) internally (FATX: a first name byte of 0x00 or 0xFF), which step 6 of §5.1
turns into the two statuses.

### 5.7 (g) The FATX name rule (0x8002A8F0; inferred name: is valid FATX name)
The test, on one path component (a counted 8-bit string):
| # | Rule |
|---|---|
| 1 | Length 0 → not valid. Length above **42** (0x2A) → not valid |
| 2 | first byte `.`: a Length of 1 (`.`) → not valid; a Length of 2 with a second `.` (`..`) → not valid. Other names that start with dots are fine |
| 3 | every byte is looked up in a bitmap; a set bit → not valid. All bytes clear → valid |
The bitmap: 4 dwords at **0x800124B4** (`.text`), 128 bits, one per character 0x00–0x7F, **bit set = refused**. A byte is taken as a **signed** value c: the
dword index is c ÷ 32 rounded down, the bit number is the byte's low 5 bits.
- 0x00–0x7F: index 0–3, inside the bitmap. Refused are all control characters 0x00–0x1F and thirteen others: `"` `*` `+` `,` `/` `:` `;` `<` `=` `>` `?` `\`
  `|`. Accepted: space, 0x7F and every other printable ASCII character (83 of the 128; lower-case letters as they are: the name is not folded for the test).
- **0x80–0xFF: the signed value is negative, so the index is −4 … −1 and the test reads the four dwords in front of the bitmap** (0x800124A4–0x800124B0).
  Those are not part of it: they are the last four dispatch slots of the FATX driver object that happens to precede the bitmap (slots 10–13: device control
  0x80028AD0, internal device control and shutdown, both `IoInvalidDeviceRequest` (export 74, 0x80016667), and cleanup 0x800282F3). A byte is refused when
  bit (byte & 31) of its slot's address is 1: 0x80–0x9F use the first of the four, 0xA0–0xBF the second, 0xC0–0xDF the third, 0xE0–0xFF the fourth. The
  accepted set is an accident of where three routines were linked: **88** of the 128 (24, 21, 21, 22 per range of 32), which with the 82 one-byte names
  accepted in 0x01–0x7F (83 minus `.`) gives the 170 observed. It is a property of this build, not a rule (§6).
Where the test is applied, and the status:
| Caller | When | Failure |
|---|---|---|
| FATX create, 0x8002A5E6 | every path component that has to be looked up on disk, for opens and creates alike (components that match an already-open directory are not tested again) | **STATUS_OBJECT_NAME_INVALID (0xC0000033)**; an open of an illegal name is therefore "invalid", not "not found" |
| FATX rename, 0x80028E87 | the last component of the new name (after one trailing `\` is dropped) | STATUS_OBJECT_NAME_INVALID; an empty new name → STATUS_INVALID_PARAMETER |
| FATX find-next, 0x8002871B | every stored entry | the entry is not listed (§5.6) |
Length limits around it, all → STATUS_OBJECT_NAME_INVALID: an absolute name (it must start with `\`) longer than **250** (0xFA) bytes; a relative name (it
must not start with `\`) for which the directory's path length + 1 + the name's length exceeds 250; in rename, target directory path length + name length + 1
above 250. One trailing `\` is dropped before the walk; an empty component (a doubled `\`) is refused except in the case spec 04b already describes.

### 5.8 What the other specs said before this study
The specs named here were corrected on 2026-12-11; the table keeps what they said, for the record.
| File, section | What it says | What the reference does |
|---|---|---|
| spec 04b §1 "Names" | "1–42 characters from 0x20–0x7E; none of `"*/:<>?\|`" | **Incomplete / wrong:** `+` `,` `;` `=` are refused too; 0x7F is accepted; bytes 0x80–0xFF are neither all refused nor all accepted (88 accepted in 4627, by the out-of-range read of §5.7). |
| spec 04b §2 "Directory query" | "mask with `*` and `?` (default `*`)" | missing: a `*` must be last or followed by `.` (else STATUS_INVALID_PARAMETER on the first query); `*.` runs to the first dot or the end of the name; `?` is exactly one byte, dots included; the first query's template is kept for the handle; one entry per call; entries with illegal names, over-long names or attribute bits 0x08 / 0x40 / 0x80 are not listed. |
| spec 04d "wildcards" | (one word) | the same shared routines; identifiers that are not 8-bit compressed fail the query. |
| spec 11 §5 `NtQueryDirectoryFile` | "(h, event, apc, ctx, iosb, buf, len, class, mask, restart)" | the I/O manager passes the mask pointer through untouched; all validation is the file system's. |

---

## 6. Version 5838 compared
The 5838 binary of the table at the top was compared routine by routine (instruction streams with addresses masked, then by reading where they differed).
| Subject | 4627 | 5838 | Result |
|---|---|---|---|
| PsTerminateSystemThread | 0x80021B78 | 0x80021DC0 | identical |
| request-list step / disassociation | 0x8001598C / 0x80018015 | 0x80015B1C / 0x80018194 | identical (100 ms, 3000) |
| IoMarkIrpMustComplete, count | 0x8001601A, 0x80036834 | 0x800161AA, 0x80037838 | identical; one caller (0x800247F3), same three references |
| IofCompleteRequest | 0x8001647E | 0x8001660E | compiled differently (register use); the must-complete step and the Cancel / Thread / drop logic are the same |
| XeLoadSection / XeUnloadSection, lock | 0x8002EB0F / 0x8002EB7E, 0x80036240 | 0x8002EFAE / 0x8002F01D, 0x80036E30 | identical behaviour (one instruction fewer in unload); helpers open, read, commit, protect, unload, load identical |
| ExSave / ExQuery, lock, flag, shadow | 0x80013750 / 0x800135C3, 0x80035900, 0x8003AEE0, 0x8003AEE8 | 0x800142BC / 0x80014132, 0x8003694C, 0x8003BEE0, 0x8003BEE8 | same flow, statuses and tables' layout (tables at 0x80010970 / 0x80010958); compiled slightly differently |
| XcUpdateCrypto | 0x8002F84C | 0x8002FCF6 | identical |
| template validator / context / matcher | 0x80030CE4 / 0x80030D33 / 0x80030DBA | 0x80031BA0 / 0x80031BEF / 0x80031C76 | identical; three callers each |
| NtQueryDirectoryFile | 0x80016BDC | 0x80016D64 | identical |
| FATX name test | 0x8002A8F0, bitmap 0x800124B4 | 0x8002AD8F, bitmap 0x800124AC | same test and the same 128-bit bitmap contents. **The bytes 0x80–0xFF differ:** the four dwords in front of the bitmap hold other addresses in this build, so 82 of the 128 are accepted (19, 20, 20, 23), a different set from 4627's 88 |
Not compared in 5838: the file systems' directory-control and find-next routines, the FATX create and rename paths, the SMC shutdown continuation, the timer
and mutant rundowns.

## 7. What stays unknown
- Nothing here was observed running. In particular the 5-minute disassociation path, the drop of a disassociated request and the held-back SMC shutdown are
  read from the code only.
- Whether any code outside the kernel image (a title's own drivers, the XDK libraries) reads an IRP's Cancel byte.
- What a null first argument to `XcUpdateCrypto` leads to (the fault at address 0 was not followed).
- How the lookup of a path component among already-open FATX directories (0x80026FC4) compares names; the name comparisons of the XDVDFS and UDF create
  paths (only their directory queries were read).
- Why the hard-disk start routine's refusal path completes "the channel's current request" (0x8003AD40) rather than its argument: the channel start-up code
  that sets that variable (reached through the pointer at 0x8003AD30) was not read.
- The MCPX names of SMBus status bits 0x02 and 0x04 (spec 12 calls them collision / protocol); only their handling was read.
- `HalReturnToFirmware(4)` and the halt routine were taken from spec 12 and from their own short bodies; the restart itself was not re-studied.
