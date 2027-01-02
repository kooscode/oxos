# 50. Modern controllers in every title: oxos_usb.xos

OXOS addition, built 2026-12-02 (proposal 2026-11-26, user: "make this a kernel extension that works for ALL titles"). A kernel extension, `oxos_usb.xos`
(`kernel/extensions/oxos_usb/`), makes wired Xbox One / Series pads, wired Xbox 360 / XInput pads and PS5 pads (DualSense) work in **every title**, however it was built (the XDK in any
version, nxdk, XODK), as original Xbox controllers, next to original controllers, in any mix on the four ports. A passive adapter cable (an Xbox controller plug to USB-A,
just wires, [e.g.](https://www.amazon.com/Mcbazel-Xbox-Converter-Adapter-Original-Console/dp/B076HHZ41Z)) plugs a USB pad into a controller port. Off as shipped (`C:\OXOS\oxos_extensions.ini`); `enabled = yes` turns it on.

## 1. Why the title's own USB code is the obstacle
Every title carries its own USB stack: XDK titles link the XDK's USB and input libraries (section `XPP`: the OHCI host controller driver, the USB core, the
hub, XID, memory unit and voice drivers, spec/stock/32), nxdk and XODK titles their own. The kernel never touches the USB controllers while a title runs
(spec/stock/32 §1): the title maps the registers of the first controller (USB0, 0xFED00000, IRQ 1), connects its interrupt and drives it alone. It only
knows original controllers (XID devices behind a hub). So the extension takes USB0 away from the title and gives it a **virtual USB0** with original
controllers on it, while the extension itself drives the real USB0 and whatever pads are plugged in.

## 2. The pieces
| Piece | Where | Does |
|---|---|---|
| Trap hook | kernel, export 413 `oxos_trap_handler` (§4.1) | page faults and debug traps reach the extension first |
| Pads' state | kernel, export 409 `oxos_pad_report` (§4.2) | the kernel's pads' state (in-game shortcuts) still gets the pads' reports |
| Register trap | extension, `register_trap.cpp` (§5) | the USB0 register page taken away from titles; their accesses emulated |
| Instruction decoder | `shared/x86_access` (§5.2) | one x86 memory access emulated against a register file; host unit tests |
| Virtual controller | extension, `virtual_ohci.cpp` (§6) | the OHCI controller the title drives: frames, lists, done queue, its interrupt routine called |
| Real driver | extension, `real_usb.cpp` (§7) | the real USB0, polled: hubs, original pads, GIP pads, Xbox 360 pads, DualSense pads, memory units (§7.1) |

Everything but the two exports is in the extension: a kernel that does not load it pays for neither (the trap and the decoder in the kernel cost titles a page
of memory in the pilot, 16 211 pages against the 16 212 needed).

## 3. Use
| Setting | Where | Value |
|---|---|---|
| `[oxos_usb]` `enabled` | `C:\OXOS\oxos_extensions.ini` | `no` as shipped; `yes` turns it on |
| `logging_enabled` | the same | `yes`: one line when USB0 is taken over and given back, one per pad that comes or goes |

The extension has no settings file. Safe mode (B held at power-on) loads no extension: the title then drives the real controller itself.

## 4. Kernel and SDK

### 4.1 Export 413: `oxos_trap_handler(Handler, Context)`
`NTSTATUS oxos_trap_handler(BOOLEAN (*Handler)(OXOS_TRAP_FRAME *Frame, void *Context), void *Context)`. The trap dispatcher (`KiDispatchTrap`) calls the
handler first for vector 14 (page fault) and vector 1 (debug trap), before the debugger (spec 51) and anything else, with interrupts off; TRUE: the trap was
the extension's, the frame (as the handler changed it) resumes. `OXOS_TRAP_FRAME` is the frame the trap entry pushes (spec 51).

- **Shared (after 0.6.12):** each extension may have one handler. The kernel asks them in load order until one returns TRUE, so a handler returns FALSE, with
  the frame as it was, for every trap it did not cause: a page fault outside its page (CR2), a debug trap when it stepped nothing. Through 0.6.12 there was one
  handler for all extensions, and the second extension got STATUS_DEVICE_BUSY.
- **Whose:** the kernel knows the extension by the call's return address (as a toast's owner, spec 36 §5). A second handler of the same extension gets
  STATUS_DEVICE_BUSY; a caller outside every extension's image gets STATUS_INVALID_PARAMETER; null removes the calling extension's own.
