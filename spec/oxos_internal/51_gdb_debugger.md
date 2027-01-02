# 51. The GDB debugger: the debug port, debug transports, and `oxos_gdb.xos`

Status: **implemented 2026-11-27**. OXOS's own design. It implements the debugger of spec 41 §2 over the serial port (spec 41 §3, choice 2) and the
debugger extension of spec 34 §10.1. User, 2026-11-27: remote debugging means debugging a console that is not this PC; the serial port through the Modxo
for now, built so that a network-transport extension added later just works. The same day (phase 2): the library list, gdb following the console from one
title into the next, starting titles from gdb, watchpoints of any size.

Code:
- the stub: `shared/gdb_stub/gdb_stub.cpp` (the GDB remote protocol, breakpoints, registers, threads, stops), `shared/gdb_stub/serial_transport.cpp`;
- the kernel's debug port: `kernel/src/debugger/debug_port.{h,cpp}`, its hooks in `core/exceptions.cpp`, `core/interrupts.cpp`, `core/bugcheck.cpp`,
  `titles/title_loader.cpp`, `diagnostics/serial_log.cpp`, `extensions/extension_runtime.cpp`; the SDK's side in `sdk/include/oxos_sdk.h` §9;
- the extension: `kernel/extensions/oxos_gdb/` (`oxos_gdb.cpp`, `oxos_gdb.ini`);
- a GDB=1 kernel's own stub: `kernel/src/debugger/gdb_stub.cpp`.

## 1. What it is
gdb on a PC debugs the running title, and the kernel under it, on a console: breakpoints (int3, up to 64), the four hardware breakpoints and watchpoints
(DR0-DR3), single steps, Ctrl-C, registers (the integer ones, x87 and SSE), memory, the threads, a function called from gdb (`call`), the title's unhandled
exceptions and the bug check, which stop in gdb at their cause; gdb loads the symbols of the kernel and the extensions itself (the library list, §6.1),
follows the console into each new title (§6.2) and starts titles (`run`, `monitor launch`, §6.3). One stub, two homes:

| | `oxos_gdb.xos` (§3) | A `GDB=1` kernel's own stub (§5) |
|---|---|---|
| Debugs | the title, and the kernel while the title runs | the kernel from its first steps, and titles |
| On | any release kernel with the debug port: copy the `.xos`, `enabled = yes` | a debug build, netbooted or flashed |
| Session kept | in the extension's state page (spec 34 §6) | in the kernel's persistent data |

Both are the same code (`shared/gdb_stub`): everything the stub needs from the kernel goes through the debug port (§2), and every byte through a debug
transport (§4).

## 2. The kernel's debug port
Every kernel has it (resident, also in release kernels). OXOS's export **412, `oxos_debug_port`**, returns its table, `OXOS_DEBUG_PORT` (`oxos_sdk.h` §9),
which carries its own `Size` (it only grows).

### 2.1 Attaching
- **One debugger at a time** (`OXOS_DEBUGGER`: a table of the debugger's functions). `AttachDebugger` answers `STATUS_DEVICE_BUSY` (0x80000011) when one is
  attached; a `GDB=1` kernel's own stub is attached from the boot on and stays, so `oxos_gdb.xos` refuses to start there (it logs why).
- **One registered transport at a time** (`RegisterTransport`, `STATUS_DEVICE_BUSY` likewise); `Transport()` returns it, or null.
- **Lifetime:** extensions are loaded for one title (spec 34 §4.3). After every extension's `Terminate` at the title's quick reboot, the kernel forgets an
  extension's debugger and the registered transport (`ForgetExtensionDebugger`), as their code goes away; each extension attaches or registers again in its
  next `ExtensionStart`. A debugger's own `Terminate` takes its int3s and debug registers out of memory first (§3.3).

### 2.2 Where the kernel calls the debugger
Each place calls the attached debugger's function, and returns at once without one:

| Function | Called from | The debugger's answer |
|---|---|---|
| `HandleTrap(Frame)` | `KiDispatchTrap`, for every processor trap, before the debug service and the exception dispatch; after the S-list page-fault restart, the kernel's own business, which a debugger that stops on every exception must not see (§6.5; until 2026-12-11 the debugger came first) | TRUE: the trap was its own (breakpoint, single step, break-in, a fault in its own memory access, an exception it stopped on first and gdb ran again); the frame resumes |
| `StopOnUnhandledException(Frame)` | the exception dispatch, when no handler took the exception, before the unhandled-exception lines and the bug check | TRUE: resume the frame (gdb changed it); FALSE: the bug check follows |
| `StopOnBugCheck(Code)` | `KeBugCheckEx`, after the last-words record, before the screen | returns when gdb resumes |
| `WaitAfterBugCheck()` | after the bug-check screen, again and again (without a debugger: `hlt`) | serves gdb: a debugger that connects after the crash looks at the console as it was |
| `PollBreakIn(InterruptedFrame)` | the clock interrupt (IRQ 0), every millisecond: the interrupted eip, cs, eflags, pushed on the interrupted code's own stack (all code runs in ring 0), so its esp was InterruptedFrame + 3 words; below them the IRQ number (-1) and the IRQ entry's `pushal` frame: eax -2, ecx -3, edx -4, ebx -5, ebp -7, esi -8, edi -9 (2026-12-14: `oxos_gdb`'s sampling profiler reads ebp there) | a byte from gdb (Ctrl-C 0x03, or the `$` of an attaching gdb's first packet) sets the interrupted code's trap flag; its single-step trap is the stop |
| `TitleLoaded(Path)` | the title launcher, after the extensions' title-loaded event, before the title's entry point | breakpoints set in the title before it was there go in |
| `PrintDebugText(Text, Length)` | the debug log: a title's `DbgPrint` and `OutputDebugString`, an extension's `oxos_log`; in a `SERIAL=1` kernel also the kernel's own lines | TRUE when it sent the text to gdb (O packets) |

The trap frame is the kernel's (`OXOS_TRAP_FRAME`: edi esi ebp esp-slot ebx edx ecx eax, vector, error code, eip cs eflags; the stopped stack pointer is the
address after eflags, no privilege change). A release kernel keeps no debug log (spec 03): it formats a debug line only while a debugger is attached.
API 1.4.1 adds the debugger's thread-switch hook (§2.3): `SwapToThread` tests it and calls it just before `KiSwapContext`, after the caller has set the old
thread's state. The hook is null unless a debugger installed one, so a switch costs one pointer test; with `test_memory` the kernel still keeps 172 pages
(16,212 given to the title).

