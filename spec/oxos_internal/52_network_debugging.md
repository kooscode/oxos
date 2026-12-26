# 52. Debugging over the network: any modchip, a debug name, F5 from VS Code, and the debug dashboard

Status: **implemented 2026-11-28: phases 1, 2 and 3** (§11): the network transport in `oxos_gdb.xos` with mDNS, and the card shared with XDK titles (Halo 2
debugged over the LAN on a 1.4 and a 1.6 while online); phases 2b and 4–6 are proposals. OXOS's own design. It builds the network part of spec 41 (§3, choice
1) on the GDB debugger of spec 51 (§4.2). User, 2026-11-28: full debugging over the LAN "like the XDK does"; the debug name in the debugger's settings with a
clever default; a debug dashboard with FTP that lists the development titles and launches and deletes them; F5 in VS Code sends the title and its assets and
starts it; "nobody MUST have a Modxo ... all debugging, launching etc. happens through the debugger's network extension"; the Modxo stays for serial-level
kernel debugging; "a network based debugger that is compatible with existing titles ... even if halo is using the network card". Ease of use for the developer
decides over what is easier to build (user, 2026-11-28).

How a debug kit does it (the XDK debug kernel and its debug monitor `xbdm.dll`, 1.0.4400.1) and what titles' network libraries expect from it are in
spec/stock/31; §2 summarises what this design rests on.