- **Its end:** the kernel forgets it after the extension's Terminate, when its Start returns FALSE and when a run-once extension's image is freed.
- **Cost:** the handlers are in the extensions' state (pool memory, only while extensions are loaded).
- **Two extensions in one large page:** the handlers are shared, the page table is not. USB0 and the NIC are in the same 4 MB (§5.1), and `oxos_usb` puts its
  page table there in its Start and the large page back in its Terminate. An extension that takes another page of it away does so later (when a title is
  loaded, or after), changes only its own page's entry when the PDE already names a page table, and at its end writes that entry only if the PDE still does.
- **Checked by** `make test_extensions` (spec 34 §9.3): extension_test and chain with a page each.

### 4.2 Export 409: `oxos_pad_report(Buffer, Report)`
The kernel reads the pads' reports from the real controllers' done lists at their interrupts (spec 22 §9, spec 48): the in-game shortcuts, the last-resort
reset and `OXOS_EVENT_PAD_CHANGED`. With the extension the real controller raises no interrupt, so the virtual controller hands each 20-byte input report it
gives a title to the kernel, keyed by the physical address of the title's report buffer as the done lists' are. Checked: `test_usb` (§9) fires an in-game
shortcut and the last-resort reset through the virtual controller.

## 5. The register trap (`register_trap.cpp`)

### 5.1 The page
| Step | What |
|---|---|
| Page table | the kernel maps 0xF8000000-0xFFBFFFFF with 4 MB uncached large pages; USB0's (PDE 0x3FB, 0xFEC00000-0xFEFFFFFF, shared with AC'97 and the NIC) is replaced by a page table of 1024 4 KB entries for the same physical pages, uncached (PCD, PWT), USB0's page **not present**. The page table is in the kept low memory (`MmAllocateContiguousMemoryEx(..., OXOS_KEPT_MEMORY_HIGHEST, ...)`): a page table cannot move while titles claim memory (spec 34 §8.2) |
| Page tables | reached through the processor's self map (PTEs at 0xC0000000, PDEs at 0xC0300000); every 4 KB translation of the large page invalidated, then CR3 reloaded |
| The extension's mapping | `MmMapIoSpace(0xFED00000, 4096, PAGE_READWRITE)`, its entry then made uncached by the extension. Not `PAGE_READWRITE \| PAGE_NOCACHE`: for the device range that returns the identity address, the very page the trap takes away |
| Physical copies | a second page mapped the same way; its entry pointed at any RAM page, interrupts off: titles keep their EDs, TDs and buffers in their own memory, which the kernel's view of RAM at 0x80000000 does not map |
| Untrap | at Terminate: the PDE put back, the TLB flushed, the handler removed, the mappings and the page table freed |

### 5.2 A title's access
| Case | What happens |
|---|---|
| Page fault, CR2 in the trapped page, an instruction form the decoder knows | emulated: the register file from the trap frame (ESP is the address after EFLAGS), the access through the virtual controller's Read or Write, the registers, flags and EIP written back; the title resumes after the instruction |
| Any other instruction on the page | run once over the step page, a page of RAM filled with the virtual registers' values (the first 256 bytes) and put in the trapped page's place, TF set and IF cleared in the frame; the debug trap after it (DR6 single-step bit) passes a write on to the virtual controller, takes the page away again and puts back the title's TF and IF. Until 2026-12-30 it ran over the real registers: a `push` of a register read the real controller's value |

The decoder's forms (`shared/x86_access/x86_access.h`; 12 host unit tests): `mov` to and from memory (also the moffs forms), `mov` of an immediate,
`movzx`/`movsx` from memory, `test`, and `add`/`or`/`and`/`sub`/`xor`/`cmp` with a register or an immediate, memory as source or destination; 8-, 16- and
32-bit; 32-bit addressing (ModRM, SIB, 8- and 32-bit displacements); the operand-size, flat segment and lock prefixes. These are the forms the XDK's USB
library (spec/stock/32 §6.10) and a clang-built XODK title (§12.3) use; a `push` from the page (the XODK title has one) is stepped.
Cost in xemu (1 000 reads of HcRevision): a trapped read 1.5-2.2 µs against 0.13-0.46 µs direct; titles make about 1 000-4 000 accesses a second.

## 6. The virtual controller (`virtual_ohci.cpp`)