### 2.3 What the port tells a debugger
Threads are KTHREAD addresses; the stub's thread ids are those / 4 (1 before the scheduler runs).

| Function | Gives |
|---|---|
| `IsAddressValid(Address)` | `MmIsAddressValid`: the stub reads and writes only addresses whose page is present, below 0xFD000000 (the GPU, MCPX and flash registers: reads can have side effects) |
| `CurrentThread()` | the running thread (KPRCB's), null before the scheduler |
| `ListThreads(Threads, Max)` | the idle thread, then the system process's thread list (titles' threads included), each one whose KTHREAD is readable |
| `ReadThreadRegisters(Thread, Registers)` | a switched-out thread's registers in gdb's order, from its switch frame at KernelStack: ebx, ebp, esi, edi, eip (the return address), eflags, esp (after the frame); eax, ecx, edx 0; cs 8, ss ds es fs gs 0x10 |
| `DescribeThread(Thread, State, Priority)` | its state (0 new ... 5 waiting) and priority |
| `FloatOwnerThread()`, `FloatArea(Thread)` | the thread whose x87/SSE state is in the processor (lazy switching), and where another thread's FXSAVE image is (StackBase − 0x210) |
| `ListImages(Images, Max)` | the images besides the kernel and the title (`OXOS_DEBUG_IMAGE`: name, base, kind): the kernel modules while mapped (`kernel_modules`, 0xB0000000: during a launch, and while a title uses one of them, spec 43 §3), then each loaded extension (its `oxos_extensions.ini` section), in load order. Their PE headers are at their bases |
| `IsDisplayModeChanging()` | kernels after 0.6.8 (`Size` covers it): a mode change (`AvSetDisplayMode`) holds the display lock (spec 48 §3.5), so the display's registers may be half set |
| `SetThreadSwitchHook(Hook)` | API 1.4.1 (`Size` covers it, the last member of `OXOS_DEBUG_PORT`): the debugger's thread-switch hook, called at every switch just before the context switch with the thread switched out (its state already set: 1 ready, 4 ended, 5 waiting, 2 when the old thread is the idle thread) and the thread switched in; null clears it. It runs at dispatch level inside `SwapToThread` (`kernel/src/core/scheduler.cpp`) with interrupts off: it must not wait, allocate or call anything that can switch threads. `ForgetExtensionDebugger` clears it, as does the extension's end; the kernel keeps the pointer in `ThreadSwitchHook` (`debug_port.cpp`). `oxos_gdb`'s `OXOS-SWITCH` uses it (spec 52 §4.13) |

## 3. `oxos_gdb.xos`
`C:\OXOS\extensions\oxos_gdb.xos`, shipped off (`[oxos_gdb] enabled = no` in `oxos_extensions.ini`). Its own `oxos_gdb.ini`:

| Setting | Meaning |
|---|---|
| `wait_for_gdb = yes` | the title stops before its entry point until gdb attaches (`TitleLoaded` waits as at a breakpoint, after writing `gdb: waiting for gdb at the title's start` as plain text on the transport). Default no |
| `title = NAME` | the title gdb debugs: the one whose path contains NAME (any case), e.g. `CdRom0`; gdb's `monitor title NAME` changes it for the session. Its title breakpoints go only into it, and only it waits. Default: every title. Set only when the session starts |
| `title_symbols = FILE` | the title's symbol file (e.g. `main.exe`) as the library list names it (§6.1), for a gdb that does not have the title as its own program; `monitor symbols FILE` changes it. Default: none (the title is not listed) |

### 3.1 At each title's start (`ExtensionStart`)
1. The port (`oxos_debug_port`); a kernel whose table is smaller than the extension's is refused (the extension does not load).
2. The serial transport is set up (§4.1).
3. The session (§3.2) is taken from the state page; breakpoints in titles (below 0x80000000) are marked pending, the kernel's are put in again, the debug
   registers are loaded.
