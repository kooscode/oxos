# Spec 06 — IRQL, interrupts, DPCs, timers, events (xboxkrnl 1.0.4627.1)

Clean-room behavioural spec. Evidence: batch_decompile `ev_9703dd24…` (HalGetInterruptVector, Ke{Initialize,Connect,Disconnect}Interrupt), `ev_cde1281d…` (DPC,
timer, event primitives), and objdump of 0x80014128–0x800145a4 and 0x80014fb8–0x80015044. Structure layouts follow nxdk `xboxkrnl.h` (CC0). They match the field
writes observed in the kernel. §5.1 (2026-12-09): REA (Ghidra 12.1.4) and objdump of 4627 (sha256
6bf7aecdbea49ed67a44214366520b56649f6b395b75ff346d7dd3d7115c407f) and 5838 (`xboxkrnl.exe` unpacked, sha256
20adec79555237362a6df1838f69a12a1f7a4b614b099b6fa49889e0e96c1dde).

## 1. IRQL model
- Levels: PASSIVE 0, APC 1, DISPATCH 2, device levels, SYNCH 0x1C, HIGH 0x1F. The current IRQL is the byte at **KPCR+0x24**.
- **Device IRQ n ↔ vector 0x30+n ↔ IRQL 26 − n** (`HalGetInterruptVector`: accepts bus levels 0–26, returns vector 0x30+level and IRQL 0x4A − vector; anything
  else → vector 0). IDE (IRQ14) is at 12, NV2A (IRQ3) at 23, USB0 (IRQ1) at 25, USB1 (IRQ9) at 17. **Correction (spec/stock/07):** the reference per-IRQL PIC
  mask table masks IRQ0 (clock) only from **IRQL 28**, IRQ8 from 26 and IRQ12 from 27. The clock interrupt runs at 0x1C.
- The reference uses the NT "lazy IRQL" PIC scheme:
  - `KfRaiseIrql` only stores the level
  - a hardware interrupt that arrives at or below the current IRQL is recorded as pending and masked
  - `KfLowerIrql` dispatches every pending software or hardware interrupt above the new level, highest first
  - the pending word is at 0x80035A1C (bit 1 = APC, bit 2 = DISPATCH); software-interrupt lookup table `{0,0,1,1,2,2,2,2}`
  - **Implementation freedom**: any scheme where no interrupt runs at or below its IRQL, and pending work runs when IRQL drops, is equivalent for titles. Ours
    masks the PIC eagerly once the IRQL reaches device levels, so it never has to replay a deferred interrupt.
- `KeRaiseIrqlToDpcLevel` / `KeRaiseIrqlToSynchLevel` store 2 / 0x1C and return the old level.
- `KeGetCurrentIrql` returns the PCR byte.

## 2. Software interrupts
- `HalRequestSoftwareInterrupt(FASTCALL KIRQL level)` (4627 0x80014128, 5838 0x80013AE4): with interrupts disabled, mark `level` pending. Only the
  APC level is then looked at: an APC request with the IRQL at PASSIVE runs the APC handler now. A DISPATCH request is only latched, at any IRQL: it
  runs when `KfLowerIrql` (or the end of an interrupt) next takes the IRQL below DISPATCH, which runs every pending level above the new one, highest first.
- `HalClearSoftwareInterrupt(FASTCALL KIRQL level)`: clear the pending bit.
- **DISPATCH handler**: raise to DISPATCH, clear the pending bit, enable interrupts, run `KiDispatchInterrupt` (drain DPCs, then switch to `Prcb.NextThread` if
  one is set), then return to the previous level.
- **APC handler**: same at APC_LEVEL → `KiDeliverApc`.

## 3. Interrupt objects (`KINTERRUPT`, 0x70 bytes)
| off | field |
|---|---|
| 0x00 | ServiceRoutine `BOOLEAN (NTAPI*)(PKINTERRUPT, PVOID)` |
| 0x04 | ServiceContext |
| 0x08 | BusInterruptLevel (= vector − 0x30) |
| 0x0C | Irql |
| 0x10 | Connected (BOOLEAN) |
| 0x11 | ShareVector |
| 0x12 | Mode (0 = LevelSensitive, 1 = Latched) |
| 0x14 | ServiceCount |
| 0x18 | DispatchCode[22] |
- `KeInitializeInterrupt(obj, routine, ctx, vector, irql, mode, shareVector)`: fills the fields, copies a 22-dword dispatch thunk into DispatchCode, patches in
  the object address and a jump to the level/latched dispatcher, and sets Connected = 0.
- `KeConnectInterrupt(obj)`: at DISPATCH. If it is not connected and the IDT vector still points at its default stub: point the IDT at `obj->DispatchCode`, call
  `HalEnableSystemInterrupt(level, mode)`, set Connected = 1, and return TRUE. Otherwise return FALSE. **Implementation freedom**: the IDT may instead keep a
  fixed stub that finds the connected object. Nothing outside the kernel runs DispatchCode.