### 6.1 Registers and frames
| Item | Behaviour |
|---|---|
| Registers | an OHCI 1.0a register file (revision 0x10): control, command status, interrupt status / enable / disable, HCCA, the list heads, done head, frame interval, frame number, periodic start, LS threshold, root hub descriptors A and B (4 ports, no power switching), root hub status and the four port status registers with their change bits (write 1 to clear), port reset (10 frames), enable, power. HostControllerReset resets it all but the ports. ClearGlobalPower (HcRhStatus bit 0) unplugs the virtual devices; they plug in again with a connect change, as on a first start (§6.2) |
| Frames | a KTIMER with its DPC, set again by each frame for the next clock tick (1 ms; a timer fires at the first tick after its due time, so a period of 1 ms gives a frame every 2 ms): while the title has made the controller operational with an HCCA, each frame advances the frame number (SF; FNO when bit 15 flips), writes it to the HCCA, serves the periodic list of the frame's interrupt table entry, then the control list and the bulk list (EDs not skipped, not isochronous, not halted, head not tail: their TDs served while the device answers), and writes the done queue to the HCCA's done head with WDH when the title has taken the last one |
| A TD | setup, IN and OUT stages of control transfers; the pad's interrupt IN (its report) and OUT (rumble); the hubs' interrupt IN (a change bitmap, NAK while nothing changed); data toggles, short packets (buffer rounding, else DATA UNDERRUN and the ED halted), STALL halts the ED |
| Interrupt | `KeConnectInterrupt` and `KeDisconnectInterrupt` hooked: the title's interrupt object for IRQ 1 (BusInterruptLevel 1) is kept aside and marked connected, never given to the kernel; each frame, while an enabled cause is pending and MIE is set, its routine is called at its IRQL (up to 4 times a frame) |
| The real controller | reset and its interrupts disabled at the start; the extension's own driver runs it (§7) |

### 6.2 What the title sees
Each player with a running pad gets a virtual **Controller S**: a hub (045E:0288, 3 ports) with the pad (045E:0289) on hub port 1, every descriptor as a
real Controller S answers (captured on the 1.6): the pad's configuration (an XID interface, class 0x58 subclass 0x42; interrupt IN 0x81 and OUT 0x02, 32
bytes, 4 ms), its XID descriptor (`10 42 00 01 01 02 14 06 ff ...`: type 1, subtype 2, 20-byte input, 6-byte output report), its input and output
capabilities. The XID class requests (GET_REPORT, SET_REPORT for rumble, the capabilities) are answered as the real pad does.
| Console | Topology (spec/stock/32 §7.5) |
|---|---|
| 1.1-1.6 (XboxHardwareInfo.Flags bit 0 clear) | the controller on root port (player XOR 2) + 1: player 1 = root port 3 |
| 1.0 (bit 0 set) | an internal hub (TI 0451:2046, 4 ports, its descriptors captured on the debug kit) on root port 1, the controller on its port (player XOR 2) + 1 |

A controller is plugged in (a connect change and RHSC on the root port, or a hub port change) when the player's real pad starts running, no sooner than 200
frames after the title started the controller, and unplugged when it goes. The pad's input report is the real pad's as an original pad report (§7), neutral
until the pad sends its first; each report given to the title also goes to `oxos_pad_report` (§4.2). Rumble, by SET_REPORT (`21 09 0200`, 6 bytes: what
every XDK title checked sends) or the interrupt OUT endpoint, goes to the real pad (§7).

A memory unit shows on the controller's hub port 2 or 3 (slot A or B), or straight on the console port when no controller is there (§7.1).