4. `wait_for_gdb`, `title` and `title_symbols` from its ini (the last two only when the session has none yet).
5. `AttachDebugger`; refused (another debugger, a `GDB=1` kernel's): the breakpoints come out again and the extension unloads.
6. `gdb: stub ready` as plain text on the transport while gdb is not attached: the Modxo logger's bridge (`tools/gdb_bridge.py`) passes gdb's bytes on
   only after that line.

Its run loop (spec 34 §4.3) starts the XBE gdb asked for (§6.3) with `oxos_title_launch`, at passive level, once the target runs again.

### 3.2 The session
`oxos::gdb_stub::SESSION` (well under the 4096-byte state page): a magic (a zeroed page is a new session), gdb attached, waiting for a stop reply, stepping,
the wait at the title's start, a launch asked for, first-chance stops on (§6.5), the 64 breakpoints (address, saved byte, inserted), the four debug
registers (address, kind, length, and the watchpoint each is part of), the title filter, the title's symbol file, the debugged title's path (from
`TitleLoaded`) and the path of a launch.
gdb's session goes on across launches: a breakpoint in the dashboard's code is hit in the next launch of the dashboard; gdb waiting for a stop reply (after
`c`) keeps waiting through the launch and gets a library stop when the title it debugs is there again (§6.2).

### 3.3 At the title's end (`ExtensionTerminate`)
Detaches, then takes every int3 out of memory (the session keeps them, pending) and clears DR7: between two launches no code of the debugger is there, so
nothing may trap into it.

### 3.4 Costs
The extension's image and buffers (its code, an 8 KB packet buffer and an 8 KB reply buffer (4 KB each until 2026-12-07), a 4 KB library list, an 8 KB stack
of its own for stops, a 512-byte FXSAVE buffer) while enabled. Nothing in the extension runs while no gdb talks to it except one transport poll per
millisecond (one port read). The kernel's debug port costs about 1 KB of code and 16 bytes of data; `test_memory` keeps 15 968 free pages (2026-11-27, as
before it).


### 3.5 Its state in the extension list (2026-11-29)
`oxos_gdb.xos` keeps its own bits of its entry in the extension list (spec/oxos_internal/34 §4.5) up to date: at its start and in every run-loop round
(about every millisecond while the title runs; while gdb has the console stopped, nothing runs, and the bits stay as they were). A title such as XODK Dash
reads them with `oxos_extension_info` to show "not installed", "no gdb connected" or "gdb attached" (no INSTALLED or no LOADED bit, LOADED without
ATTACHED, LOADED with ATTACHED); a probe of gdb's port would take gdb's connection, since the stub keeps the newest one.

| Bit | Value | Set while |
|---|---|---|
| `OXOS_GDB_ATTACHED` | 0x00010000 | gdb is attached: it has talked to the stub, not detached (`D`, `k`, `vKill`), and its transport still has its host (a gdb that quit without detaching drops its TCP connection; over the serial port the PC's bridge stays up between gdb sessions, so there only a detach clears it) |
| `OXOS_GDB_WAIT_FOR_GDB` | 0x00020000 | titles wait for gdb at their start (`wait_for_gdb = yes`, or `monitor wait on`) |
| `OXOS_GDB_NETWORK` | 0x00040000 | the network transport runs (`transport = network` or `both`, the card set up) |
| `OXOS_GDB_SERIAL` | 0x00080000 | the serial transport is on (`transport = serial` or `both`) |
| `OXOS_GDB_ON_NETWORK` | 0x00100000 | with ATTACHED: gdb talks over the network (2026-12-04) |
| `OXOS_GDB_ON_SERIAL` | 0x00200000 | with ATTACHED: gdb talks over the serial port; with `transport = both`, the transport gdb last talked on (2026-12-04) |
| `OXOS_GDB_SERIAL_HOST` | 0x00400000 | a PC sent a byte on the serial port in the last 10 s: gdb's, or a serial bridge's keepalive (2026-12-04) |

XODK Dash shows ON_NETWORK and ON_SERIAL as "GDB ATTACHED: LAN" and "GDB ATTACHED: SERIAL", and SERIAL_HOST as the serial port's PC being there; an
`oxos_gdb.xos` before 2026-12-04 sets none of the three.

**A serial bridge's keepalive** (a PC program holding the serial port for gdb, such as XODK's, so the console knows it is there): one NUL byte (0x00)
every few seconds (under 10), only between gdb's packets, never inside one (from `$` to its two checksum digits). The stub drops it: while the title runs,
only 0x03 and `$` stop it; while it is stopped, bytes between packets are skipped. With `transport = both` and gdb on the network, serial bytes other than
`$` and 0x03 are dropped and do not move the replies to the serial port. The console sends nothing back. NUL is also safe on the Modxo, which takes 0xFD
`P` anywhere in the stream as a press of the power button.

## 4. Debug transports
`OXOS_DEBUG_TRANSPORT`: `ReadByte` (a byte if one has come, never waits), `WriteByte` (waits, bounded, for room; FALSE when it could not), `IsHostPresent`,
`Flush` (waits, bounded, until everything has left), and a `Name` for the log. **Every function must work with interrupts off, at any IRQL, from a trap:**
no waiting on interrupts, DPCs, locks or other threads, as a stopped console runs nothing else. The stub uses the transport registered with the port when
there is one, else the serial transport, looked up for every byte: a transport extension loaded before or after `oxos_gdb.xos` is used from its
registration on, with no change to the debugger.