## 1. What the developer gets
| Step | How |
|---|---|
| **Set up** | any modchip that boots OXOS; `oxos_gdb.xos` turned on in `oxos_extensions.ini`; the console's debug name is shown on the debug dashboard (§8) |
| **Connect** | VS Code (or gdb, CLion, IDA, Ghidra) connects to `NAME.local:2159`: no bridge, no Python, no serial cable on the PC |
| **F5** | VS Code builds the title, copies the changed files to `E:\oxos_dev\<title>\` over the debugger's connection, starts the title and stops at `main` or the first breakpoint (§7) |
| **Debug** | everything spec 51 does over serial today: breakpoints, steps, watchpoints, threads, memory, memory search, the kernel's and extensions' symbols, the console followed from one title into the next, `run` / `monitor launch` |
| **Log** | the kernel's log and the title's `DbgPrint` / `OutputDebugString` in VS Code's debug console (§4.4) |
| **Crash** | a crash stops in the debugger; after a bug check gdb can still connect and look (§4.3) |
| **On the console** | the debug dashboard: the development titles (launch, delete), the debug name, a static IP or DHCP, FTP (§8) |

What still needs a serial line (a Modxo, or a SuperIO on the LPC header): §9.

## 2. How a debug kit shares the network card (the reference)
- **One owner for the whole boot.** The debug monitor has its own complete driver for the network card and its own TCP/IP stack, started before the title.
  The debug kernel has no network driver of its own.
- **Titles step aside on their own.** When its driver runs, the monitor publishes a frame-level interface in the processor block, `KPRCB` +0x24C (OXOS's
  `DmEnetFunc`, `kernel/src/core/core.h`), with the signature 0x58424436 at +4 and the title's MAC at +8. The network library every XDK title links in reads
  that slot when it starts its network: set, it writes no register of the card (no reset, no rings, no interrupt) and sends and receives whole Ethernet
  frames through the interface; empty (a retail console), it drives the card itself.
- **Two MAC addresses on one card.** The title gets the factory MAC with bit 0 of its last byte clear; the monitor uses the same address with that bit set.
  Received frames go to the owner of their destination MAC, broadcasts to both. Each side has its own IP address (its own DHCP lease, or the monitor's static
  IP).
- **The interface is version 2 for later titles:** signature 0x58424436 at +4, version word 0x58424456 at +8, version 2 at +0xC, nine `thiscall` methods
  (spec/stock/31 §4); titles built with XDK 4721 and later use it, Halo 2 among them; 3911 and 4361 titles ask for the card back (method 0) and drive it
  themselves.

- **Nothing is enforced.** No register trapping, no page protection, no virtualisation: a title with its own card driver would reset the monitor's card
  under it.
- **The processor never stops.** The monitor stops only title threads, at passive level; interrupts, DPCs and its own server thread keep the connection up.
- **Protocol:** text commands over TCP port 731, notifications on TCP connections from the console back to the PC, discovery by name over UDP 731.
- **A title switch reloads the monitor** from the disk; the console connects back to the PC and says `hello`.

## 3. The design
### 3.1 Who owns the network card
The network transport (§4) owns the card during every launch it runs in (`oxos_gdb.xos` enabled, `transport = network` or `both`): it sets the card up at the
launch's start, before the title, and stops it at the launch's end; a title never programs it unless it brings its own driver (§6.3). Its two addresses are
the reference's: the **debug MAC** (factory MAC, last byte bit 0 set) for the debugger, the **title MAC** (bit 0 clear) for titles. Otherwise OXOS is as
before and `DmEnetFunc` stays 0.
- **The card takes every frame; the stack routes them.** The station address register holds the title MAC; the multicast filter keeps nxdk's setting (address
  1, mask 0), which matches every frame, and the stack keeps frames to the title MAC for the title, frames to the debug MAC for itself, broadcasts and
  multicasts for both, and drops the rest (`shared/network/ip.cpp` `FrameReceived`). The reference's set-up (the debug MAC in the multicast filter with a full
  mask) kept multicast out, so mDNS (§4.1) never arrived, and the promiscuous bit (0x80) stopped all reception on a 1.4 console (2026-11-28).
- `PhyInitialize` runs at the transport's start (the stock routine, with the 1.6's vendor register fix): a title sharing the card never calls it, but needs
  `PhyGetLinkState` to report the link (spec/stock/31 §6).
- **The rings go in before the engine starts** (`shared/network/network_card.h` `ProgramCard`, 2026-11-30). After the card's reset (TxRxControl 0x14, then
  0x04) the receive and transmit ring addresses (0x104, 0x100) and the ring sizes (0x108) are written, then the descriptor engine is started (TxRxControl bit
  1, waiting for 0x130 bit 31), as forcedeth does. Without a link the card is reset again (`ResetCard`) and the caller may free the rings.
  - **Seen with:** the 1.6 console after a power-off of minutes, the boot video on: the console froze hard (no clock interrupt, no debugger) about a second
    into loading the title after the first quick reboot, every time (18 of 18 cold boots; none after a 3 s power-off, none with `oxos_gdb.xos` off). The
    transport cannot start at a cold boot (no kept memory below 0x61000 is free then), so it first started the card at that quick reboot. The old order
    started the engine while the ring addresses still held the reset's 0. Read back after the start on the boot that froze, the card's copy of its current
    receive descriptor (0x12C, 0x130) was 0xFFFFFFFF, 0xFFFFFFFF: a descriptor taken from physical address 0, which nothing writes. On the boot that passed it
    was the ring's first entry (its buffer, 0x80000800). The first frame received then went to address 0xFFFFFFFF.
  - **Checked:** the 1.6, cold boots (5 minutes off): 3 of 3 into a title that quick-reboots at once, then the dashboard; 3 of 3 with the boot video played
    to its end, then the dashboard. xemu: `test_extensions`, `test_upload`, `test_gdb_extension`, `test_gdb_network`.

### 3.2 Where it lives
Inside `oxos_gdb.xos` (user, 2026-11-28: one extension, chosen with `transport`; its code costs about 3 pages even with `transport = serial`): the network
transport (`shared/gdb_stub/network_transport.cpp`) on the kernel's own network stack (`shared/network/`, the File Manager's, moved there for it), registered
with the debug port as an `OXOS_DEBUG_TRANSPORT` (spec 51 §4), with no change to the stub. Extensions are loaded again at every launch (spec 34 §1); what must
outlive a launch (the TCP connection's state, the DHCP lease, the ARP cache, the frame interface's client) is kept in the extension's state page, which
survives quick reboots.

### 3.3 Settings: `C:\OXOS\extensions\oxos_gdb.ini`
The debugger's own settings file (spec 51 §3) gets the network:
```ini
transport = both           ; how gdb reaches the console: both (the default; gdb on whichever connects), network, or serial
name      = oxos-gdb       ; the console's debug name on the LAN: NAME.local
static_ip =                ; empty: DHCP. A.B.C.D[/BITS] [gateway G] for a fixed address
port      = 2159           ; the TCP port gdb connects to
```
- **The default name** is `oxos-gdb` (user, 2026-11-28; first the MAC address's last 3 bytes, `oxos-9eccb7`): one name for every console, so with several on
  one network each gets its own `name`. Letters, digits and `-` (up to 63); a trailing `.local` is taken off (mDNS adds it).
- `transport` decides which transports the debugger uses (spec 51 §4): `serial` is today's behaviour (no network driver loaded, the title keeps the card),
  `network` loads the network transport and leaves the serial port to the log, `both` listens on both and talks over the one gdb connected on. Default:
  `both` (user, 2026-11-28; also when the setting is missing).
- The debug dashboard (§8) shows and changes `transport`, `name` and `static_ip`.

## 4. The network transport
### 4.1 The connection: TCP, found by name
- **gdb connects straight to the console** over TCP (`target extended-remote NAME.local:2159`): every gdb client works without anything installed on the PC.
  Chosen over UDP plus a PC bridge for the developer's ease of use (user, 2026-11-28).
- **mDNS:** the console answers A and ANY queries for `NAME.local` (UDP 5353, multicast 224.0.0.251, and one-shot queries from other ports by unicast, with
  their id; IP TTL 255; `shared/network/mdns.cpp`), so no one types an address. Windows 10 and later, macOS and Linux resolve `.local` names (Linux with mDNS
  on in systemd-resolved or avahi). The kernel's File Manager answers as `OXOS.local` the same way.

- **The stack:** the kernel's own (`shared/network/`, moved there from `kernel/src/network/` for this): ARP, IPv4, ICMP echo, UDP (DHCP with the debug name as
  host name, mDNS), TCP (two connection slots: a new connection from gdb replaces the old one, for a gdb started again on the PC). No fragmentation, no IP
  options, no idle time-out on gdb's connection.
- **gdb's end** (2026-11-29): gdb's FIN (it detached, quit or was killed) closes the debugger's side as soon as everything gdb sent has been read, so no
  connection stays half open, and the debugger's ATTACHED bit (spec 51 §3.5) clears at once.
- **A connection that ends without a detach is one** (2026-12-07, `oxos_gdb` 1.2.1): closed, reset, or replaced by a new one (gdb killed during `continue`,
  a tool that gave up on an error and reset its socket). Until then only `D`, `k` and `vKill` detached, and the session in the state page kept `Attached`,
  "waiting for a stop" and gdb's breakpoints across launches: the next title stopped at its library stop or at a breakpoint and waited for a gdb that was
  gone, until any new connection let it go on (XODK, on the 1.6: a long black screen before a title's first frame, a title frozen at a `printf`). The
  transport now tells the stub (`EndClient`, only a flag), which detaches as at `D` at the next safe point: a trap (a breakpoint the detach takes out runs its
  own instruction), the title-loaded event, an exception or bug check stop, and a stop waiting for gdb's next packet (which then resumes; a stop that holds the
  title for gdb, at its start or after a bug check, waits on for the next gdb). A launch that finds gdb's connection gone does the same. Over the serial port
  only a detach counts (the bridge's port stays open between gdb sessions); with `transport = both`, a network connection's end counts only while gdb last
  talked over the network (kept across launches).

### 4.2 The stop model: all-stop, polled
gdb stops the whole console, as over serial (spec 51 §4: a transport works with interrupts off, at any IRQL, from a trap). The transport drives the card
**polled** (`shared/gdb_stub/network_transport.cpp`): bytes the stub writes wait in an 8 KB buffer (a whole reply; 512 bytes until 2026-12-07) and go to TCP
at the next read, which sends them in full segments, so a packet is not one segment per byte. While stopped a byte goes into the buffer without the stack
(the connection is looked up at the next push), and binary `x` reads halve what a screenshot sends (spec 51 §6).
- **While gdb has the target stopped** (`gdb_stub::IsStopped`), `ReadByte` polls the card itself; a title's frames are dropped then (the title is frozen).
- **While the title runs**, the clock tick's break-in check (`PollBreakIn`, every millisecond) only queues the extension's DPC; the DPC polls the card at
  DISPATCH_LEVEL (`network_transport::Service`), where the title's frames may reach its callbacks (§6.1). A busy flag keeps the clock tick out of the stack
  while the stub's own code or a title's call is inside it.
- **Break-in:** a Ctrl-C from gdb arrives in the receive ring; the DPC takes it into TCP's buffer and the next clock tick's check finds it, as on serial.
- **Writes never wait while the title runs** (2026-12-07): only debug text goes out then (`O` packets, while gdb waits for a stop). A write waits for room
  in TCP's send buffer (up to 2 s, polling for gdb's acknowledgements) only while stopped; while the title runs, the text that does not fit the 8 KB buffer
  now is dropped whole (the stub asks for the room first), so a gdb that does not read never holds the title up. Until then each byte waited 2 s.

### 4.3 After a bug check
The bug check path calls the debugger's `WaitAfterBugCheck` with interrupts off (spec 51 §2.2). The polled transport keeps working there: gdb can connect to a
crashed console over the network and read its memory, threads and registers. (The reference's network dies with a bug check; only its serial debugger
survives one.)

### 4.5 Discovery: UDP 2161 (2026-11-29)
For PCs that cannot resolve `NAME.local` (no mDNS on the PC) and for tools that list consoles (XODK's VS Code extension), the debugger answers a query:
- **Query:** the datagram `OXOS-GDB?` (a trailing CR or LF is allowed) to UDP 2161, to 255.255.255.255 or to the debug address. The same port as the FTP
  server's and XODK Dash's discovery (`OXOS?`, `XODK?`): each answers only its own query from its own address, so one broadcast per query to one port
  finds them all.
- **Answer:** one line of ASCII to the sender's address and port, from port 2161:
  `oxos_gdb name=NAME ip=A.B.C.D mac=XX:XX:XX:XX:XX:XX port=2159 transport=network|both|serial attached=0|1 peer=A.B.C.D|serial| waiting=0|1 held=0|1
  ram_mb=64|128 kernel=VERSION video=MODE video_aspect=16:9|4:3 widescreen_setting=on|off title_id=4D530064 title_name=Halo%202 title=PATH`.
  `mac` is the debugger's (the console's with bit 0 of its last byte set), `attached` the ATTACHED bit and `waiting` the WAIT_FOR_GDB bit of spec 51 §3.5
  (the setting: `wait_for_gdb`, or `monitor wait`), `kernel` `oxos_kernel_version()`. `peer` (2026-12-07) is the attached gdb's address, `serial` when it
  talks over the serial port, empty while none is attached; `held` (2026-12-07) is 1 while the target is stopped and held for gdb (a title waiting at its
  start for gdb, a bug check), as opposed to the setting; `ram_mb` (2026-12-07) the console's RAM, the end of what a screenshot may read (spec 51 §6.3).
  `video` (2026-12-08, `oxos_gdb` 1.2.2, for XODK's console list) is the mode of the kernel's last mode change, read without a stop
  (`AvSendTVEncoderOption` 0x0D, the mode word, spec/stock/17 §2): `480i` (525-line SD), `576i` (625-line SD), `480p`, `720p`, `1080i` (HD class, encoder
  row 1, 2, 3), `vga`, or `off` (no mode set); `video_aspect` the same as `monitor display`'s `aspect` (the widescreen bit 28, and 720p and 1080i always
  16:9); both left out for a mode word no reference title sends, and `video_aspect` with `video=off`. `widescreen_setting` the console's widescreen
  setting, as `monitor display` reports it (spec 51 §6.3), which widescreen titles follow at 480p without saying so in the mode word. They come before
  `title_id`. A
  tool's own `monitor info` over gdb's protocol finds itself attached (its packets attach it). `title_id` (8 hex digits) and `title_name` come from the running title's XBE certificate (the title-loaded event; the
  name as plain text, a character outside ASCII as `?`), both empty before this launch's title is loaded; `title_name` is percent-encoded (a space, `%` and
  anything outside printable ASCII as `%XX`, so `Halo 2` reads `Halo%202`) (2026-11-29, for XODK's console list). `title` comes last and runs to the
  end of the line, spaces included: the running title's XBE as the kernel loaded it (the same event), empty before this launch's title is loaded; the
  title gdb debugs (`monitor title`) may be another one (2026-12-01, for XODK's console list).
- **Only while the network transport runs** (`transport = network` or `both`, the card set up, an address). Serial only, or a title that took the card
  (§6.3): no answer. Over the serial port the same line comes from gdb's protocol instead: `monitor info` (spec 51 §6.3; `transport=serial` and an empty
  `ip` when the network transport does not run). Answered from the network's DPC, as mDNS is: nothing else polls, and a title's frames on the shared card are untouched.
- **Later:** a DNS-SD service (`_oxos-gdb._tcp`, these facts as TXT records) for tools that browse mDNS.
- **Checked by** `test_gdb_network` (through xemu's UDP port forward: the answer's name, port, transport and kernel).

### 4.6 The debug text, read without stopping the console (2026-12-07)
Every line that reaches the debugger (titles' `DbgPrint` and `OutputDebugString`, extensions' `oxos_log`, a `SERIAL=1` kernel's own lines) also goes into a
16 KB ring in `oxos_gdb` (`kernel/extensions/oxos_gdb/debug_text.cpp`), numbered by its bytes' position since the cold boot (kept in the state page, so a
PC's position stays valid across launches). A PC reads it on the discovery port, with nothing stopped and nothing sent unless it asks (for XODK's
`xodk log`, polling every 100-200 ms):
- **Query:** `OXOS-LOG? N` (N decimal: the position to read from; a trailing CR or LF is allowed) to UDP 2161, at the debug address. `OXOS-LOG?` alone
  asks for the position only.
- **Answer:** the line `OXOS-LOG from=F next=X dropped=D`, a LF, then the text from position F up to X (raw bytes, as printed: lines may be cut between
  answers), at most one datagram (1464 bytes with the line). The PC asks again with `X`. F is N while the ring still holds N; older text is gone: F is the
  oldest kept and D = F - N bytes were lost (a ring overrun, or text from an earlier launch beyond the 2 KB carried over). N past the end (the
  console booted again since): F is the oldest kept, D 0. With `OXOS-LOG?` alone F = X = the end, no text.
- **What is kept:** from the extension's start at each launch, and the last 2 KB of the launch before it (2026-12-18): the ring itself does not outlive a
  launch, so the extension copies its end into the state page when the launch ends and starts the next ring with it, at the same positions. A title's last
  lines before it exits are read during the next launch; their marks (§4.14) are not carried. The serial log and gdb's `O` packets still get every line
  as before.
- **Checked by** `test_gdb_network`: the title's rounds read this way while it runs on without gdb.

### 4.7 Remote pads: `OXOS-PAD` (2026-12-08)
A PC presses a pad's buttons on the console with nothing stopped (spec 50 §8.4: `oxos_usb` turns them into a pad the title reads):
- **Query** to UDP 2161 at the debug address: `OXOS-PAD port=N [off] [buttons=NAME+NAME...] [NAME=0-255 ...] [STICK=-32768-32767 ...]`, the words in
  any order, the names in any case. `port` 1-4 (the player); `buttons` presses fully any of `up down left right start back ls rs a b x y black white lt
  rt`; `a b x y black white lt rt` with a value give an analog button's pressure; `lx ly rx ry` the sticks (up positive, as the original pad's report).
  Anything not given is released or centred. `off` unplugs the player's remote pad at once.
- **Answer:** `OXOS-PAD port=N ok` (or `off`); `OXOS-PAD error bad request`, `OXOS-PAD error port=1-4 missing`, `OXOS-PAD port=N error oxos_usb is not
  running`.
- **State, not events:** each request is the pad's whole state; a PC sends it again to hold it (every 50 ms), and a pad with no request for 5 s unplugs.
  A press is a state with the button, then one without it. A new remote pad is a new controller to the title: plug it in with a neutral state 2 s before
  the first press (spec 50 §8.4).

### 4.8 Sampling profiler: `OXOS-SAMPLE`, `OXOS-SAMPLES?` (2026-12-14, `oxos_gdb` 1.2.3)
Statistical PC sampling for XODK's profiler (`xodk profile`; user, 2026-12-14). Samples are taken in the clock interrupt and read by the host over UDP
while the title runs; the target is never stopped and no gdb session is required (`kernel/extensions/oxos_gdb/cpu_sampler.cpp`).
- **Rate:** the 1 ms clock interrupt (the debug port's `PollBreakIn`, spec 51 §2.2) takes a sample every N ticks, N = round(1000 / HZ): 1000 Hz maximum,
  300 Hz requested gives 333 Hz. Higher rates would require reprogramming the system timer.
- **Sample:** interrupted eip; esp (end of the interrupt frame: all code runs in ring 0 on its own stack); ebp (from the IRQ entry's saved registers,
  spec 51 §2.2); current thread; IRQL; TSC; WORDS stack words from esp up, bounded by present pages. The host unwinds from these with frame pointers or
  the title's unwind tables.
- **Stack scan** (`scan=N code=START-END [depth=KB]`; user, 2026-12-14, chosen over frame pointers, which cost XODK titles 4-7 % CPU): the dense words
  do not reach frames below functions that reserve kilobytes of stack. The scan continues from esp + 4 × WORDS to the thread's stack top (FS:4, as titles
  read it: below the FX save area), capped at `depth=` KB from esp (16-64, default 16), and keeps {offset from esp in words, value} entries, at most N;
  further matches are counted only. No scan when esp is outside the current thread's stack (a DPC stack, spec 51) or misaligned; a non-present page ends
  it. Without `scan`, records are unchanged.
- **Selection** (user, 2026-12-15, from a 3D title's raw captures and the host walker's stop report):

| Kept | Rule | Reason |
|---|---|---|
| Return-address candidates | value in the title's .text (`code=`, supplied by the host) or in the kernel image | the return address at CFA-4 of every frame |
| ... kernel image | only before the first title-code match | live kernel frames lie between esp and the title's frames; deeper kernel addresses were stale (99.6 % of those kept, ~26 slots per sample) |
| Saved-EBP candidates | an upward stack pointer (above its slot, below the stack top) in the word just below a return-address candidate | a function that pushes ebp first saves it at CFA-8; the walker needs it for frames whose CFA is EBP-based. Other stack pointers point to locals: they filled 47 % of 160 slots |
| Priority | return addresses fill the slots from the front, saved EBPs from the back; with every slot taken a return address evicts the latest saved EBP | |
| Order | the return-address run, then the saved-EBP run, each ascending by offset | the host merges both with the dense words into one sparse stack image |

- **Excluded:** ticks in the debugger's own image (network DPC, stub), counted as `skipped`; in `title` mode (default), idle-thread ticks, counted as
  `idle`.
- **Ring buffer:** 256 KB (64 pages), allocated from title memory only while sampling is enabled (user, 2026-12-14): at extension start if sampling is
  enabled (before the title claims memory), otherwise by the run loop within 1 ms of `start`. On allocation failure the state is `no_memory` and the run
  loop retries every second. After `stop` the ring is freed once the host has read the last sample, or after 5 s; it is always freed at title exit.
  Settings and the sample sequence number live in the state page: a title launched with sampling enabled is sampled from its first tick, and host read
  positions stay valid across launches. When full, the oldest sample is overwritten; a host that falls behind sees `dropped=`.
- **Control:** `monitor sample ARGS` (gdb, target stopped) or `OXOS-SAMPLE ARGS` to UDP 2161 at the debug address. Both reply with one status line.

| ARGS | Effect |
|---|---|
| `start HZ [WORDS] [title\|all] [scan=N code=START-END [depth=KB]] [pmc] [gpu]` | Enable from the next tick. HZ 1-1000; WORDS 0-128 (default 32); `all` also keeps idle-thread samples; `scan=N` (1-200) with `code=START-END` (hex, optional `0x`) enables the stack scan, `depth=KB` (16-64, default 16) sets its depth. Options after WORDS in any order. Maximum record size 1360 bytes (32 + 4 × WORDS + 6 × N with the scan). Clears the ring (sequence numbers continue) and resets the counters |
| `stop` | Disable; samples in the ring stay readable |
| `info`, or none | Status line only |

- **Status line:** `OXOS-SAMPLE STATE hz=H words=W mode=title|all size=S ring=USED/CAPACITY next=N taken=T idle=I skipped=K missed=M tsc_khz=733333
  cycles=C`, plus ` scan=N code=START-END depth=KB` (8 hex digits each) with the scan enabled. STATE: `on`; `starting` (ring not yet allocated: a `start` from a
  stopped gdb allocates it once the title resumes); `no_memory`; `off`. S: fixed record size, 28 + 4 × W bytes, +4 with the scan, +8 with `pmc`, +8 with `gpu` (§4.11, §4.17). CAPACITY = 256 KB /
  (S + 6 × N): 1680 records at 32 words, 546 at 16 words with `scan=64`. N: next sequence number. T, I, K, M since `start`: samples kept, idle ticks
  discarded, ticks in debugger code, samples due while no ring was allocated. `tsc_khz`: TSC rate (733 MHz). C: sampling overhead per kept sample in CPU
  cycles, moving average over ~16 samples. Errors: `OXOS-SAMPLE error hz 1-1000`, `OXOS-SAMPLE error words 0-128`, `OXOS-SAMPLE error scan 1-200`,
  `OXOS-SAMPLE error record size over 1360 bytes (32 + 4 x WORDS + 6 x N)`, `OXOS-SAMPLE error depth 16-64`, `OXOS-SAMPLE error usage: start HZ
  [WORDS] [title|all] [scan=N code=START-END [depth=KB]], stop, info` (also for `scan=` without `code=` and the reverse, and `depth=` without `scan=`).
- **Readout:** `OXOS-SAMPLES? N` (N decimal; omitted: position only) returns `OXOS-SAMPLES from=F next=X dropped=D size=S` (+ ` scan=N` with the scan),
  LF, then records F to X - 1, as many as fit one datagram (1464 bytes including the header: 9 records at 32 words, 2 at 128). Without the scan records
  are S bytes; with it each is S + 6 × K bytes, K its entry count. F and D as for `OXOS-LOG?` (§4.6). The host continues from X. At 1000 Hz that is
  ~110 requests/s at 32 words and ~500/s at 128 words: keep several requests in flight.
- **Record layout** (little-endian):

| Offset | Bytes | Field |
|---|---|---|
| 0 | 8 | TSC (`rdtsc`) |
| 8 | 4 | eip |
| 12 | 4 | esp: address of the first stack word |
| 16 | 4 | ebp |
| 20 | 4 | current thread (KTHREAD address) |
| 24 | 1 | context: 0 title (eip < 0x80000000), 1 kernel image, 2 idle thread, 3 other (an extension, the kernel modules) |
| 25 | 1 | IRQL |
| 26 | 1 | stack words copied: fewer than W where present pages end |
| 27 | 1 | scan flags: 1 truncated (depth limit or non-present page), 2 esp not on the current thread's stack (not scanned); 0 without the scan |
| 28 | 4 × W | stack words at esp, esp + 4, ...; zero beyond those copied |
| 28 + 4 × W | 2 | scan: entries kept, K ≤ N |
| 30 + 4 × W | 2 | scan: matches beyond N, not kept |
| 32 + 4 × W | 6 × K | scan: return-address entries, then saved-EBP entries, each run in ascending offset order: offset from esp in words (u16), value (u32) |

- **Overhead:** disabled, one compare per tick. Enabled, one record copy per sample (156 bytes at 32 words) and the 64-page ring. The scan reads every
  word from the end of the dense words to the stack top (a few KB on a typical title thread: ~1000 words) with three range compares per word, checks page
  presence once per page, and stops at the depth limit (16 KB, 4096 words, by default; at most 64 KB); it runs with interrupts disabled, so its cost
  adds to interrupt latency and grows with `depth=`. Measured on the 1.4
  (`cycles=`): XODK Dash, `scan=160`, ~180 matches per sample: 11 100 cycles (15 µs) against 870 without the scan, ~1 % CPU at 1000 Hz in `title` mode.
  An XODK 3D title whose main reserves 3.6 KB of stack: 21 200 cycles (29 µs), ~2 % CPU; 96.5 % of main-thread stacks unwind to the thread entry point
  (7 % with 64 dense words and no scan).
- **Tests** (`test_gdb_network`): started from gdb before it detaches; read while the title runs (each reply at the requested position or `dropped=`
  ahead; TSC monotonic; idle samples present in `all` mode); restarted over UDP with 8 words in `title` mode (idle ticks counted, not kept); stack scan
  of the test title's busy loop, 4 calls deep with 256-byte frames (every title sample holds a return address into .text and a saved frame pointer,
  return-address run then saved-EBP run (each just below a return address), each ascending past the dense words; with `scan=2` at least 90 % of title
  samples keep 2 return addresses and the rest is counted; rejected: `scan=` without `code=`, N = 201, a record over 1360 bytes, `depth=8`, `depth=`
  without `scan=`); stopped (remaining samples read, ring freed).

### 4.9 Feature probe: `OXOS-FEATURES?` (2026-12-16)
A PC finds out what the loaded debugger can do before it uses a newer query or option (`kernel/extensions/oxos_gdb/oxos_gdb.cpp` `AnswerFeatures`):
- **Query:** `OXOS-FEATURES?` (a trailing CR or LF is allowed) to UDP 2161, like `OXOS-GDB?`. Only while the network transport runs (§4.5).
- **Answer:** one line of `key=value` tokens, single spaces between them, no LF. A 1.2.3 build on a kernel with API 1.4.1 answers
  `OXOS-FEATURES gdb=1.2.3 sample=2 mem=2 pmc=1 threads=1 switch=1 logtimes=1 memory=1 nv2a=1 gpusample=1 tsc_khz=733333` (on a machine without counters
  `pmc=0`; on a kernel without the switch hook `switch=0`; `irqs` is absent: §4.15). `gdb` is the extension's version (`OXOS_DEFINE_EXTENSION`; its last
  digit only, once per release), `sample` the sampler contract revision (2: §4.8 with `pmc`, §4.11), `mem` the memory-access revision (2: §4.10), `pmc` the
  counters revision (1: §4.11; `0` when the probe finds no counters, as in xemu), `threads` the thread-list revision (1: §4.12), `switch` the switch-record
  revision (1: §4.13), `logtimes` the log-mark revision (1: §4.14), `memory` the memory-line revision (1: §4.15), `nv2a` the GPU register snapshot revision
  (1: §4.16), `gpusample` the sampler's GPU-field revision (1: §4.17), `tsc_khz` the nominal TSC rate as in `OXOS-SAMPLE info` (733333: the 733 MHz core
  clock). A feature is tested by its key (or its revision), not by the extension's version.
- **Rules:** readers parse the tokens in any order and ignore keys they do not know; new keys are added at the end (before `tsc_khz`), each in the same change
  that adds the feature it names. A key that is absent means the feature is not there; `0` means the feature is compiled in but cannot work on this console
  or kernel (the counters on a machine without them, the switch records on a kernel without the hook). A revision number goes up only when an answer changes
  in a way an older reader would misparse; an optional token at the end of another answer does not raise it. No answer after three tries: the debugger is older
  than 1.2.3; a PC then probes `OXOS-SAMPLE info` (`sample=1` if it answers).
- **Checked by** `test_gdb_network`: the line answers with the extension list's version and the keys above (xemu: `pmc=0`, `switch=1`); `OXOS-GDB?` is
  unchanged.

### 4.10 Non-stop memory access: `OXOS-MEM?`, `OXOS-MEMW` (2026-12-16)
A PC reads the title's memory (its state block, event ring, names, pictures) and writes one word of it (the recorder's request word) while the title runs,
with no gdb session and nothing stopped (`kernel/extensions/oxos_gdb/memory_read.cpp`; for XODK's profiler):
- **Query:** `OXOS-MEM? ADDRESS LENGTH` to UDP 2161 at the debug address, only while the network transport runs (§4.5). ADDRESS: hex, optional `0x`, at most 8
  digits; LENGTH: decimal 1 to 1,400, one to 1,400 bytes. Trailing CR/LF ignored.
- **Answer:** the line `OXOS-MEM at=AAAAAAAA len=N tsc=TTTTTTTTTTTTTTTT`, a LF, then the N bytes as they are (no NUL): at most 1,451 bytes (51 for the longest
  header, 1,400 bytes). Lowercase hex; `at` the address asked; `tsc` the 64-bit time-stamp counter (high word then low word) read just before the copy. N may be
  less than asked: the copy stops at the first page that fails the test below; `len=0` is a valid answer. Errors (no LF): `OXOS-MEM error usage: OXOS-MEM?
  ADDRESS LENGTH` (malformed, missing or extra tokens, bad address), `OXOS-MEM error length 1-1400`.
- **Where it may read:** the same test as gdb's memory reads (`shared/gdb_stub/gdb_stub.cpp` `IsAccessible`, the check gdb's `m` uses), so a read cannot touch
  what gdb may not: the address at least 0x1000; below 0xFD000000 (the NV2A, MCPX and flash registers are refused: reads there can have side effects); in
  the GPU's view of RAM (0xF0000000-0xF7FFFFFF) only below the console's RAM (64 or 128 MB: past it a read never completes); and the page present in the page
  tables (`Port->IsAddressValid`). Title memory, the kernel image, the 0x80000000+physical mapping of RAM and RAM through the GPU's view are readable; the
  first page, the I/O registers and the GPU's view past the RAM are not. The test is per page; each page that passes once is copied in one `memcpy` to its
  end, not byte by byte through the stub's fault recovery: the network DPC runs at dispatch level (and, queued from the clock tick's break-in poll, inside
  that interrupt), so no title thread runs while it copies and a page it found present cannot go away.
- **Consistency:** the copy is not atomic against the title (a thread interrupted during the copy resumes after it). A reader that needs a consistent block
  checks it itself: XODK's event ring uses its `sequence` and `check` bytes and reads again (contract C2).
- **Write:** `OXOS-MEMW ADDRESS VALUE`, both hex (optional `0x`, at most 8 digits), writes one aligned 32-bit word below 0x80000000 with interrupts off, and
  answers `OXOS-MEMW at=AAAAAAAA old=XXXXXXXX new=XXXXXXXX` (no LF): the word before the write and as read back after it. The page must be present and
  writable by the processor's page tables: the page directory's and page table's write bits set (or a large page in the directory; read at 0xC0300000 and
  0xC0000000 + address >> 10, as the kernel's own page-table code does). It does not switch CR0.WP off: unlike the stub's writes, a read-only page is
  refused, not written. A section's first or last page can be writable where the XBE loader shares it with another section. Errors (no LF): `OXOS-MEMW error
  usage: OXOS-MEMW ADDRESS VALUE`, `OXOS-MEMW error not an aligned writable word below 0x80000000` (misaligned, 0x80000000 or above, not present, or
  read-only).
- **Cost and safe rate** (measured on the Conexant debug kit: 1.4, 128 MB, 733 MHz, XODK Dash running; `QueryReceived` entry through the frame queued in
  `SendIp` for a 1,400-byte `OXOS-MEM?` read of the title's XBE header, 256-query windows, all replies received):

| Rate | Cycles per query, average | Max | Time per query | CPU time |
|---|---|---|---|---|
| 20 queries/s | 13,600-27,300 (caches cold between queries) | 31,300 | 18.5-37 µs | 0.07 % |
| 200 queries/s | 16,600 | 26,100 | 22.6 µs | 0.45 % |
| 1,000 queries/s | 12,750 | 23,000 | 17.4 µs | 1.7 % (peak 3 %) |

  The DPC is queued from the clock tick's break-in poll and delivered at once inside the clock interrupt when the interrupted code is below dispatch level,
  so each query delays the interrupted title thread by its own cycles: at 60 frames/s, 0.33 queries a frame add ~12 µs to a frame's time at 20 queries/s,
  3.3 add ~75 µs at 200/s and 16.7 add ~290 µs (1.7 % of a 16.7 ms frame) at 1,000/s. **Recommended ceiling: 1,000 queries/s sustained** (the worst case
  is a 1,400-byte read; a shorter read costs no more), about 20/s for a live monitor that reads only a state block and frame summaries. The host stays
  under it and leaves a few events behind `written` (contract C2).
- **Checked by** `test_gdb_network` (in xemu): 1,400 bytes at the title's XBE header equal gdb's read of the title while stopped; a second read's TSC is later;
  the kernel image at 0x80010000 and the RAM through the GPU's view (0xF0000000 + 0x10000 equals 0x80010000); `len=0` for 0, 0xFFF, 0xFD000000 and
  0xF4000000; 16 of 32 bytes at 0xF3FFFFF0 (the 64 MB RAM's end through the GPU's view); bad address, length 0, length 1401 and missing length rejected;
  `OXOS-MEMW` writes a title word and reads it back, restores it, and refuses a read-only `.text` page (the page after a section's first), the kernel space,
  a misaligned address, an absent page and malformed input. On the console: `OXOS-FEATURES?` reports `mem=2` and the reads above answer.

### 4.11 Pentium III performance counters: `OXOS-PMC`, the sampler's `pmc` option (2026-12-16)
The processor's two general-purpose performance counters for XODK's profiler (`kernel/extensions/oxos_gdb/performance_counters.cpp`, `cpu_sampler.cpp`). Only
this extension writes the select registers.
- **Registers:** event-select MSRs 0x186 and 0x187 (`IA32_PERFEVTSEL0/1`), counters 0xC1 and 0xC2 (`IA32_PERFCTR0/1`, 40 bits). Select bits: 0-7 event, 8-15
  unit mask, 16 count in user mode, 17 in ring 0, 18 edge, 19 pin control, 20 interrupt on overflow, 22 enable (in select 0 it enables both counters), 23
  invert, 24-31 counter mask. All code runs in ring 0, so bit 17 must be set for anything to count.
- **Probe:** at extension start, write 0x00430079 (enable, user and ring 0, event 0x79 cycles not halted) to 0x186, read it back and clear it; a machine that
  returns it has the registers. Then zero counter 0, program the select, spin 10,000 TSC cycles, and require counter 0 (read with `rdmsr`) to have advanced.
  Read with `rdmsr`, never `rdpmc`. **In xemu** writing 0x186 does not fault and is ignored: 0x186, 0x187 and 0xC1 read 0, so the probe fails and
  `OXOS-FEATURES?` reports `pmc=0`; a throwaway build that executed `rdpmc` there stopped the boot before the network answered, so OXOS never executes `rdpmc`
  unless the probe passed. **On the Conexant debug kit** the probe passed (`pmc=1`).
- **Command:** `OXOS-PMC set S0 S1` | `OXOS-PMC off` | `OXOS-PMC info` to UDP 2161 (network DPC).
  - `set`: S0/S1 hex select values (optional 0x, at most 8 digits, the whole token). OXOS clears bits 19 and 20 in both, sets bit 22 in select 0 when either is
    non-zero, writes 0 to select 0, zeroes both counters, then writes select 1 and select 0. The masked values live in the extension's state page and are
    programmed again at extension start (counting survives a quick reboot); the extension clears the select registers at its end. `set 0 0` turns counting
    off.
  - `info`: both counters and the TSC, read with interrupts off.
  - **Answer** while on (set or info): `OXOS-PMC on sel0=XXXXXXXX sel1=XXXXXXXX c0=HHHHHHHHLLLLLLLL c1=HHHHHHHHLLLLLLLL tsc=HHHHHHHHLLLLLLLL` (lowercase
    hex; 16 digits, high word then low word, for the 40-bit counters and the TSC; sel0/sel1 after the mask). Off (`off`, or `info` while off): `OXOS-PMC off`.
    No counters on the machine: `OXOS-PMC unsupported`. Errors: `OXOS-PMC error usage: OXOS-PMC set S0 S1 | off | info`.
- **Sampler option:** `OXOS-SAMPLE start HZ [WORDS] [title|all] [scan=N code=START-END [depth=KB]] [pmc]`; refused with `OXOS-SAMPLE error pmc is off` unless
  counting is on. Without `pmc` every byte of every answer is unchanged (and the error text still says `32 + 4 x WORDS + 6 x N`).
  - A sampling tick reads both counters (`rdpmc`, low 32 bits) every time its countdown runs out, before the decisions that skip a record (debugger code, idle,
    no ring), keeping the previous values; each record's delta covers exactly one interval. The first tick since `start` writes deltas 0 with flag 0x08.
  - **Record with `pmc`:** the 28-byte header (§4.8), then `Counter0` and `Counter1` (32-bit deltas, between the previous tick and this one), then the WORDS
    stack words and, with the scan, its head and entries as before. `size=` grows by 8: 36 + 4 x WORDS, +4 with the scan; largest record still 1,360 bytes
    (error text `OXOS-SAMPLE error record size over 1360 bytes (40 + 4 x WORDS + 6 x N)` with `pmc`, `(32 + ...)` without). Flags: 0x04 counters present,
    0x08 first sample since `start` (deltas 0).
  - The `OXOS-SAMPLES` answer header gains ` pmc=1` as its last token, after ` scan=N`: `OXOS-SAMPLES from=F next=X dropped=D size=S[ scan=N][ pmc=1]`.
  - A status line (`start`, `stop`, `info`) ends with ` pmc=on` (after the scan fields) only when the sampler was started with `pmc`; without `pmc` it is
    unchanged (absent = not counting counters; older hosts see byte-identical answers).
  - Meaning: a delta is what happened in the interval that ended at the sample; attributing it to the sampled function is statistical at the interval's
    resolution, and the counters are global, not per thread.
- **Measured on the console** (2.001 s with XODK Dash running, `INST_RETIRED` 0xC0, `CPU_CLK_UNHALTED` 0x79): 713,420,799 instructions against
  1,467,406,343 cycles and the same TSC count: instructions per cycle 0.486, core cycles per TSC 1.000. With `pmc`, `cycles=` at 0 words was 860-929 against
  863-950 without: the two `rdpmc` reads add nothing measurable to the moving average. Counter 1 read ~733,670 cycles per millisecond (the 733 MHz core).
- **Checked by** `test_gdb_network` (xemu): `pmc=0`, `OXOS-PMC set/off/info` answer `unsupported`, `start ... pmc` is refused, the sampler's answers without
  `pmc` are unchanged. On the console: the probe, the mask, the IPC figures and the sample records above.

### 4.12 Thread list: `OXOS-THREADS?` (2026-12-16)
Each running thread's record for XODK's profiler (`kernel/extensions/oxos_gdb/thread_list.cpp`), while the title runs and with nothing stopped:
- **Query:** `OXOS-THREADS? [FROM]` to UDP 2161 at the debug address (network DPC), FROM decimal: the index of the first thread wanted, default 0. Trailing
  CR/LF ignored. Malformed FROM: `OXOS-THREADS error usage: OXOS-THREADS? [FROM]`.
- **Answer:** the header line `OXOS-THREADS from=F next=X count=C tsc=TTTTTTTTTTTTTTTT switches=S`, a LF, then C thread lines, each ending with a LF:
  `t=AAAAAAAA[ state=STATE pri=PRI] sw=SW ktime=KTIME wait=WAIT[ start=SSSSSSSS] stack=BBBBBBBB-LLLLLLLL`. `count` is the number of lines in this answer,
  `next` = from + count (the next FROM to ask); FROM at or past the end gives count=0 and next=from. As many lines as fit one datagram (the header's longest
  form, 103 bytes, is reserved; at most 64 threads are listed).
  | Token | Meaning |
  |---|---|
  | `t` | the thread's KTHREAD address (8 lowercase hex digits), the same value as `Thread` in samples |
  | `state`, `pri` | from `DescribeThread`: 0 new, 1 ready, 2 running, 3 standby, 4 ended, 5 waiting; priority signed decimal (both left out if DescribeThread fails) |
  | `sw` | `ContextSwitches`, decimal |
  | `ktime` | `KernelTime` in 1 ms clock ticks (milliseconds), decimal |
  | `wait` | `WaitReason` while state is 5 (waiting), else 0 |
  | `start` | an ETHREAD's `StartAddress` (8 lowercase hex digits); left out for the idle thread (the first line: a bare KTHREAD) and when the field is unreadable |
  | `stack` | `StackBase-StackLimit` (8 lowercase hex digits each) |
- **Where the fields are:** the SDK keeps KTHREAD opaque; the extension reads the stock layout `kernel/src/core/core.h` (which titles' libraries depend on):
  KernelTime 0x18, StackBase 0x1C, StackLimit 0x20, ContextSwitches 0x4C, WaitReason 0x57; ETHREAD StartAddress 0x130 (past KTHREAD's 0x110). The header's
  `switches` total is KPRCB.KeContextSwitches (`kernel/src/core/core.h`: KPCR.PrcbData at FS:0x28, the field at +0x20 = FS:0x48). No resident kernel code.
- **Snapshot:** not atomic against the title; `tsc` is read (`rdtsc`) at its start. The idle thread is first (`ListThreads`).
- **Checked by** `test_gdb_network` (xemu): the idle thread first without `start`, every token well-formed, the test title's two extra threads listed with
  `start=` their start routine, their switches rising between two queries, FROM=1 and FROM past the end. On the console: the list above (XODK Dash).

### 4.13 Thread switches: `OXOS-SWITCH`, `OXOS-SWITCHES?` (2026-12-16)
Every context switch for XODK's profiler (`kernel/extensions/oxos_gdb/thread_switches.cpp`; the kernel hook is spec 51 §2):
- **The hook:** `OXOS_DEBUG_PORT` gains `SetThreadSwitchHook` as its last member (API 1.4.1). `SwapToThread` (`kernel/src/core/scheduler.cpp`) calls the hook,
  when set, just before `KiSwapContext`, after the caller has set the old thread's state; `ForgetExtensionDebugger` and the extension's end clear it. The
  extension installs it only between `start` and `stop`, and checks that the port's `Size` covers the member (on an older kernel `OXOS-SWITCH` answers
  `unsupported` and `OXOS-FEATURES?` reports `switch=0`). The hook runs at dispatch level inside the scheduler and must not wait, allocate or switch threads.
- **Command:** `OXOS-SWITCH start [pmc]` | `OXOS-SWITCH stop` | `OXOS-SWITCH info` to UDP 2161 (network DPC), answered with one status line:
  `OXOS-SWITCH STATE size=S ring=USED/CAP next=N taken=T cycles=C[ pmc=on]`. STATE: `on`; `starting` (ring or hook not in place yet); `no_memory`;
  `off`; `unsupported` (no hook in the kernel). S = 20, or 28 with `pmc`; the ring is 64 KB (3,276 records of 20 bytes, 2,340 of 28). `start` clears the
  ring (sequence numbers continue) and the counters; the run loop allocates the ring (16 pages from title memory) within 1 ms and retries every second after
  a failure, frees it after `stop` once the host has read the last record or after 5 s, and always at title exit. Settings and the sequence number live in
  the state page. `pmc` stores both counters' low words at each switch; refused with `OXOS-SWITCH error pmc is off` unless counting is on (OXOS-PMC). Usage
  error: `OXOS-SWITCH error usage: OXOS-SWITCH start [pmc], stop, info`.
- **Query:** `OXOS-SWITCHES? N` (N decimal; omitted: position only) answers `OXOS-SWITCHES from=F next=X dropped=D size=S`, LF, then whole records F to
  X - 1, as many as fit one datagram (about 68 at 20 bytes); the position rules are those of `OXOS-SAMPLES?` (§4.8).
- **Record** (little-endian), `size=20`, or 28 with `pmc`:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | TSC low word (`rdtsc`) |
| 4 | 4 | TSC high word |
| 8 | 4 | thread switched out (KTHREAD address) |
| 12 | 4 | thread switched in |
| 16 | 1 | state the old thread was left in: 1 ready (preempted or yielded), 5 waiting, 4 ended, 2 running when the old thread is the idle thread |
| 17 | 1 | old thread's wait reason when waiting, else 0 |
| 18 | 1 | old thread's priority (signed) |
| 19 | 1 | new thread's priority (signed) |
| 20 | 4 | with `pmc`: counter 0's low 32 bits at the switch, free-running |
| 24 | 4 | with `pmc`: counter 1's low 32 bits |

  Switches to and from the idle thread are recorded. The old thread's state, wait reason and priority and the new thread's priority are read at their KTHREAD
  offsets (0x2C, 0x57, 0x32); the record is stored with interrupts off (the clock interrupt and the reading DPC touch the ring too).
- **Cost:** measured on the console (XODK Dash, ~800 switches/s): 80-82 cycles per switch (0.11 µs) for a 20-byte record, 209-246 cycles (0.28-0.34 µs)
  with `pmc` (the two `rdpmc` reads add ~130-165 cycles). The kernel hook costs one pointer test per switch; `test_memory` stays at 16,212 pages given to
  the title (the kernel keeps 172).
- **Checked by** `test_gdb_network` (xemu): the test title's two extra threads hand an event back and forth 1,000 times (OXOS-MEMW starts it): 999 event
  records alternate between the two threads with old state 5 and wait reason 6, the switch-in counts agree with `OXOS-THREADS?`' `sw` deltas within a few
  switches, the header's records are whole and their TSC monotonic, `stop` and the ring freed after the last record, `start pmc` refused without counters.
  On the console: records, the `pmc` variant and the cost above.

### 4.14 Log time marks: `OXOS-LOGTIMES?` (2026-12-16)
The debug text ring (§4.6) with times, so kernel, extension and other lines land on the profiler's timeline (`kernel/extensions/oxos_gdb/debug_text.cpp`). XODK
titles get their own log track; this adds the rest.
- **Query:** `OXOS-LOGTIMES? N` to UDP 2161 at the debug address (N decimal: the first mark wanted, in the marks' sequence since the cold boot; omitted:
  position only; trailing CR/LF ignored).
- **Answer:** the line `OXOS-LOGTIMES from=F next=X dropped=D size=12`, a LF, then as many whole 12-byte marks as fit one datagram, from mark F to X - 1. F, X
  and D follow the rules of `OXOS-LOG?` (§4.6), counted in marks.
- **Mark** (little-endian): `{Position u32, TimeLow u32, TimeHigh u32}`: `Position` is the place in the `OXOS-LOG?` byte stream where this piece of text
  starts (its position before the write), and the TSC is the raw time-stamp counter read as it was kept. One mark goes with each piece `Keep` stores (a
  `DbgPrint` line, an `oxos_log` line, a chunk of debug text).
- **Ring:** 256 marks (3 KB, one page, allocated with the 16 KB text ring; 5 pages together). The mark sequence (`DebugTextMarks`, the next mark since the
  cold boot) lives in the state page beside the text position, so a PC's mark position stays valid across launches. `OXOS-LOG?` itself is unchanged.
- **Checked by** `test_gdb_network` (xemu): marks are 12 bytes, positions and TSC increase, they lie inside the text ring and a mark's position is a line's
  start in `OXOS-LOG?`; without N the position only.

### 4.15 Memory outside the title: `OXOS-MEMORY?` (2026-12-16)
One line of the console's memory in 4 KB pages for XODK's memory map (`kernel/extensions/oxos_gdb/memory_info.cpp`), with the title running:
- **Query:** `OXOS-MEMORY?` to UDP 2161 at the debug address (trailing CR/LF ignored). Answer: one line, no LF:
  `OXOS-MEMORY total=T free=F kernel=K extensions=E extension_rings=R cache=C pool=P stacks=S image=I virtual=V contiguous=G system=Y title_pagetables=Q
  unlisted=U saved_display=D`.
- **Required tokens:** `total` (`MmQueryStatistics.TotalPhysicalPages`), `free` (`AvailablePages`), `kernel`, `extensions`, `extension_rings`; others are extra
  (readers ignore unknown tokens).
  - `kernel`: the kernel's own resident pages, from the kernel's page counts by usage (export 102 `MmGlobalData.AllocatedPagesByUsage`, the stock layout):
    stacks + system page tables + pool + file cache + debugger + unknown + the system memory that is neither the loaded extensions' images nor the
    extension rings below. Contiguous pages are left out (`contiguous=`) because a title's GPU memory is contiguous and XODK counts that itself.
  - `extensions`: for each loaded extension in the extension list (`oxos_extension_info`), its image in the code window (ceil(ImageSize / 4096)) plus its
    one state page.
  - `extension_rings`: the rings this extension holds from title memory while allocated: debug text 4 pages + log marks 1 page, the sampler's 64 pages while
    a sample ring is allocated, the switches' 16 pages while a switch ring is allocated.
  - Extras: `cache`, `pool`, `stacks`, `image` (the title's image pages), `virtual` (the title's committed virtual memory pages), `system` (all system-memory
    pages), `title_pagetables` (the title's page tables), `contiguous` (all contiguous pages: title GPU memory, the saved display, the kernel's own),
    `saved_display` (the saved display's pages, `AvGetSavedDataAddress` + `MmQueryAllocationSize`), `unlisted` = total - free - all usage counts (the free
    upper 64 MB a 64 MB-limited title cannot get on a 128 MB console; 0 on 64 MB).
- **Adding up:** with the title's image, virtual memory and page tables, `free + kernel + extensions + extension_rings + image + virtual + title_pagetables +
  contiguous` is the total within a few pages (the extension state pages also sit in the contiguous class; xemu: 16,385 against 16,384). On the 128 MB debug
  kit `unlisted` holds the upper 64 MB the 64 MB-limited title does not see.
- **Not built:** `OXOS-IRQS?` (C7, optional): the kernel's per-line interrupt counts (`IrqCounts`) are not reachable from an extension without new resident
  kernel code, and this phase adds none; the `irqs` key is absent from `OXOS-FEATURES?`. XODK's interrupt split by IRQL from samples (its X1.6) covers the
  common question.
- **Checked by** `test_gdb_network` (xemu): the line carries the required and extra tokens; total 16,384 pages on 64 MB, free <= total, kernel > 0,
  extensions >= 2 (the test's oxos_gdb image and state page), extension_rings >= 5, and their sum fits the total. XODK confirms its map against this on the
  console (S6).

### 4.16 GPU register snapshot: `OXOS-NV2A?` (2026-12-16)
The NV2A's FIFO pointers, PGRAPH status and (with `tiles`) its PFB tile and compression registers, read while the title runs for XODK's profiler
(`kernel/extensions/oxos_gdb/nv2a_query.cpp`; registers through `oxos::screen_capture::ReadGpuState` and `ReadGpuRegister`, spec 51 §6.3):
- **Query:** `OXOS-NV2A?` or `OXOS-NV2A? tiles` to UDP 2161 at the debug address (trailing CR/LF ignored), only while the network transport runs (§4.5).
  Fixed read-only registers from the NV2A's base `0xFD000000` (mapped by the kernel; never an address from the query). Reads only; no writes.
- **Answer (short form):** one line, no LF, lowercase hex:
  `OXOS-NV2A tsc=TTTTTTTTTTTTTTTT put=PPPPPPPP get=GGGGGGGG status=SSSSSSSS idle=I`. `tsc`: 64-bit time-stamp counter (high word then low word); `put`,
  `get`: `NV_PFIFO_CACHE1_DMA_PUT` (`0x3240`) and `NV_PFIFO_CACHE1_DMA_GET` (`0x3244`); `status`: `NV_PGRAPH_STATUS` (`0x400700`); `idle`: 1 when `get == put`
  and `status == 0`, else 0.
- **Answer with `tiles`:** the same line, then on the same line:
  ` tileN=TTTTTTTT,LLLLLLLL,SSSSSSSS` for N = 0 to 7 (`NV_PFB_TILE`, `NV_PFB_TLIMIT`, `NV_PFB_TSIZE` at `0x100240`, `0x100244`, `0x100248`, plus 16 per
  tile), then ` zcompN=ZZZZZZZZ` for N = 0 to 7 (`NV_PFB_ZCOMP` at `0x100300` plus 4 per tile), then ` zoffset=OOOOOOOO cfg0=CCCCCCCC cfg1=DDDDDDDD`
  (`NV_PFB_ZCOMP_OFFSET` `0x100324`, `NV_PFB_CFG0` `0x100200`, `NV_PFB_CFG1` `0x100204`). Readers ignore unknown tokens; new ones go at the end.
- **Errors (no LF):** `OXOS-NV2A error usage: OXOS-NV2A? [tiles]` for any other argument.
- **Checked by** `test_gdb_network` (xemu): the short line's fields and `idle`; the `tiles` line has the same prefix, tile0..tile7, zcomp0..zcomp7,
  `zoffset`, `cfg0`, `cfg1`; the usage error.
- **On the console** (1.6, gpu_overdraw running): `OXOS-NV2A?` returned real FIFO positions (`put=03daf490 get=03daf490`, later `put=03debf40 get=03deacb0
  status=1e806c07 idle=0`); `OXOS-NV2A? tiles` returned `tile0=03a04001,03d87fff,00000a00`, `tile1=038d8003,03a03fff,00000a00`, tiles 2-7 empty, `zcomp1=84000000`,
  `cfg0=03070003`, `cfg1=11448000` (SN1). AN2: polling `OXOS-NV2A?` at 20/s and `tiles` at 2/s for 10 s (220 queries) gave 0 malformed answers or timeouts, PGRAPH
  status took 9 values, the FIFO kept advancing, and the serial log had no GPU or error lines; XODK's frame-time comparison uses the same slot.

### 4.17 Sampler GPU fields: `OXOS-SAMPLE start ... gpu` (2026-12-16)
GPU utilisation and push-buffer backlog over a whole run for XODK's profiler (`kernel/extensions/oxos_gdb/cpu_sampler.cpp`):
- **Option:** `gpu` in `OXOS-SAMPLE start` (or `monitor sample start`), after the other options in any order. Composes with `pmc`: the counter bytes come
  first, then the GPU bytes. Without `gpu` every answer is byte-identical to before (`pmc` included); absent means off.
- **Counters:** each sampling tick, before the idle and own-code tests, reads `NV_PFIFO_CACHE1_DMA_PUT`, `NV_PFIFO_CACHE1_DMA_GET` and `NV_PGRAPH_STATUS`
  (three register reads through `oxos::screen_capture::ReadGpuState`). Every sampling tick counts in `gpu_ticks` (including ticks that write no record).
  `gpu_busy` counts ticks where `get != put` or PGRAPH status is not 0. `gpu_backlog` is the sum of `put - get` in bytes over ticks where `put >= get`;
  ticks with `put < get` (the ring wrapped) are counted in `gpu_wrapped` and left out of the sum. All four reset on `start`.
- **Record with `gpu`:** 8 bytes after the 28-byte header (after the 8 counter bytes when `pmc` is also on): `GpuGet` (u32), `GpuPut` (u32). `Flags` gains
  `0x10` (GPU fields present) and `0x20` (PGRAPH busy at the tick). `size=` grows by 8. The record-size limit stays 1,360 bytes; with `gpu`, a scan whose
  records would pass it has N lowered to what fits (`start 1000 128 scan=200 ... gpu` gives `scan=134`, size 552). Without `gpu`, the answer is unchanged.
- **Answer header:** `OXOS-SAMPLES from=F next=X dropped=D size=S[ scan=N][ pmc=1][ gpu=1]`, `gpu=1` after `pmc=1`.
- **Status line:** `OXOS-SAMPLE info` appends ` gpu=on gpu_ticks=N gpu_busy=B gpu_backlog=W gpu_wrapped=R` at the end when started with `gpu` (after
  `pmc=on` when both); without `gpu` there is no `gpu` token.
- **Checked by** `test_gdb_network` (xemu): 36-byte records with `gpu=1`, flags `0x10`/`0x20`, the `info` counters, `gpu` with `scan=64` gives 40-byte
  records, and a run without `gpu` carries no `gpu` token.
- **On the console** (1.6, 16 words at 1000 Hz, SN2): under gpu_overdraw, `start 1000 16 title gpu` gave `size=100 gpu=1` with flags `0x10` and `GpuGet`/`GpuPut`
  after the header; `info` showed `gpu_ticks=1202 gpu_busy=642 gpu_backlog=2581160 gpu_wrapped=23`, `cycles=2322`. With `OXOS-PMC set 4300c0 030079` and
  `start 1000 16 title pmc gpu`, `size=108 pmc=1 gpu=1`, flags `0x34` (counters, GPU fields, busy), `Counter0`/`Counter1` then `GpuGet`/`GpuPut`; `info`
  `cycles=2420 gpu_ticks=1202 gpu_busy=649 gpu_backlog=2583428 gpu_wrapped=23`. Under XODK Dash the same sampler gave `gpu_busy=1151/1201`
  (`gpu_backlog=6338468`, `gpu_wrapped=22`). Whole-tick cost with a temporary instrumented build over 1501 ticks under gpu_overdraw: 571 cycles plain, 1952
  with `gpu`, of which the three GPU register reads average 1321 cycles (~1.8 µs at 733 MHz, ~440 each); the option adds ~1381 cycles per tick (0.19 % of a
  core at 1 kHz, 0.019 % at 100 Hz).

### 4.4 The log
The kernel's log lines and the title's debug text go to gdb as console output (`O` packets) while gdb is attached, as the serial bridge does today. Without gdb
a PC reads them with `OXOS-LOG?` (§4.6, 2026-12-07; a TCP log port was the first plan). Lines from before the debugger starts (the 2BL, the kernel's start,
the cold boot's choices) are not on the network: §9.

OXOS once had a network log (removed in ee638ee, 2026-10-28: the user moved logging to the serial port, and kernels built with it hung at the quick reboot
into a title). This log differs: it exists only while the debugger's network is on, uses the debug MAC and IP, and quiesces the card before every quick reboot
(§5).

## 5. Title switches
A quick reboot (a title launch) does not lose the connection:
1. **The extension's terminate** (spec 34 §4.3, before the kernel's shutdown notifications): the interface of §6.1 is withdrawn first (every frame the title
  handed over completed, the slot cleared; its methods do nothing afterwards, because the title's own shutdown routine still calls method 8, spec/stock/31 §6,
  and the extension's code is still in memory then), the DPC removed, then the transport sends what is queued and stops the card; the TCP connections' state
  (sequence numbers, peer, window) and the address stay in the extension's state page (`network_transport::STATE`, after gdb's session). The lesson of the
  removed network log (§4.4): nothing of the network may be running when the kernel's quick reboot path takes the card over.
2. **The kernel's quick reboot resets the card's descriptor engine** (spec 25 §7.1), as it does for every launch.
3. **The extension's start** (before the title's entry point): the card is set up from scratch with the same addresses; the kept address is used without DHCP
  (only a DHCP lease is kept, never a static address or the link-local fallback: emptying `static_ip` brings DHCP back at the next launch, 2026-12-04),
  the TCP connections carry on with empty buffers and fresh timers (`NETWORK_SETTINGS::Resume`), and the debugger says `stub ready` as on serial. Measured on
  a 1.4: three `vRun` relaunches in a row, each new launch's library stop 0.7 s after the request, on the same connection.
4. A cold boot ends everything: gdb reconnects.

## 6. Sharing the card with titles
### 6.1 XDK titles: the frame interface in `KPRCB` +0x24C
While the transport runs, `oxos_gdb.xos` publishes the interface of spec/stock/31 §4 in `DmEnetFunc` (`kernel/extensions/oxos_gdb/title_network.cpp`): version
2, all nine methods `thiscall` and callee-cleanup, the title MAC from method 1 and method 7's rule with the write-back.
- **Receive:** frames for the title MAC and broadcasts reach its callback 1 from the DPC only (§4.2), with the EtherType as it lies in the frame and LLC/SNAP
  removed.
- **Transmit:** method 5 copies the frame into a transmit buffer at once (so page-crossing frames need nothing special); its completion (callback 0) follows
  from the next DPC, never from inside the title's own call. Method 6 answers from the free transmit buffers and the completion queue (64); callback 2 follows
  when room is back. Methods 5 and 6 work from inside the title's callbacks (they run under the DPC's hold of the stack).
- **Method 3, 8 and the launch's end** complete every pending frame first; method 0 (3911/4361 titles) stops the debugger's network for the rest of the launch
  and gives the title the card.
- **The log** (`logging_enabled`): "the title shares the card", "the title's frames go both ways", and at the launch's end the frame counts or that the title
  took the card back.
- **Tested** (2026-11-28): Halo 2 in xemu, and on a 1.6 and a 1.4: its own DHCP lease on the title MAC next to the debugger's address, its frames both ways,
  gdb attached over the LAN while it runs (threads, its code and memory, ten break-ins at ten different places in its code, a 2 KB read in 7 ms).


### 6.2 XODK titles
XODK's network driver checks the same slot (one check at start, then frames through the interface): XODK titles share the card like XDK titles. On a console
without the debugger's network, the slot is 0 and XODK drives the card as today.

### 6.3 Other homebrew (nxdk's own driver, any title with its own card driver)
Such a title programs the card itself and takes it from the debugger: the network connection is lost until the next launch (the transport sets the card up
again then). OXOS does not trap the card's registers (the reference does not either; it would cost a trap per register access and splitting the kernel's
large-page mapping of the card). The developer uses the serial port for such a title, or an XODK build of it.

### 6.4 Titles that do not use the network
Nothing to share: the transport has the card to itself. Most titles.

## 7. F5: send, start, debug
- **Files go through the console's FTP server** (user, 2026-11-28; built and tested on a 1.4 the same day): gdb's host I/O packets (`vFile:`, `remote put`)
  cannot be used, because gdb sends them while the target is stopped, and a stopped OXOS console is inside a trap with interrupts off (§4.2), where the disk
  driver cannot run (xbdm can: it never stops the processor, spec/stock/31 §1). `tools/oxos_deploy.py HOST DIR`, the F5 task:
1. finds the console's FTP server, XODK Dash, by its discovery answer (UDP 2161, `oxos_ftp MAC IP`; the server whose MAC address is the debugger's with bit
   0 of the last byte cleared). When none answers, it asks the debugger over gdb's protocol for `monitor title NAME`, `monitor wait on` (spec 51 §6.3) and
   `monitor launch C:\OXOS\apps\xodk_dash.xbe`, detaches, and waits for the answer (XODK Dash, `oxos_ftp.xbe` until v0.5.x; it shares the card while it
   runs, §6.2);
2. uploads DIR (assets included) to `E:\oxos_dev\NAME\`, the old folder removed first, and starts NAME\`default.xbe` (`SITE LAUNCH`);
3. returns once the debugger answers again; the title waits for gdb at its start, so breakpoints from the start hold. Measured on a 1.4: 14 s from a running
   title to the debugger answering again, the upload at 5.5 MB/s.