## 7. The real driver (`real_usb.cpp`)
| Item | Behaviour |
|---|---|
| Memory | one page of kept low memory, uncached: the HCCA, the control ED and its TDs, the setup packet, a 1 KB control data buffer (configurations reach 321 bytes), one block per player (IN and OUT EDs, their TDs, 64-byte buffers), one per memory unit (IN and OUT EDs, their TDs), the step page's 256 bytes (§5.2) |
| Controller | reset; HCCA, the control list head, FmInterval 0x27782EDF, PeriodicStart 0x2A2F, LSThreshold 0x628, no power switching (RhDescriptorA bits 0x1200), global power on; interrupts all disabled; operational with the periodic and control lists. Every frame's interrupt table entry is the players' EDs in turn (each skipped while it has no pad) |
| Polling | every millisecond from the virtual controller's frame DPC: interrupt status acknowledged, root ports read (a disconnect, or a connect change, removes the device and everything behind it), each running pad's IN transfer taken and re-armed and its OUT queue sent one frame at a time, then one step of the set-up |
| Set-up | one device at a time on the control pipe: 100 ms debounce, port reset (root port; or SET_FEATURE PORT_RESET on a hub port, then GET_STATUS until C_PORT_RESET, CLEAR_FEATURE), 10 ms, GET_DESCRIPTOR(device, 8) at address 0, SET_ADDRESS (slot + 1), 2 ms, the device descriptor, the whole configuration, SET_CONFIGURATION. After four failed attempts in a row the port is disabled (the device answers at address 0 no more) and one attempt follows every 3 s while the device stays plugged in |
| Hubs | the hub descriptor, every port powered, the power-on time waited; then the ports polled with GET_STATUS every 64 ms (a connect change cleared, the device behind it set up or removed). A hub that fails 3 polls in a row is removed with all behind it and set up again; so is a hub, pad or memory unit whose port, on a hub or a root port, is connected but no longer enabled. A hub port that lost its power gets it again |
| Players | a pad's player is its console port's: the root port, or the 1.0 console's internal hub port, it is behind (XOR 2); one pad per port |
| Errors | an IN transfer that halts is started again; after a data toggle mismatch (condition code 3) with the other toggle, else with DATA0 |
| Toasts (user, 2026-12-05) | a pad plugged in while the extension runs: `USB1: Xbox One` (`Xbox 360`, `PS5`, `OG Xbox`), the number its player's; a pad unplugged: `USB1: Unplugged`; 3 s, bottom centre (spec 36). A pad plugged in when the extension started shows none (each title launch would repeat them): a root port connected within 200 ms of the start, or a hub port found in its hub's first full poll. A pad plugged in but never taken shows none, which is what the toast is for: telling a pad the driver missed |

### 7.1 Memory units (2026-12-30)
The virtual controller shows the real unit in its own place, and the title's own driver runs it: control requests and bulk transfers are relayed, so the
title's file system, `\Device\MU_n` and its checks work as without the extension. A unit: a class 8 interface with a bulk endpoint each way.
| Item | Behaviour |
|---|---|
| Place | a controller's hub port 2 (slot A) or 3 (slot B), or straight on the console port. A unit straight on a port keeps it: a remote pad (§8.4) for that player waits |
| Control requests | the title's request goes to the real unit between two steps of the set-up, and its answer, data (at most 96 bytes) or STALL back; SET_ADDRESS is answered by the virtual device |
| Bulk transfers | the title's TDs are served through a short queue of real TDs for each endpoint, on the real controller's bulk list; the data goes straight between the unit and the title's buffer; condition code, buffer pointer, toggle carry and halt are the real ones |
| One TD a packet | the XDK's driver queues a TD for each 64-byte packet: TDs without buffer rounding whose buffers follow each other become one real TD (two pages at most) and are handed back one by one. One at a time, a 4 KB read of the dashboard took 76 ms in xemu; so 15 ms (5 ms without the extension, on xemu's bus, which has no packet times) |
| Interrupt delay | a TD that asks for an interrupt ends the real TD: the XDK's driver queues 1 KB pieces, reported as each ends, and gives each 150 ms |
| Port reset by the title | the real port is reset too when a bulk transfer went to the unit since the last reset, and the unit gets its address again; the title's requests wait for it. A stick that stopped taking commands works again after it. A unit that does not come back is unplugged for the title and set up again |
| sKip, or the ED off the list | the real transfer is stopped and waited for (a frame) before the title's next frame: the unit writes nothing into a buffer given up. A control request given up is cancelled when its ED is skipped with the transfer still queued, at the next request or at a port reset; its data goes to the extension's own buffer |
| Unplugged | its outstanding transfers end with condition code 5 (device not responding), then the port shows the disconnect |
| Slow units | the driver's own time limits apply, as without the extension: 80 ms for a command and for its status, 100 ms for a recovery request. A write that takes longer fails. The dashboard does not check its format's writes, only that the unit mounts after it: a format cut short by a failed write leaves the old root directory (debug kit, 4 GB stick) |
| Toasts | `USB1: Memory Unit`, `USB1: Unplugged`; none for a unit plugged in when the title starts |

## 8. The pads
| Pad | Recognised by | Input | Rumble |
|---|---|---|---|
| Original (any XID pad) | an interface of class 0x58, its interrupt endpoints | its 20-byte report as it is | the 6-byte report `00 06 left(16) right(16)` to its OUT endpoint |
| Xbox One / Series, wired (§8.2) | an interface of class 0xFF, subclass 0x47, protocol 0xD0 | GIP input frame 0x20, converted | a GIP rumble frame |
| Xbox 360 / XInput, wired (§8.5) | an interface of class 0xFF, subclass 0x5D, protocol 0x01 | input report `00 14`, converted | `00 08 00 left right 00 00 00` |
| DualSense (§8.3) | Sony 054C:0CE6 (or 0DF2, the Edge): its HID interface (class 3) | input report 0x01, converted | output report 0x02 |