### 4.1 The serial transport
COM1 at 0x3F8, a 16550 subset that the XboxDev serial adapter, a debug kit's port, xemu's `lpc47m157` and the Modxo's firmware all answer: LSR bit 0 (a byte
is there), bit 5 (room), bit 6 (all sent), RBR, THR; nothing else is read.
- **Set-up** (`serial_transport::Start`): when LSR answers (not 0xFF), nothing: the port is set up already (a `SERIAL=1` kernel), or it is the Modxo with a PC
  attached, which ignores set-up writes and empties its USB buffers when the SuperIO leaves its configuration mode. Otherwise the SuperIO at 0x2E: 0x55
  (configuration mode), register 0x26 must read 0x2E (else no SuperIO: 0xAA, done); logical device 4 (serial port 1) at 0x3F8, no interrupt line (spec 03 §2), activated; 0xAA; then
  115 200 baud (divisor 1), 8N1, FIFOs on (FCR 7), MCR 3, no interrupts.
- **The Modxo** (the debug rig, `tools/modxo/README.md`): RBR is read only after LSR bit 0 (otherwise it returns an undefined byte); LSR 0xFF means no
  host (no PC holds DTR). Its firmware (kooscode/modxo, branch `oxos`) takes the PC's power-button command, 0xFD 'P', out of the stream wherever it is,
  so a stopped stub never sees it and cannot hold it back.
- A byte that finds no room within about 200 000 LSR polls (about 0.2 s) is dropped (`WriteByte` FALSE).

### 4.2 A network transport
A transport that drives the network card polled and carries the protocol's bytes over TCP registers its `OXOS_DEBUG_TRANSPORT` with the port; the stub then
talks over it from that moment, in that launch and every later one it registers in. Its rules are §4's. `oxos_gdb.xos` has one built in (`transport = network`
in `oxos_gdb.ini`, 2026-11-28).

## 5. A `GDB=1` kernel's own stub
`make -C kernel GDB=1 [GDB_WAIT=1]` builds `shared/gdb_stub` into the kernel (only then: release kernels carry the port, not the stub). After the processor
set-up (`InitGdbStub`): a cold boot starts a new session (a quick reboot keeps it, in persistent data), the serial transport (set up by the kernel's own serial
log already), `AttachKernelDebugger`, the log line `gdb: stub ready`; with `GDB_WAIT=1` a cold boot then logs `gdb: waiting for gdb` and stops until gdb
resumes it. Its stop buffers lie at the end of `.bss` (`.bss$zz_gdb_stub`), so the kernel's own data stays where the other builds have it. The kernel's log
lines go to gdb as O packets while gdb waits for a stop. A thread of its own (priority 8, every 20 ms) starts the XBE gdb asked for (§6.3) with the title
launcher's `SwitchTitle`, as an extension's `oxos_title_launch` does.