- `KeDisconnectInterrupt(obj)`: if connected → `HalDisableSystemInterrupt(level)`, restore the default IDT stub, set Connected = 0. Returns the previous
  Connected value.
- `HalEnableSystemInterrupt(level, mode)`: maintain the **ELCR** bitmap (I/O 0x4D0/0x4D1; bit set = level-sensitive), clear the IRQ in the disabled mask, and
  write the PIC masks. `HalDisableSystemInterrupt(level)`: set the IRQ in the disabled mask and write the PIC masks.
- Hardware dispatch: raise to the object's IRQL, send EOI, call the ISR with interrupts enabled, lower.

## 4. DPCs (`KDPC`, 0x1C bytes)
`+0 CSHORT Type (=0x13)`, `+2 Inserted`, `+4 LIST_ENTRY DpcListEntry`, `+0xC DeferredRoutine`, `+0x10 DeferredContext`, `+0x14 SystemArgument1`, `+0x18
SystemArgument2`.
- `KeInitializeDpc(dpc, routine, ctx)`: Type = 0x13, Inserted = 0, routine and context set.
- `KeInsertQueueDpc(dpc, a1, a2)`: at HIGH_LEVEL. If not inserted: store the args, set Inserted, **append to `Prcb.DpcListHead` (PRCB+0x28)**. If neither
  `Prcb.DpcRoutineActive` (+0x30) nor `Prcb.DpcInterruptRequested` (+0x24) is set, set the latter and request a DISPATCH software interrupt. Returns TRUE if it
  queued the DPC.
- `KeRemoveQueueDpc(dpc)`: if inserted, unlink and clear Inserted. The reference does this **without raising IRQL**.
- Retiring: the DISPATCH handler pops DPCs in FIFO order. For each one: clear Inserted, then call `routine(dpc, ctx, a1, a2)` at DISPATCH_LEVEL with interrupts
  enabled. `DpcRoutineActive` is set while the list drains. The reference runs DPCs on the PRCB DPC stack (+0x34; 0x3000 bytes).
- `KeIsExecutingDpc()` returns `Prcb.DpcRoutineActive`, the whole 32-bit value: 0, or a non-zero stack address while DPCs run.

## 5. Timers (`KTIMER`, 0x28 bytes)
`+0 DISPATCHER_HEADER` (Type 8 = notification, 9 = synchronization; Size 10), `+0x10 DueTime (u64)`, `+0x18 TimerListEntry`, `+0x20 Dpc`, `+0x24 Period (ms)`.
- `KeInitializeTimerEx(t, type)`: Type = 8 + type, Size = 10, Inserted = 0, SignalState = 0, wait list empty, DueTime = 0, Period = 0.
- `KeSetTimerEx(t, DueTime, Period, Dpc)` (at DISPATCH; returns the previous Inserted value):
  1. if inserted, remove it; SignalState = 0; store Dpc and Period
  2. **DueTime < 0** → relative to interrupt time; **≥ 0** → absolute system time (Absolute flag set, converted to interrupt time). Only the high dword's
     sign is tested. A relative due time is **interrupt time − DueTime as a 64-bit subtraction that wraps**, and every due test (step 3, the clock
     interrupt, the expiry DPC) compares due time and interrupt time as **unsigned** 64-bit numbers (§5.1)
  3. if it is already due: satisfy the waiters (wait test), queue `Dpc` with **(SystemArgument1, SystemArgument2) = KeSystemTime (low, high)**, and if periodic
     re-insert at `Period × 10000` (100 ns) relative.
- `KeSetTimer(t, DueTime, Dpc)` = `KeSetTimerEx(t, DueTime, 0, Dpc)`.
- `KeCancelTimer(t)`: if inserted, remove it. Returns the previous Inserted value.
- **Expiry** (the timer DPC, 4627 0x8001C29B, 5838 0x8001C48A; spec 07 "Clock tick" for when it is queued): with the interrupt time read once, it
  takes from the lists between the one the clock found due and the current tick's (all 32 after 32 ticks or more) every timer due by then, in due
  order. For each (4627 0x8001C10D): remove it, SignalState = 1, satisfy waiters (increment 0); a periodic timer is re-inserted Period × 10000
  (100 ns) after the interrupt time of that moment, not after its old due time, and keeps SignalState = 1. Its Dpc is **not queued**: the timer DPC
  calls the routine itself, `routine(dpc, DeferredContext, system time low, system time high)` with the system time read once, up to 16 at a time
  after releasing the dispatcher lock, at DISPATCH_LEVEL; the KDPC's Inserted flag and the DPC queue are not touched.