### 8.1 The original pad report the title gets
Byte 0 = 0, byte 1 = 20; byte 2: d-pad up 0x01, down 0x02, left 0x04, right 0x08, START 0x10, BACK 0x20, left stick press 0x40, right 0x80; byte 3 = 0;
bytes 4-11: A, B, X, Y, BLACK, WHITE, LT, RT (0-255); bytes 12-19: LX, LY, RX, RY (16-bit signed, up positive). Digital buttons of a modern pad are 0 or 0xFF.

### 8.2 Xbox One / Series (GIP, wired)
Facts from Roasted's [OG-AmpJack](https://github.com/Roasted-Codes/OG-AmpJack) (the Xbox Series X controller driver for the original Xbox, which showed
how to start the pad on the console) and the Linux xpad driver (GPL-2.0), checked on the console with a Series X pad (045E:0B12):
| Step | Frames (command, options, sequence, length, payload; sequence never 0) |
|---|---|
| After SET_CONFIGURATION | SET_INTERFACE(interface 1, alternate 0) (the audio interface; a pad without it stalls, and starts all the same) |
| Start-up, one frame at a time | power-on `05 20 s 01 00`; the S init `05 20 s 0F 06 00 00 00 00 00 00 55 53 00 00 00 00 00 00` (switches a pad last used over Bluetooth to USB); LED `0A 20 s 03 00 01 14`; motors off `09 00 s 09 00 0F 00 00 00 00 00 00 00` |
| A frame with option bit 0x10 (the guide button's, the announce) | acknowledged: `01 20 s' 09 00 cmd 20 len 00 00 00 00 00`, s' its own sequence |
| The pad's announce (command 0x02) | the start-up again (user, 2026-12-05): a pad announces itself when it starts and when it wakes from standby, and ignores a start-up sent before. After a quick reboot the bus stops, the pad goes dark; its Xbox button wakes it, and without a new start-up it flashed without end (1.6, Series pad 045E:0B12) |
| Input frame 0x20 | byte 4: Menu 0x04, View 0x08, A 0x10, B 0x20, X 0x40, Y 0x80; byte 5: d-pad up/down/left/right 0x01-0x08, LB 0x10, RB 0x20, stick presses 0x40/0x80; LT and RT 10 bits at 6 and 8; LX LY RX RY 16-bit at 10-17 (up positive). The pad sends one when something changes |
| As an original pad | A B X Y as they are; LB = WHITE, RB = BLACK (user, 2026-12-02); Menu = START, View = BACK; triggers 10 to 8 bits; the guide button unused |
| Rumble | `09 00 s 09 00 0F 00 00 L R FF 00 FF`: L and R the original pad's left and right speeds' top 7 bits (>> 9) |

**Never send an original pad's requests to a GIP pad** (the XID descriptor, GET_REPORT, string descriptors): it then answers no IN transfer until it is
unplugged, also across reboots (1.6, 2026-12-02); a GIP reset or power-off frame does not bring it back. A stuck pad also happened once with no such request
seen; the cause is open (§10).

### 8.3 DualSense (PS5)
Observed on the pad (descriptors, the HID report descriptor, raw reports while every input was pressed in order, output reports felt and seen):
| Item | Value |
|---|---|
| USB | interfaces 0-2 audio (isochronous OUT 392 bytes and IN 196 bytes, left alone); interface 3 HID: interrupt IN 0x84 and OUT 0x03, 64 bytes. High speed on a PC; on the Xbox it runs at full speed, about 1 000 input reports a second at one poll per frame |
| Input report 0x01 (64 bytes, sent without a start-up) | sticks LX LY RX RY at 1-4 (0-255, centre 128, up 0); L2 and R2 at 5 and 6; a counter at 7; byte 8: the d-pad as a hat in bits 0-3 (0 up, clockwise in eighths, 8 released), □ 0x10 ✕ 0x20 ○ 0x40 △ 0x80; byte 9: L1 0x01, R1 0x02, L2 0x04, R2 0x08, Create 0x10, Options 0x20, L3 0x40, R3 0x80; byte 10: PS 0x01, touchpad press 0x02 |
| As an original pad | ✕ ○ □ △ = A B X Y; L1 = WHITE, R1 = BLACK; Options = START, Create = BACK; sticks X = v × 257 − 32768, Y = 32767 − v × 257; PS and the touchpad unused |
| Output report 0x02 (48 bytes) | byte 1 flags 0x03 with byte 3 (right, weak motor) and byte 4 (left, strong motor); byte 2 flag 0x04 with the light bar's red, green, blue at 45-47, flag 0x10 with the player dots under the touchpad at 44 (five dots: 0x04, 0x0A, 0x15, 0x1B for players 1-4); byte 39 flag 0x02 with byte 42 0x02 hands the light bar over from the pad's start-up glow |
| At start | the light bar handed over, then the player's colour (players 1-4: green, blue, red, white; user, 2026-12-02) and dots, the motors off |
| Rumble | the original pad's left and right speeds' top 8 bits to bytes 4 and 3 |

### 8.4 Remote pads (2026-12-08, `oxos_usb` 1.0.1)
A pad a PC drives over the network, for titles tested with nobody at the console (user: "100% automated lights out build testing, i.e. basic controller
functions + screenshots"; XODK's `xodk pad`). The PC sends `OXOS-PAD ...` to the debugger (spec 52 §4.7); `oxos_gdb` turns it into an original pad report
(§8.1) and hands it to `oxos_usb` (`remote_pad.cpp`):
- **The handover:** `oxos_usb` exports `oxos_usb_remote_pad(Player, Report)` (its image's export table; `Report` null unplugs at once; any IRQL: the
  report is copied with interrupts off). `oxos_gdb` asks the kernel's extension list (`oxos_extension_info`) at every request whether `oxos_usb` is
  loaded and finds the export in the image the list gives, every offset checked against the image's size; it never keeps the address (user: "we dont try
  and call an unmapped function"). Requests are answered in the network's DPC and extensions are unloaded at passive level, so the image stays mapped
  from the check to the call. No kernel change.
- **A player's remote pad** plugs in the player's virtual Controller S as a real pad does (§6.2), on any title (XDK titles through XAPI, XODK titles
  through their own stack: both drive the virtual controller). It stays while reports keep coming and unplugs `REMOTE_TIMEOUT_MS` (5 s) after the last
  one, or at once with `off`. A PC holds a state by sending it again (every 50 ms is plenty).
- **With a real pad on the same player** the reports are merged: digital buttons OR'd, analog buttons the larger, each stick the remote one when it is
  off centre (all four bytes of the stick). The real pad keeps working; the PC adds presses.
- **Timing:** the report is taken at the next 1 ms frame; a title polls its pads every 4-16 ms. The in-game shortcuts see remote presses as any others
  (a scripted LThumb + RThumb takes a screenshot).
- **The first presses:** a remote pad that has just plugged in is a new controller to the title, whose USB code takes a second or so to set it up; presses
  in that time are lost (XODK's pad test title on the 1.4, 2026-12-08, lost an A, a stick and a trigger). A PC plugs the pad in first (a neutral state)
  and waits 2 s before its first press; with that, the title read every button, both analog buttons, both sticks in every direction and both triggers
  (19 of 19, through `xodk pad --console`).
- **Needs** `oxos_usb` and `oxos_gdb` both on (both ship off); without `oxos_usb` the debugger answers `OXOS-PAD error oxos_usb is not running`.
- **Checked by** `test_usb` (`tests/controller_test.py --remote-pad`): a second controller plugged in from datagrams alone, A and its left stick, unplugged
  with `off`; a remote B merged into the virtual gamepad's reports on player 1; a bad request answered with an error.

### 8.5 Xbox 360 / XInput, wired (2027-01-01)
Wired 360 pads, and the pads and adapters that present themselves as one (XInput mode). The facts come from the Linux xpad driver (GPL-2.0):
| Item | Value |
|---|---|
| Recognised by | the interface of class 0xFF, subclass 0x5D, protocol 0x01; not the headset's (protocol 0x03), a wireless receiver's pad slot (0x81, §10) or the security interface (class 0xFD) |
| After SET_CONFIGURATION | a vendor IN request (type 0xC1, request 1, value 0x0100, index 0, 20 bytes), which some third-party pads need before they report; the pad starts whether it is answered or not |
| At start | the LED report `01 03 (6 + player)`: the player's quadrant lit |
| Input report (20 bytes, `00 14`) | byte 2 as the original pad's (d-pad, START, BACK, stick clicks); byte 3: LB 0x01, RB 0x02, guide 0x04, A 0x10, B 0x20, X 0x40, Y 0x80; LT and RT (0-255) at 4 and 5; LX LY RX RY, 16-bit, at 6-13, up positive. Other reports (LED status `01 03`, rumble status `03 03`, headset `08 03`) are ignored |
| As an original pad | A B X Y as they are; LB = WHITE, RB = BLACK; Start = START, Back = BACK; triggers and sticks as they are; the guide button unused |
| Rumble | the top 8 bits of the original pad's left (strong) and right (weak) motor speeds |

## 9. Tests and checks
| Check | Where | Result |
|---|---|---|
| The decoder's forms, flags and operands | `tests/unit/test_x86_access.cpp` (`tools/unit_tests.sh`) | 12 tests |
| Every input of xemu's original controller through the extension's driver and the virtual controller; an in-game shortcut and the last-resort reset through it | `make -C kernel test_usb` (`tests/controller_test.py --usb`, in the regression) | xemu, 1.0 layout |
| Halo 2 split screen with a DualSense (port 2), an original controller (port 3) and a Series X pad (port 4) at once, rumble on all three | the 1.6, by hand | user, 2026-12-02 |
| A Mayflash Magic-NS 2 in XInput mode (045E:028E), straight in port 1 | the 1.4, by hand | found, its input read; user, 2027-01-01 |
| Brute Force into a system-link game and Halo 2 to its Quick Options with the virtual pad | xemu | the pilot |
| The 1.0 layout (internal hub) and the original pad's descriptors | the debug kit | descriptors captured |
| `test_memory` | regression | 16 212 pages, unchanged |
| A memory unit straight on a port, in slot A and in slot B: raw reads and writes, mounting, files, saves, formatting, pulled during a read and during a write | XODK's memory unit test title, by hand | xemu, 57 checks at each place |
| The stock dashboard formats a unit and copies a save to it | xemu, by hand | the same 126 writes as without the extension; the volume's table and files complete |
| A 2 GB stick formatted as a unit, straight in port 1, an original controller in port 2: 2 MB of sectors, mounting, every file read | the 1.6 | pass; 2 MB in 3.6 s |
| The unit pulled while the stock dashboard copies to it | xemu, by hand | "The copy failed.", as without the extension |

## 10. Limits and open questions
- **Headsets** in an original controller do not work while the extension runs: their isochronous transfers are not relayed (spec/stock/32 §7.8).
- **Memory units** (§7.1): on a console only a USB stick straight in a port, and only read; writes and the controller's slots in xemu only; no test in the
  regression yet. A unit in a controller needs an original one: the adapters
  of the other pads have no slots.
- **Special original devices** (wheels, flight and arcade sticks, light guns, Steel Battalion's controller, the DVD remote) are XID devices of other kinds:
  the title is always told of a Controller S, so a wheel or stick works only as a pad (its controls as a pad's), and devices whose reports are not 20-byte
  pad reports (Steel Battalion, the remote) do not work. Turn the extension off for them (`enabled = no`, or B held at power-on). The fix: present an original
  device's own descriptors and pass its reports and output through unchanged.
- **Xbox 360 wireless pads** are not supported. A 360 wireless receiver (one interface of class 0xFF, subclass 0x5D, protocol 0x81 per pad slot) worked with
  Linux's driver on a PC, but on the 1.6 its pad linked up and left 38 ms later nearly every time, whatever the driver sent; power on the console's port is
  the suspect (untested with a powered hub).
- **A stuck GIP pad** (seen, no input) needs unplugging; the cause of the second time is open (§8.2).
- **USB1** (0xFED08000) is left to the title; no title checked uses it (spec/stock/32 §2).
- **Older titles** (XDK 4627 and before) on 1.1-1.6 consoles get two empty control endpoints from the kernel's `KeInitializeInterrupt` when they drive
  the real controller (spec/stock/32 §1.3, §12.4). With the extension such a title drives the virtual controller, and the kernel leaves that step out
  (the registers' page is not mapped then); the virtual controller presumably needs no such endpoints (not tested with such a title).
- The cost of a trapped access on hardware is not measured.

## 11. Planned: a USB driver per controller type (`.usb` files)
Status: **proposal**, not built (user, 2026-12-02: a driver per controller type, "highly unlikely someone will use all of them at the same time", each
enabled and disabled as needed; "call the usb drivers oxos_XXXX.usb to make it clear its a usb extension driver"; "keep all the settings directly under the
oxos_usb section ... the driver name is the setting name").

### 11.1 The pieces
Only one piece of code can own USB0 (one register trap, one virtual controller, one driver of the real controller), so the split is at the pad driver:
| File | What | Loaded |
|---|---|---|
| `C:\OXOS\extensions\oxos_usb.xos` | the core: §5-§7 and original pads (§8, always built in) | by the kernel, before each title, while `[oxos_usb] enabled = yes` |
| `C:\OXOS\extensions\oxos_NAME.usb` | one pad driver: the same PE format as a `.xos`, built with the same SDK | by the core as it starts, while its key is `yes` |

Planned drivers (names and grouping open; each is small, so one per controller kind):
| Driver | Pads |
|---|---|
| `oxos_xbox_one.usb` | Xbox One / Series / Elite, wired, and third-party GIP pads (§8.2; today in the core) |
| `oxos_ps5.usb` | DualSense, DualSense Edge (§8.3; today in the core) |
| `oxos_ps4.usb`, `oxos_ps3.usb` | DualShock 4; DualShock 3 (it needs an enable command first) |
| `oxos_xbox_360.usb` | Xbox 360 wired, XInput pads (Logitech, 8BitDo in XInput mode, most PC pads; §8.5, today in the core), the 360 wireless receiver (§10) |
| `oxos_switch.usb` | Switch Pro (a USB handshake first), Switch wired (HORI, PowerA) |
| `oxos_hid.usb` | generic HID / DInput pads, read through a HID report descriptor parser; mappings are guesses |

### 11.2 Settings: the driver's file name is its switch
All in the core's own section of `C:\OXOS\oxos_extensions.ini`; no other settings file:
```ini
[oxos_usb]
extension = oxos_usb.xos
enabled = yes
logging_enabled = no
oxos_xbox_one.usb = yes
oxos_ps5.usb = yes
oxos_xbox_360.usb = no
```
- A key that names a `.usb` file in `C:\OXOS\extensions\` loads it when `yes`; a missing key or `no` leaves it off.
- `[oxos_usb] enabled = no` turns everything off (original pads then go to the title directly, as without the extension). OXOS Setup (spec 39) shows the keys as
  one switch per driver on a Controllers page.
- The release ships every driver it has, its key listed as `no` (or `yes` for the ones in the core today, once they move out: to be decided).

### 11.3 Loading
| Step | What |
|---|---|
| The loader | one new kernel export: load an image the calling extension names, from `C:\OXOS\extensions\`, with the extension loader the kernel already has (a kernel module, spec 43: mapped during every launch, when the core's Start runs), and return its descriptor. No resident cost: titles keep their pages |
| Checks | the same as for an extension (spec 34 §4): format, size, imports from `oxoskrnl.exe` only, the interface version; a driver that fails is skipped and logged, the others load |
| Lifetime | the core's: loaded during its Start, gone when the extensions end |
| Memory | only the drivers switched on take pages from titles (each a page or two); the core alone relays original pads |

### 11.4 The driver interface (versioned)
| Direction | Calls |
|---|---|
| Driver → core (its table) | `Match` (the device and configuration descriptors: claims an interface, or not); `Start` (the device's endpoints, its player); `Input` (an IN packet: becomes a 20-byte original pad report); `Rumble` (the original pad's two motors); `Light` (the player, for a light bar or LEDs); `Stop` |
| Core → driver | control transfers (asynchronous, completed in the frame DPC), frames queued to the OUT endpoint, the player's number, the log |
All run in the core's frame DPC (DISPATCH_LEVEL, 1 ms): no waits, no allocations there; interrupts are the core's alone.

The core logs a pad that no enabled driver claims, with its vendor and product ID ("pad 054C:09CC: enable oxos_ps4.usb"), for the user and for OXOS Setup.

### 11.5 Sources for the new drivers
[OGX-Mini](https://github.com/wiredopposite/OGX-Mini) (wiredOpposite) reads these pads on an RP2040 and presents them as original Xbox controllers: its
wired drivers (`Firmware/RP2040/src/USBHost/HostDriver/`: XboxOG, XboxOne, Xbox360, Xbox360W, PS3, PS4, PS5, PSClassic, SwitchPro, SwitchWired, N64,
DInput, HIDGeneric; `HardwareIDs.h`) are **MIT**-licensed (its Bluetooth parts are Apache-2.0 and BTstack's non-commercial licence: not used), as is the HID
report descriptor parser in it (o0zz). MIT code may go into OXOS (GPL-2.0) with its copyright lines and licence text kept: `THIRD_PARTY_NOTICES.md` and the
README credits name OGX-Mini and its authors (wiredOpposite, OpenStickCommunity / GP2040-CE, Jason Skuby, Ryan Wendland, o0zz). Its Xbox 360 wireless
start-up is also the first thing to compare with ours for the §10 drop.