## 6. The protocol
The GDB remote serial protocol, from the public GDB documentation ("Remote Protocol"). All-stop on the one processor: a stop runs inside the trap with
interrupts off, on the stub's own 8 KB stack (so gdb may write below the stopped stack pointer, as `call` does), until gdb resumes or detaches.
- **Packets served:** `?`, `qSupported` (`PacketSize=2000;swbreak+;hwbreak+;qXfer:libraries:read+;qXfer:features:read+`, and `;binary-upload+` over the
  network, also with `transport = both` while gdb talks over the network, 2026-12-07), `qAttached`, `qC`, `qfThreadInfo`/`qsThreadInfo`, `qThreadExtraInfo`, `qSymbol`, `qXfer:libraries:read` (§6.1), `qXfer:features:read:target.xml`
  (§6.1), `qSearch:memory` (§6.2), `qRcmd` (gdb's `monitor`: `title`, `symbols`, `launch`, and §6.3's and §6.5's), `H`g, `T`, `g`/`G` (16 registers, gdb's i386
  order), `p`/`P` (also 16-40: st0-st7, the x87 control registers, xmm0-xmm7, mxcsr; 41 orig_eax, -1), `m`/`M` (hex; reads take aligned dwords whole and check
  the page table once a page, 2026-12-07), `x` (binary reads, over the network only: `b` and the bytes, `#$}*` escaped), `Z0`-`Z4`/`z0`-`z4`, `c`, `s`, `C`,
  `S`, `D`, `k`, `!` (extended-remote mode), `vRun` (§6.3), `vKill`. Anything else gets the empty reply. Over the serial port nothing binary (`X`, `x`) is
  offered: the Modxo's stream carries its own marker bytes (0xFC, 0xFE, 0xFD), so everything there is plain ASCII. Acks stay on: a packet emptied by a boot
  (the SuperIO's set-up empties the Modxo's buffers) is sent again (eight tries, 330 ms apart). Over TCP the stub retransmits only on a NAK (`-`)
  (2026-12-14): TCP already guarantees delivery, and a retransmission triggered by a late ACK desynchronises a client that pipelines requests (it takes
  the duplicate as the reply to its next request; seen with XODK's profiler under xemu). A late ACK is discarded before the next packet.
- **Stops:** `T05` with `swbreak:`, `hwbreak:`, `watch:ADDR`, `rwatch:`, `awatch:`, `library:`, the thread, and esp, ebp, eip expedited; `T02` for a
  break-in; `T0b`, `T04`, `T07`, `T08` for the unhandled exceptions (by vector), and for every exception with first-chance stops on (§6.5); `T06` after
  a bug check.
- **The title's sound held while stopped** (2026-12-08, `oxos_gdb` 1.2.2; `shared/sound_hold`, which the kernel's title pause shares, spec 49 §1.3): a stopped
  CPU does not stop the sound hardware, so every stop (a breakpoint, a step, a screenshot's attach) looped the title's last fraction of a second, a loud buzz,
  until gdb resumed. At each stop, when an AC'97 output plays, the APU's sample counter is stopped (0xFE802000 bits 3-4 cleared), then both outputs' run
  bits (0xFEC0011B, 0xFEC0017B bit 0); before the target goes on (a resume or a detach) the run bits and the counter's mode bits are set again, the other bits
  as the hardware has them then. The sound goes on from where it stopped.
- **Watchpoints of any size:** a debug register watches an aligned 1, 2 or 4 bytes, so a watchpoint is split into the fewest such pieces (an unaligned
  4-byte one at A+1: 1 at A+1, 2 at A+2, 1 at A+4) and takes one register each; refused (`E28`) when the free registers are too few. The stop names the
  piece that triggered.
- **Title breakpoints** (below 0x80000000) go into memory only once `TitleLoaded` says the title gdb debugs is there: before, the low addresses map other
  pages (at a cold boot, the kernel's own), and an int3 there once hung a console's boot. A breakpoint on a page that is not present stays pending until a
  resume finds it present, or the title loads the section it is in (§6.5).
- **Writes** go through read-only pages too (CR0.WP off for the byte); every byte is copied with a recovery point, so a fault in the stub's own access
  answers an error instead of a crash.
- **gdb `call`** returns to a breakpoint gdb puts on the stack above the code segment's limit (0xBFFFFFFF): the function's `ret` raises #GP on a console. When
  the ret's target is an inserted breakpoint, the stub finishes the ret itself and stops there.
- **A resume that moved the stack pointer, or after writes into the frames below it,** goes out through the stub's own resume (an iret frame built at the
  new stack pointer), not back through the trap's frames.

### 6.1 The library list
`qXfer:libraries:read` answers gdb's library list (XML, `<library name="FILE"><segment address="0x..."/></library>`), built afresh each time gdb reads it
from its start. gdb finds each FILE in its `solib-search-path` and loads its symbols relocated to the address given: a PE file by its lowest section, an ELF
file by its first segment.

| Library | FILE | Address |
|---|---|---|
| the kernel | `oxoskrnl.elf`, next to `oxoskrnl.exe` in every build (release kernels included, §7.1); the release zip ships it as `OXOS/bios/debugger_symbols/oxoskrnl_vX.Y.Z.elf`: named so, gdb does not find it by this FILE, so a release user gives it to gdb as its program | 0x80010000, its image base: the ELF's first segment starts there |
| the kernel modules, while mapped (spec 43 §3) | `kernel_modules.exe` | their image's lowest section (0xB0000000 and up) |
| each loaded extension | its `oxos_extensions.ini` section + `.xos`; the SDK links every `.xos` with a COFF symbol table (`/DEBUG:SYMTAB`, 2026-11-29), which gdb reads for its names | its image's lowest section, wherever the loader put it this launch |
| the title, when `title_symbols` / `monitor symbols FILE` names its file | that FILE (e.g. `main.exe`) | the XBE's lowest section (main.exe's .text, 0x11000 for nxdk) |