- **When a timer is expired** (observed on the 4627 kernel with OXOS's conformance title, 2026-12-10): at the first clock tick after its due time,
  not at the tick that reaches it. Counted from a tick, a delay or a timed wait of 1, 2, 5 and 10 ms returns after 2, 3, 6 and 11 ticks (the same for a
  limit given as a system time), and a periodic timer of 16 ms and of 3 ms fires every 17 and every 4 ticks: its next due time is counted from the
  tick it fired at.

### 5.1 The most negative interval: a wait for ever
The relative interval **0x8000000000000000** (the most negative 64-bit value) is due 2^63 × 100 ns (about 29 227 years) after now: the wrapping subtraction
gives interrupt time + 2^63, which the unsigned due tests never reach, so the timer never fires. The waits arm the thread's own timer through the same
insertion (KeDelayExecutionThread, KeWaitForSingleObject, KeWaitForMultipleObjects, KeRemoveQueue; spec/stock/07), so a wait or a delay given this interval
waits for ever, and a kernel APC that interrupts it re-waits for interrupt time − due time (wrapping): just as long. Titles rely on it: the runtime library
linked into titles passes it for an infinite sleep, and a title whose main thread sleeps that way after starting its game thread returns to the dashboard
with an error (launch data reason 1, code 1) if the sleep ends.

| Step | 4627 | 5838 |
|---|---|---|
| KeDelayExecutionThread | 0x8001980A | 0x80019A07 |
| timer insertion (sign of the high dword) | 0x8001C4CF | 0x8001C66B |
| due time (wrapping subtraction), insertion in due order, "already due" test (unsigned) | 0x8001CCAC via 0x8001C3CF | 0x8001CE64 via 0x8001C5BB |
| clock interrupt due test (unsigned) | 0x80030EEF–0x80030EFD | 0x80031DAF–0x80031DB9 |
| expiry DPC due test (unsigned) | 0x8001C29B (0x8001C303–0x8001C310) | 0x8001C48A (0x8001C4EF–0x8001C4FC) |
| remaining interval after a kernel-APC wake | 0x80019745 | not compared |
| other callers of the insertion | KeSetTimerEx 0x8001951C, KeWaitForSingleObject 0x80019CDC, KeWaitForMultipleObjects 0x800199DB, KeRemoveQueue 0x8001A759, the periodic re-insert 0x8001C10D | not compared |

**Ours** (2026-12-09): the wait deadline (`KiTimeout`, kernel/src/core/wait.cpp) and the timer's due time (kernel/src/core/timer.cpp) wrap in unsigned 64-bit
arithmetic, and the due tests are unsigned. Before, the deadline was signed: for 0x8000000000000000 it overflowed, the remaining time came out as 0 ("already
due"), the delay returned STATUS_SUCCESS at once and such a title went back to the dashboard a second after its start.

## 6. Events (`KEVENT` = DISPATCHER_HEADER, 0x10 bytes)
- `KeInitializeEvent(e, type, state)`: Type = type (0 notification, 1 synchronization), **Size = 4**, SignalState = state, wait list empty. **Bytes 1 (Absolute)
  and 3 (Inserted) are left untouched.**
- Set/Reset/Pulse semantics follow NT (completed in milestone 2b together with waits).

## Dispatcher object type codes
EventNotification 0, EventSynchronization 1, Mutant 2, Process 3, Queue 4, Semaphore 5, Thread 6, TimerNotification 8, TimerSynchronization 9, Apc 0x12, Dpc
0x13, DeviceQueue 0x14 (nxdk/NT; Dpc and Timer confirmed in the reference).

## 7. Performance counter and stalls (0x80015314, 0x80015350, 0x80015358, 0x800153a0; milestone 6d)
- `KeQueryPerformanceFrequency` = **3,375,000** (the MCPX ACPI PM timer runs at 27 MHz / 8; not ACPI's 3.579545 MHz).
- The PM timer (I/O 0x8008) is read as **32 bits**. The SCI handler, on PM1 status bit 0 (timer bit 31 toggled), advances a 64-bit base by 2^31 (plus another
  2^31 if bit 31 already toggled again); the base's high part is written high2/low/high so readers can retry on a torn read. `KeQueryPerformanceCounter` = base
  high part : (timer bits 0–30 | base bit 31), plus 2^31 if timer bit 31 differs from the base's (a toggle not handled yet).
- `KeStallExecutionProcessor(us)`: `cpuid`, then a busy loop of us × 367 iterations (`sub eax,1; jnz`; 32-bit product). 0x8003AFF0 is a constant (0x16F, for the
  733 MHz CPU), never written: no calibration. Ours does the same. (Ours used to poll the PM timer for an exact duration; in xemu, which runs the loop much
  faster than the console, that made stalls far longer than the reference's: Halo 2's PhyInitialize with no link waited 3.5 s where the reference took a
  fraction of a second, delaying its intro.)
- Measured in xemu: 3.378 M counts per second of KeTickCount; the timer goes past 24 bits (32-bit).