- **Where:** `E:\oxos_dev\<title>\` (the title's `xbox/` folder as XODK builds it: `default.xbe` and its data files).
- **VS Code** (`tools/vscode/`): `oxos.consoleAddress` in `settings.json` (NAME.local or the debug IP); "OXOS: debug on the console over the network" is F5:
  build (DEBUG=y), the task "oxos: send to the console over the network" (`oxos_deploy.py`), then gdb attaches to `oxos.consoleAddress:2159` with the app's
  symbols and finds it waiting at its start; "OXOS: attach to the console over the network" attaches to whatever runs. The serial configurations (the Modxo
  rig: `oxos.console`) stay as they were.

## 8. The debug dashboard
OXOS's development dashboard, made `dashboard_1` on a development console (spec 19), grown out of the FTP server app (`apps/oxos_ftp/`: its screen, FTP
server and launching); XODK Dash (`C:\OXOS\apps\xodk_dash.xbe`, XODK's) has replaced that app as the FTP server since v0.6.0:
- **the development titles** in `E:\oxos_dev\`: launch, delete;
- **the console's identity:** debug name, debug IP (DHCP or static), whether a debugger is connected; changing the name or the static IP writes `oxos_gdb.ini`
  (it applies at the next launch);
- **FTP** stays on, for anything by hand;
- every title's exit comes back to it.

**The debugger's address for the dashboard (2026-12-04):** the debugger has its own MAC and so its own address, apart from the title's (XODK Dash's FTP);
the dashboard learns it from `oxos_gdb`'s status line in the extension list (export 442 `oxos_extension_set_status`, `OXOS_EXTENSION_INFO.StatusText`, API
1.2, spec 34 §4.5): `NAME.local` while DHCP has not answered or the card has no link (read once a second: a pulled cable takes the address off until
the link is back), `NAME.local ADDRESS:PORT` (`oxos-gdb.local 192.168.1.79:2159`) otherwise, `serial` without the network transport. A serial kernel's log has the same line once (`gdb: NAME.local at ADDRESS, port PORT`).

## 9. What still needs a serial line
| Need | Why the network cannot |
|---|---|
| The 2BL, the kernel's start, the cold boot's disk and settings work | before any extension loads |
| Debugging the kernel's own network and quick reboot code | the transport's card is what changes under it |
| A hang with interrupts off (e.g. the 1.6 dashboard hang, 2026-11-27) | nothing polls the card |
| Power on, off and cycle from the PC; POST codes | that is the Modxo itself, not a serial port |
The serial transport (spec 51 §4.1) stays as it is; `transport` (§3.3) and `oxos.transport` (§7) choose between them on the console and in VS Code.

## 10. Costs
Off unless enabled: nothing. Measured with `test_memory` on a disk with only `oxos_gdb.xos` enabled (2026-11-28; 15 967 free pages without it): **15 942 with
`transport = serial`** (25 pages; 20 before the network code, 2026-11-27) and **15 923 with `transport = network`** (44 pages). The network's share: the
extension's network code (49.5 KB in all, 31.2 KB before), the card's descriptors (one page) and 16 receive and 8 transmit frame buffers of 2 KB (12 pages; 8
and 4 when the low memory is short) from the kept low memory below 0x61000 (oxos_sdk.h §2), and 24 KB of TCP buffers (two connections, 4 KB in, 8 KB out).
At a cold boot the extensions load before the boot-only pages below 0x61000 are freed, so the network starts on 8 and 4; 8 receive buffers, polled each
millisecond, overflow in a burst at 100 Mbit/s, and a title sharing the card lost about a tenth of what it was sent (an FTP upload at 0.8 MB/s instead of
11, 2026-12-02, a 1.6). The debugger's title-loaded hook, after those pages are freed and before the title starts, then restarts the card on the full set.
Both are below `test_memory`'s 15 960 limit, as `oxos_gdb.xos` already was: a developer's setting, off as shipped.

## 11. Phases
| # | What | Done when |
|---|---|---|
| 1 | **Hardware and survey.** Done 2026-11-28: two DHCP leases on one card (1.4, 1.6), the survey of eight titles from XDK 3911 to 5849 (spec/stock/31) | both checks pass; the survey's table |
| 2 | **The network transport:** card driver (polled), debug MAC, ARP, IPv4, DHCP / static IP, mDNS, TCP, `oxos_gdb.ini` settings; title switches (§5). Done 2026-11-28 (`test_gdb_network`, memory §10; the log without gdb: §4.6, 2026-12-07) | gdb by name through title switches; `test_gdb` over the network in xemu; memory measured |
| 2b | **F5 over the network:** files through the console's FTP server, the title waiting for gdb (§7). Done 2026-11-28 | F5 sends and starts a changed title |
| 3 | **The frame interface** in `DmEnetFunc` for XDK titles. Done 2026-11-28 (§6.1) | an XDK title's network works while gdb stays connected |
| 4 | **XODK's driver** uses the frame interface | an XODK network title works while gdb stays connected |
| 5 | **The debug dashboard** | list, launch, delete, name, static IP on hardware |
| 6 | **Docs:** `kernel/README.md` debugging section, `oxos_gdb.ini`, VS Code configuration, the release notes | |

## 12. Open questions
- Sampling on performance counter overflow would need the local APIC interrupt, which the kernel switches off at start-up (`kernel/src/hardware/chipset/init.cpp:31`):
  out of scope; the counters are read at the 1 ms clock tick instead (§4.11).
- Whether the DPC polling once per millisecond gives XDK titles enough throughput for online play (Halo 2's menus and DHCP work; a full online match is
  untested), or the transport also needs the card's interrupt while the title runs.
- Security: the debugger on the LAN can do anything to the console. Off unless enabled; a password setting is open.
- Speaking the reference's protocol (TCP 731) so Microsoft's PC tools could connect: not planned; gdb covers the debugging.
- A real SuperIO on a 1.6 with a Xenium (2026-11-28): the chip answers nothing on the bus; open, investigated separately.