Names keep letters, digits and `._-`; `<>&"$#}*` become `_`. The title is left out by default because gdb usually has it as its own program (`gdb
main.exe`, VS Code's `program`): listing it too would load its symbols twice.

gdb picks the library list only with an OS ABI that has no system libraries of its own: the stub answers `qXfer:features:read` for `target.xml` with an
i386 description whose OS ABI is `none` (the registers stay gdb's own i386 ones). A GNU/Linux OS ABI, gdb-multiarch's default on Linux PCs, would look for
libraries the Linux way and find none.

### 6.2 Following the console from one title into the next
When the title gdb debugs is loaded (`TitleLoaded`: the title filter matches, or there is none) while gdb is attached and waits for a stop, the stub stops
with `T05 library:` (an int3 in `TitleLoaded`). gdb reads the library list again (the new title's and extensions' symbols in, the old ones out), puts its
breakpoints in again, and resumes by itself (unless `set stop-on-solib-events 1`). The title's breakpoints went in already: they wait in the session until
their title is there (§6, title breakpoints). A `GDB=1` kernel keeps the session in persistent data across the quick reboot; `oxos_gdb.xos` in its state page, attaching
again in the next launch's `ExtensionStart`.

### 6.3 Starting titles from gdb
- **`vRun;PATH`** (gdb's `run` in `target extended-remote` mode; PATH is `set remote exec-file`, empty by default): PATH, or with none the title gdb debugs
  again (the path `TitleLoaded` gave). The reply is a stop where the target is now; the launch follows when gdb resumes it (gdb's `run` does at once), and
  §6.2's library stop comes with the new title.
- **`monitor launch [PATH]`**: the same, started when gdb continues.
- **`monitor wait on|off`** (2026-11-28): `wait_for_gdb` for the session, kept across launches until a cold boot whatever `oxos_gdb.ini` says: the title
  (`monitor title`) stops at its start until gdb attaches (spec/oxos_internal/52 §7 uses it for F5). Until 2026-12-07 (`oxos_gdb` 1.2.1) `off` did not
  hold over `wait_for_gdb = yes`, which the next launch read again (XODK); the session now keeps the choice (`WaitChoice`: none, on, off).
- **`monitor info`** (2026-11-29): read-only, the debugger's status line as discovery answers it (spec/oxos_internal/52 §4.5: name, address, transport,
  gdb's address, the wait setting and whether a title is held now, title...), then OK; for a host on the serial port, which gets no discovery. A `$` with no gdb attached stops the title (§4), so a host asks once (XODK's
  serial bridge when it opens the port, and on Refresh), then detaches (`D`) and the title runs on. A `GDB=1` kernel's own stub has no line to give.
- **`monitor display`** (2026-12-07, `oxos_gdb` 1.2.0; `shared/screen_capture`, which `oxos_igs`'s screenshot shares, spec 48 §3.5): read-only, the frame
  buffer on screen, for screenshot tools (XODK's): one line, `framebuffer 0xPHYS width W height H pitch P format F gpu idle` (or `gpu busy put 0xP get 0xG
  status 0xS`), then OK. First the stub waits for the GPU (2026-12-07, the user: a fast-moving title's frame half drawn otherwise): the command FIFO read to
  its end (PFIFO CACHE1 DMA_GET 0x3244 = DMA_PUT 0x3240) and PGRAPH status 0x400700 = 0, then 40 ms (two frames at 50 Hz) so a flip queued for the vertical
  blank is on screen; the registers are only read. It gives up after 1 s, or once GET has not moved for 50 ms (`gpu busy` and the three registers): the stop
  holds every interrupt and DPC (§4), and a FIFO waiting on one never drains (on the 1.6, an XODK title's frame end waits on its GPU DPC: `put 0x3f1a848 get
  0x3f14900 status 0x1`, the same seconds apart); the picture on screen is then the last finished frame, which the GPU does not draw into. PHYS is the
  physical address PCRTC_START (0xFD600800) scans out; W and H the active size (FP_HDISPLAY_END 0x680820 and FP_VDISPLAY_END 0x680800, plus 1); P the pitch in
  bytes (CR13, CR19 bits 5-7 and CR25 bit 5, in 8-byte units: spec/stock/22 §2, spec 02 §2a); F `X8R8G8B8` (CR28 depth 3), `R5G6B5` or `X1R5G5B5` (depth 2;
  PRAMDAC general control 0x680600 bit 12 set for 5:6:5). When the pitch is too small for the active width, W is the CRTC's width instead (CR01 and CR2D bit 1
  as bit 8, plus 1, in 8-pixel units), if that fits (2026-12-08, `oxos_gdb` 1.2.2: a retail title drawing a 640-pixel frame buffer in a mode whose output is
  720 pixels wide answered `framebuffer none` to every screenshot). When the CRTC scans half the output's lines (CR12, CR07 bits 1 and 6, CR25 bit 1, plus 1:
  1080i, 540 lines a field), H is the CRTC's and P twice the CRTC's offset: the frame holds one field's lines (a retail title in 1080i: 1920 x 540 at 8192
  bytes a line, 4096 in the CRTC; 2026-12-08, read back against the picture on screen). Then `aspect 16:9` or `aspect 4:3` (2026-12-08): the AV connector's widescreen line, port
  0x80D6 bit 0, which the kernel sets at each mode change from the mode word's bit 28 and for 720p and 1080i (spec 02 §2); and `widescreen_setting on|off`:
  the console's widescreen setting (EEPROM video flags, user setting 8, bit 0x00010000), read when the title starts (a stop cannot use the SMBus). A 480p
  mode word is an HD one, which titles send without bit 28 even when they draw anamorphic for a widescreen console (seen with two retail titles, mode
  word 0x88070701): a screenshot tool shows the frame 16:9 when either says so, with an override for titles that draw 4:3 only (the user's choice). Older
  tools read the line only up to `format`. `framebuffer none` while the display is off, followed by the registers read (start, the two
  display ends, general control, CR13, CR19, CR25, CR28, CR01, CR2D, CR12, CR07), for the tool's log. The CRTC registers are read through PRMCIO's index and data ports with
  interrupts off, the index put back. The tool then reads the pixels with `m` packets at 0xF0000000 + PHYS, where the GPU untiles a tiled
  frame buffer; gdb asks only while the target is stopped (title threads stopped; the display keeps scanning out).
  - **`framebuffer changing`** (2026-12-07, `oxos_gdb` 1.2.1, kernels after 0.6.8): the stop came in the middle of a mode change (the debug port's
    `IsDisplayModeChanging`): the registers may be half set; the tool asks again once the target has run (the change then finishes; spec 48 §3.5's lock
    makes a mode change and a picture wait for each other, and a stopped console starts no mode change). On the 1.4, screenshots back to back while
    titles switched between 720p and 1080i got it in most of the 20 windows of 20 s, and never a half-set frame.
  - **Nothing past the RAM:** a frame buffer that ends past the console's RAM is answered `framebuffer none`, and no read through the GPU's view
    (0xF0000000-0xF7FFFFFF) past the RAM's end is made (`E` replies): there the read never completes and the console locks up. The RAM's size comes from
    `MmQueryStatistics` (oxos_gdb) or the kernel's page count (a `GDB=1` kernel), and is in the status line as `ram_mb` (spec 52 §4.5).
- PATH is a `\Device\...` path, or a drive letter as the title loader's users write it (C: Partition2, D: the disc, E: Partition1, F: Partition6, G:
  Partition7, X:/Y:/Z: Partition3-5); `/` stands for `\`. A launch is started at passive level by `oxos_gdb.xos`'s run loop or a `GDB=1` kernel's launcher
  thread (§5), through the title launcher (`SwitchTitle`: the title's threads suspended, the launch data page, the quick reboot).
- From the request on, the old title's breakpoints are out of memory (pending): the old title runs on until the launch stops it and must not stop in them.

### 6.4 Using it
```
gdb-multiarch main.exe
(gdb) set sysroot
(gdb) set solib-search-path BUILD/kernel/release:BUILD/kernel/extensions/oxos_gdb
(gdb) target extended-remote localhost:2159          (the Modxo logger's bridge: tools/modxo/console.py log SERIAL --gdb 2159)
(gdb) break main
(gdb) run                                            (starts the title again; or continue)
```
`set sysroot` (empty) tells gdb to look for the libraries on the PC (the stub offers no file transfer). `tools/debug_console.py` and the VS Code
configurations in `tools/vscode/` do all of this (`tools/README.md`).

### 6.2 Searching memory on the console (2026-11-27)
`qSearch:memory:ADDRESS;LENGTH;PATTERN` (gdb's `find`; PATTERN binary, `}` escapes as in every gdb packet, up to 64 bytes) answers `1,ADDRESS` with the
first match or `0`. The stub searches with the target stopped: each 4 KB page's mapping is checked once (unmapped pages and I/O space are skipped whole), and
a mapped page is read directly, so only the answer crosses the serial line; the 64 MB of a title's memory (0x10000-0x4000000) took 0.6 s on the 1.6. A tool
that wants every match asks again from the match plus one. Titles also keep data in contiguous memory, which they see through the kernel's window at
0x80000000 and up (a game's weapon state was found there, not below 0x4000000): search both ranges.

### 6.5 The kernel's breakpoint exports, first-chance stops, sections loaded on demand (2026-12-11)
- **The kernel's debugger flags follow gdb.** The stub tells its caller whenever gdb attaches or detaches (`SetAttachNotice`), and the caller sets the
  kernel's exported flags: `KdDebuggerEnabled` 1 and `KdDebuggerNotPresent` 0 (data exports 88 and 89) while gdb is attached, 0 and 1 otherwise: after a
  detach, after a connection that ended without one (§3.2), and when `oxos_gdb.xos` ends with its title (the next title's start sets them again when gdb
  is still attached; so does a `GDB=1` kernel after a quick reboot, whose data starts over).
  - The kernel's `DbgBreakPoint` and `DbgBreakPointWithStatus` (exports 5 and 6) execute their breakpoint only while `KdDebuggerEnabled` is set, and
    `RtlAssert` and `RtlRip` (264, 352) end in `DbgBreakPoint`. With gdb attached all four now stop in gdb: `T05` without `swbreak` (the int3 is the
    kernel's own), and a resume goes on after it. Before, nothing set the flag and gdb never saw them.
  - Title code that reads the flags before it breaks, as debug builds of libraries do, breaks too: a title sees a debugger exactly while one is there.
  - Without gdb nothing changes: the four exports return.
- **`monitor firstchance [on|off]`**: off at the start and again after a detach. On: an exception (vectors 0, 4, 5, 6, 13, 14, 16, 17, 19) stops at its
  instruction before the kernel's exception dispatch, so before any handler of the title; the stop reply is the unhandled exception's (`T0b`, `T08`, `T04`,
  `T07`).
  - gdb's `continue` passes the signal (`C0b`): the stub hands the trap back to the kernel, whose dispatch runs the title's handlers; when none takes it,
    the unhandled stop follows. A detach during the stop does the same.
  - gdb's `signal 0` (`c`): the instruction runs again, with what gdb changed.
  - Anywhere else `C` and `S` stay `c` and `s`: there is nothing to deliver a signal to.
  - Not seen: an exception raised by software (`RtlRaiseException`, a C++ throw), which comes through no trap; and the kernel's own restart of an S-list
    pop's page fault (§2.2).
- **Sections loaded on demand.** A breakpoint in a section the title has not loaded waits: its page is not there. `oxos_gdb.xos` hooks the title's
  `XeLoadSection` and `XeUnloadSection` (exports 327 and 328); a `GDB=1` kernel calls the stub from the two exports itself.
  - After a load that succeeded the waiting breakpoints go in (`SectionLoaded`).
  - Before the unload that frees the section (its load count is 1), the breakpoints inside it (its address and size, from its header) come out of memory
    and wait (`SectionUnloading`): the next load reads the section from the XBE again, and they go in again.
  - Before this a breakpoint went in only at the next stop and resume, so the first call into a section just loaded ran past it; and one in a section
    unloaded and loaded again was lost, while the stub still counted it as in memory.
  - Cost: two more of a title's imports go through a hook (spec 34 §7.1) while `oxos_gdb.xos` is loaded.
- **A debug service nobody takes** (`int 2Dh` with a service other than the kernel's own 1, 3, 4, 7, 8 and 0xB: spec/stock/14), and that no handler
  takes, stops as `T05`: it is a breakpoint of the code's own. It showed as `T0b`, a fault.
- **A stack that is used up** ends in a double fault: the page below a thread's stack is not there, and the fault's own frame cannot be pushed. The
  double fault and the NMI run as tasks of their own on a 1 KB stack (`core/processor.cpp`); after the POST code and the last-words record the kernel
  now hands the debugger a frame made from what the task switch saved (the registers, vector 8 or 2, the stopped stack pointer in the frame's fourth
  word) through `StopOnUnhandledException`, and halts when the debugger returns, whatever gdb answered.
  - The stub takes the stopped stack pointer from the frame for these two vectors, reports `T0b` (a double fault) or `T02` (an NMI), and resumes
    nothing: after `continue` or a detach the console is halted, as it was without a debugger.
  - The stop reply is sent from the stub's own 8 KB stack, for every stop (before, from the trap's stack: too deep for the task's kilobyte with the
    network transport).
  - gdb then shows where the stack ended: eip in the function that used it up, the stack pointer at the stack's lowest page. Without gdb nothing
    changes: POST code 0xDF and the record for the next boot (no bug-check screen and no crash dump: there is no stack for them).

## 7. Limits
- The kernel's steps before the first title are debugged only by a `GDB=1` kernel; `oxos_gdb.xos` loads with the first title.
- A hang with interrupts off cannot be broken into (no NMI on the Xbox).
- Between a title's end and the next title's extensions nothing is debugged; breakpoints set meanwhile wait in the session.
- The library list names the title only by one file (`title_symbols`): following into another XBE with other symbols needs `monitor symbols FILE` first.
- A release kernel's `oxoskrnl.elf` has names only (functions and variables), no source lines or types: it is built without debug info (§7.1).
- Titles that drive the network card themselves cannot share it with a network transport (spec 41 §3).


### 7.1 The kernel's symbols (2026-11-27)
User, 2026-11-27: ship symbols for every kernel, so the kernel can be debugged through `oxos_gdb.xos` without an SDK. Every build writes `oxoskrnl.elf` next
to `oxoskrnl.exe`:
- `DEBUG=1`: the link with DWARF debug info (source lines, types), as before.
- Every other build (release included): `tools/make_kernel_symbols.py` converts the kernel file itself to ELF and adds a symbol for each name in the linker's
  map (`oxoskrnl.map`) at its address; C names also in their plain form (`_NtCreateFile@36` as `NtCreateFile`). The kernel is built and linked exactly as
  without it: compiling with `-g` or linking with `/DEBUG:SYMTAB` both changed the release kernel's code (layout, identical-code folding), so neither is used.
- `make release VERSION=X.Y.Z` puts the release kernel's file in the zip as `OXOS/bios/debugger_symbols/oxoskrnl_vX.Y.Z.elf`, next to the
  image it belongs to (user, 2026-11-29: not at the zip's root, where non-developers met them). It goes to the
  console with the OXOS folder; nothing reads it there.
- `tools/debug_console.py` points gdb at the served kernel's `oxoskrnl.elf` (`.oxos/console.gdb`: `set solib-search-path`, `sharedlibrary`).
## 8. Tests
- `make -C kernel test_gdb` (`tests/gdb_test.py`, the gdb test title `tests/gdb_test_title`): a `GDB_WAIT=1` kernel in xemu, its serial port a TCP socket,
  driven as gdb does: the boot stop, a title breakpoint set before the title (the kernel page under its address left alone), Ctrl-C, the breakpoint hit,
  float registers from the save area and the processor, the thread list, a `call`, a step, the library list (with `monitor symbols`), watchpoints in
  pieces, `vRun` starting the title again with its library stop and the breakpoint hit in the new launch, a write watchpoint, the title's access
  violation, its DbgPrint as O packets, attaching after the bug check, the kernel's code unchanged.
  - On the title's request (2026-12-11, §6.5): its call of `DbgBreakPoint` stops in the kernel's export and goes on, with the kernel's flags reading
    1 and 0; with `monitor firstchance on` an access violation under the title's own handler stops at its instruction, `c` stops there again, `C0b` lets
    the handler take it, and with it off there is no stop; a breakpoint set in a section the test marked as not preloaded in the XBE is hit at the first
    call after the title loaded the section, and again after the title unloaded and loaded it. The title prints the flags in every round's line: 10
    while gdb is attached, and (the network run) 01 in the rounds after gdb's connection was reset.
  - A session of its own (`gdb_test.py --overflow`, after each of the three sessions): the title calls itself until its stack is used up; gdb gets
    `T0b` with eip in that function, the stack pointer at the stack's end (the page below it unreadable, the page above it readable), and memory can
    still be read.
- `make -C kernel test_gdb_extension` (`gdb_test.py --extension --bridge`): the release kernel with `oxos_gdb.xos` enabled on the disk (`wait_for_gdb = yes`,
  `title = CdRom0`): the same session from the title's start, through `tools/gdb_bridge.py` as on the Modxo rig (the bridge waits for `gdb: stub ready`).
- gdb-multiarch itself (2026-11-27, xemu, by hand): with `target extended-remote` it loaded `oxoskrnl.elf` and `oxos_gdb.xos` from the library list at their
  addresses, hit a title breakpoint, `run` started the title again and stopped in it, `monitor launch` likewise.
- Both are phases of `make regression`; `test_memory` checks the port's cost (§3.4). First run 2026-11-27: both PASS.
