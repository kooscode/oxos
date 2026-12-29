# Spec 14 — Structured exception handling

Behaviour follows the documented x86 NT SEH model, which titles' compiler runtimes (`_except_handler3`, C++ `__CxxFrameHandler`) depend on. Xbox layouts:
CONTEXT (0x238) = ContextFlags, FLOATING_SAVE_AREA (0x204, FXSAVE format + Cr0NpxState), Edi, Esi, Ebx, Edx, Ecx, Eax, Ebp, Eip, SegCs, EFlags, Esp, SegSs;
EXCEPTION_RECORD (0x50). **Status: implemented (milestone 5b).**

## Trap translation
| Vector | Code |
|---|---|
| 0 | STATUS_INTEGER_DIVIDE_BY_ZERO 0xC0000094, or STATUS_INTEGER_OVERFLOW 0xC0000095 when the divisor is not 0 (below); no parameters |
| 1 | STATUS_SINGLE_STEP 0x80000004 |
| 3 | STATUS_BREAKPOINT 0x80000003, parameters {0, ECX, EDX}; address = the int3, and the context's Eip is moved back to it |
| 4 | STATUS_INTEGER_OVERFLOW 0xC0000095, no parameters; address = the INTO, the context's Eip stays after it |
| 5 | STATUS_ARRAY_BOUNDS_EXCEEDED 0xC000008C |
| 6 | STATUS_ILLEGAL_INSTRUCTION 0xC000001D |
| 11, 12, 13 | STATUS_ACCESS_VIOLATION, parameters {0, the CPU's error code (its low 16 bits)} |
| 14 | STATUS_ACCESS_VIOLATION, parameters {write ? 1 : 0, CR2} |
| 16 | x87 (below) |
| 17 | no exception: bug check 0x7F (UNEXPECTED_KERNEL_MODE_TRAP), parameters {0x11, 0, 0, 0} |
| 19 | SIMD: STATUS_FLOAT_MULTIPLE_TRAPS 0xC00002B5 or STATUS_FLOAT_MULTIPLE_FAULTS 0xC00002B4 (below), parameters {0} |
| 0x2D | debug service (0x8001B424): STATUS_BREAKPOINT at the int3 that follows `int 2Dh`, parameters {EAX (service), ECX, EDX} |

- **Vector 0** (4627 0x8001CAA0, 5838 0x8001CC58): the faulting instruction is decoded (segment, LOCK and REP prefixes skipped, an operand-size prefix
  noted, an address-size prefix ends the decode); for an F6/F7 divide its divisor operand is read: not 0 → integer overflow, else (or not decodable,
  or the read faults) divide by zero.
- **Vector 16:** raised in the thread that owns the FPU; when another thread owns it, its saved state is marked (TS in Cr0NpxState) and it gets the
  error at its next FPU use. The first unmasked status bit in this order decides: invalid with stack fault → STATUS_FLOAT_STACK_CHECK 0xC0000092
  {0, the FPU data pointer}; invalid → STATUS_FLOAT_INVALID_OPERATION 0xC0000090; divide by zero → 0xC000008E; denormal → 0xC0000090 as well; overflow
  → 0xC0000091; underflow → 0xC0000093; inexact → 0xC000008F (these {0}); none → bug check 0x12. Address = the FPU's last instruction pointer.
- **Vector 19:** invalid, divide by zero or denormal → MULTIPLE_TRAPS; overflow, underflow or inexact → MULTIPLE_FAULTS; address = the trap's Eip.
  Another thread owning the FPU, or no unmasked flag → bug check 0x12 {0xD, …}.

**Debug services** (`mov eax, service; int 2Dh; int 3`, the way titles' DbgPrint / OutputDebugString reach the kernel). With no kernel debugger the breakpoint
goes first to 0x80018B06, which takes it when parameter 0 is 1, 3, 4, 7, 8 or 0xB: a print (1, and 0xB) hands parameter 1, a counted STRING, to the
serial-output routine 0x80018AC0 and sets the context's Eax to 0; in every taken case Eip is moved past the int3 and execution continues. Any other service, and
a plain int3 (vector 3, parameter 0 = 0), is dispatched as an ordinary exception: unhandled, it ends in bug check 0x1E. Handlers run with interrupts enabled if
the faulting code had them enabled. NMI and double fault are task gates (halt). An exception that no handler takes → **bug check 0x1E**
(KMODE_EXCEPTION_NOT_HANDLED: code, address, parameters).

## Page faults (vector 14)
The handler (entry code at 0x8001b728–0x8001b7fc; evidence: REA read_bytes `ev_e70cc07f…`, `ev_466be909…` and a disassembly of those bytes) builds the trap
frame, reads CR2 and enables interrupts. Then:
1. The faulting code had interrupts off (EFlags.IF clear, trap frame +0x44): unless the flag at 0x8003ab20 is set, bug check **0xA** (IRQL_NOT_LESS_OR_EQUAL:
   CR2, 0xFF, write, EIP).
2. `MmAccessFault(write, CR2, trap frame)` (4627 0x8001f58c, 5838 0x8001F7CB). It never returns success (no page is brought in on demand); its results:
   0xC0000005 or 0x80000001 (a guard page, made present: spec 09 §6) → the exception of the table above with {write, CR2}; 0xD0000006 (IRQL at or
   above DISPATCH_LEVEL) → bug check 0x0A; spec 30 §11.2–11.3.
3. On failure, when the faulting EIP (trap frame +0x3C) is **0x80012c76**, the S-list pop's read of the first entry's Next (spec 13, "S-lists"): EIP becomes
   **0x80012c64**, the pop's read of the header, and the trap returns. The pop then starts over with the header as it is now; the entry whose memory went away
   was already taken by another pop, which changed the header.

## Dispatch
- **Walk the registration chain at FS:[0]:** {Next, Handler}, ending at 0xFFFFFFFF. Each handler is called cdecl as (record, frame, context,
  &dispatcherContext), **under a guard frame** (0x80022934): for the call, the dispatcher links a registration {Next = FS:[0], guard handler 0x8002297E, the
  frame being handled} on top of the chain, and unlinks the top registration afterwards (FS:[0] ← FS:[0]→Next).
  - The **exception guard** answers ContinueSearch to an unwind (flags & 6) and NestedException to an exception, with dispatcherContext = the guarded frame: an
    exception raised inside a handler finds it.
  - ContinueExecution resumes with the (possibly edited) context. A noncontinuable record → STATUS_NONCONTINUABLE_EXCEPTION.
  - ContinueSearch moves on. NestedException sets EXCEPTION_NESTED_CALL (0x10) and remembers the highest dispatcherContext frame; when the walk has called that
    frame's handler, the flag is cleared again.
  - anything else → STATUS_INVALID_DISPOSITION.
  - Titles depend on the guard frame: a C++ runtime that unwinds from inside its handler (MSVC's nested-frame unwind) saves FS:[0] before RtlUnwind and links it
    back on top afterwards, with Next = the unwind's target. The saved registration is the dispatcher's guard; without one it is the target frame itself, which
    then points to itself, and the next exception walks that loop for ever (a test title stuck on a loading screen, spec/oxos_internal/25 §6).
- **RtlRaiseException(record):** dispatch with the caller's context (Eip = return address); a continued exception returns to the caller. RtlRaiseStatus /
  ExRaiseStatus raise {status, NONCONTINUABLE}; ExRaiseException = RtlRaiseException.
- **RtlUnwind(targetFrame, targetIp, record, returnValue):**
  - call each handler above targetFrame with EXCEPTION_UNWINDING (plus EXIT_UNWIND when targetFrame is NULL), unlinking it (FS:[0] ← frame→Next) after the call.
    Each call runs under an **unwind guard** (0x8002293C, guard handler 0x800229A5): it answers ContinueSearch to an exception and CollidedUnwind to an unwind,
    with dispatcherContext = the guarded frame; on CollidedUnwind (an unwind started inside an unwind handler has already run the handlers up to there) the walk
    carries on from that frame.
  - then continue right after the call to RtlUnwind: the context is captured on entry (ContextFlags 0x10007), with Eip = RtlUnwind's return address,
    Esp = the caller's stack with the 16 bytes of arguments removed, Ebp as at the call, Eax = returnValue and Ebx, Ecx, Edx, Esi, Edi = 0: a caller
    keeps nothing in registers across it. **targetIp is not used.** A NULL record gets a local one: STATUS_UNWIND, address = RtlUnwind's return
    address. The chain ending without targetFrame: 0xFFFFFFFF continues as above; any other targetFrame raises the record again, not first chance.
    Errors (raised noncontinuable): targetFrame below a registration STATUS_INVALID_UNWIND_TARGET 0xC0000029; a registration off the stack (the DPC
    stack accepted while a DPC runs) or misaligned STATUS_BAD_STACK 0xC0000028; a handler answer other than ContinueSearch or CollidedUnwind
    STATUS_INVALID_DISPOSITION 0xC0000026 (4627 0x80023C41, 5838 0x80023EB2).
- **RtlCaptureContext(context)** (4627 0x800229DC, 5838 0x80022C40): the caller's caller as the caller returns to it: Eip = the caller's return
  address, Ebp = the caller's saved frame pointer, Esp = the caller's frame pointer + 8 (both from the caller's EBP frame, so the caller needs one);
  Eax, Ebx, Ecx, Edx, Esi, Edi as at the call; SegCs, SegSs, EFlags as they are. ContextFlags and the floating-point area are not written.
- **RtlWalkFrameChain / RtlCaptureStackBackTrace / RtlGetCallersAddress:** follow the EBP chain inside the current thread's stack (the kernel is built with
  frame pointers).

## Implementation notes
- OXOS has no MmAccessFault of that form: a page fault with interrupts on and the IRQL below DISPATCH_LEVEL first offers the address to the guard-page
  check (`kernel/src/core/exceptions.cpp`), then the S-list check (step 3), before the exception is dispatched. Both 0x0A bug checks are OXOS's too
  (2026-12-12): after an extension's trap handler, the S-list restart and the debugger, a page fault with interrupts off (0xFF) or at DISPATCH_LEVEL and
  above (the IRQL) is bug check 0x0A, except while a bug check is in progress; until then such a fault was an access violation a handler could catch.
  OXOS's pop is written with the same two instruction places, exported as labels (KiSListPopRestart, KiSListPopRead), because the restart depends on them.
- A context with a different stack pointer is resumed by building {eax, ebx, eip, cs, eflags} below the target ESP and executing `iret` (ring 0, no stack
  switch).
- Exception depth is capped at 8 (bug check beyond), counting traps whose dispatch has not finished. A finished RtlUnwind clears the count: a handler that
  takes an exception as a compiler's `__except` does (RtlUnwind, then a jump into its function) never returns to the dispatcher. Without that, the ninth
  exception a title caught was a bug check 0x1E (Surreal64 CE's 1964, which reads no-access pages under `__try`).
- The reference's stack-limit checks on each frame (STATUS_BAD_STACK) and STATUS_INVALID_UNWIND_TARGET for a target below the top frame are not
  implemented: a misaligned or low frame ends the walk.
