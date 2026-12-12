# 32. How the stock kernel and an XDK title reach the OHCI USB controllers

Clean-room behavioural spec for the virtual OHCI controller of spec/oxos_internal/50 (oxos_usb.xos). Sources: Ghidra 12.1.4 analysis through REA
(`procedure_pseudo_code`, `batch_decompile`, `procedure_callers`) and objdump listings of the binaries below, read only to establish behaviour. No code is
reproduced. Addresses are virtual addresses of the reference images; title addresses are Halo 2's unless marked BF (Brute Force). **Status:** what the
virtual controller depends on (§7, §8) was checked with it on hardware: a 1.6 console (root-port layout), the 1.0 debug kit (internal hub) and xemu.

## 0. Sources and what was searched
| Binary | Version | sha256 | Loaded as |
|---|---|---|---|
| `xboxkrnl-4627.exe` | retail kernel 1.0.4627.1 | 6bf7aecdbea49ed67a44214366520b56649f6b395b75ff346d7dd3d7115c407f | PE (.text 0x800102C0, INIT 0x8003CB20) |
| `5838-unpacked/xboxkrnl.exe` | retail kernel 1.0.5838.1 (1.6) | 20adec79555237362a6df1838f69a12a1f7a4b614b099b6fa49889e0e96c1dde | PE |
| `5530-unpacked/xboxkrnl.exe` | retail kernel 1.0.5530.1 | 16a95b58f3464fb8c9a38cdae7823b13b9b78e1b93e3b9173dfdee86e8e26b89 | byte search only (§1.3) |
| `5713-unpacked/xboxkrnl.exe` | retail kernel 1.0.5713.1 | d39084e06ca57340750a68d83b5cefc5c291455dc9639b352ddf410882f02db1 | byte search only (§1.3) |
| Halo 2, retail disc `default.xbe` (primary) | XAPILIB / XBOXKRNL 1.0.5849 | ae485ae668199c33b40750f7742b63e109304b786f3227971e4bc0c1d428e840 | sections laid out at their VAs from 0x10000, wrapped as an ELF with symbols for the kernel thunks (table 0x00411520, retail key) and for every XPP function entry |
| Brute Force, retail disc `default.xbe` (comparison) | XAPILIB / XBOXKRNL 1.0.5233 | ca4060343912df8a928b4b571b3f6a3178a92c9e8c1c830932547f8c088af968 | the same (thunk table 0x00386340) |
| Eight further released titles, the game's own `\default.xbe` | XDK 1.0.3911, 4134, 4361, 4432, 4627, 4831, 5028, 5455 | not listed (titles not named) | only their XPP `KeInitializeInterrupt` / `HalGetInterruptVector` calls, frame-interval and dummy-ED constants (§12.2) |
| `build/tests/controller_test_title/xbox/default.xbe` (an XODK title, clang) | — | 94011bba597a3f8e925514a34c1791a59233f2b9b9905cad70edccbeffa91a41 | objdump with its `bin/main.exe` symbols (§12.3) |
| XDK library binary `libxapi.lib` | — | — | used **only to name functions** (object members `usb_ohcd_*`, `usb_usbd_*`, `usb_hub_hub`, `usb_xid_*`, `usb_mu_*`, `usb_hawk_hawk2`); every behaviour, address, timing and instruction form below comes from the two XBEs |

Code searched:
- **Titles:** the whole `XPP` section (Halo 2: 0x004086C0–0x0041151C, 263 function entries; BF: 0x0037ECA0–0x0038633C, 228 entries): every function
  reached by a call or by a code pointer in data, decompiled, and the two titles compared function by function (154 identical after normalising addresses,
  the rest above 90 % similar except the extra Halo 2 device types; §10). XPP holds the OHCI host driver, the USB core (enumeration), the hub, XID
  (gamepad, keyboard, mouse), memory unit and voice class drivers and the XInput entry points. `.text` was searched for calls into XPP (only XInput entry
  points are called) and both whole images for the dwords 0xFED00000, 0xFED08000 and 0xFE80200C.
- **Kernels:** every immediate 0xFEDxxxxx in both images (only the PCI set-up, spec 23 §3.1), every caller of `HalReadWritePCISpace` (4627: 0x8001E88A,
  0x80055081, 0x80063908 — memory init, detection, PCI set-up), `HalEnableSystemInterrupt`, `HalGetInterruptVector`, `KeConnectInterrupt` and
  `KeInitializeInterrupt` in both, and the large-page set-up of MmInitSystem.
- The titles' OHCI register accesses were enumerated by following the register base (kept at offset 0 of the driver's controller record) through every
  XPP function (§6.10).

## 1. The stock kernel and the controllers (question A1-A3)

### 1.1 Accesses by the kernel
| When | Access | Values | Where (4627 / 5838) |
|---|---|---|---|
| Cold boot, PCI set-up | PCI 0:2.0 (USB0) | command \|= 7 (I/O, memory, bus master); BAR0 0x10 ← 0xFED00000; 0x3C ← 1; 0x3D ← 0; then 0x50 ← 0x0F | spec 23 §3.1 row 7 (4627 0x80063908, 5838 0x80062E24) |
| Cold boot, PCI set-up | PCI 0:3.0 (USB1) | command \|= 7; BAR0 ← 0xFED08000; 0x3C ← 9; 0x3D ← 0; then 0x50 ← 0x30 | spec 23 §3.1 row 8 |
| Quick reboot | none: no PCI write, no register access, no reset or stop of either controller | — | spec 29 §5-6 |
| Title start-up (5530, 5713, 5838 only) | **one OHCI register write, on the title's behalf**: `HcControlHeadED` of the title's controller, see §1.3 | physical address of a kernel dummy ED | 5838 0x80019848, called from `KeInitializeInterrupt` 0x800198FD |
| Ever, otherwise | none. The kernel never reads or writes OHCI memory-mapped registers, never connects IRQ 1 or IRQ 9, and registers no shutdown notification for USB | — | — |

- IRQ 1 and IRQ 9 stay masked in the PICs until a title connects them (HAL phase 0 masks all lines, cold and quick; spec 23 §2.1).
- Before the kernel runs, the 1.6 X-code program uses PCI 0:2.0 0x3C and 0:3.0 0x3C as scratch (spec 24 §2.11, §3); the kernel's set-up overwrites them.

### 1.2 How the register range is reachable for titles (A2)
| Item | Behaviour |
|---|---|
| Mapping | **Permanent kernel mapping, no `MmMapIoSpace`.** MmInitSystem fills PDE 0x3E0–0x3FE with 4 MB pages identity-mapping 0xF8000000–0xFFBFFFFF, value 0xF80000FB + n × 4 MB (present, writable, PWT, PCD, accessed, dirty, PS; supervisor; no global bit), cold and quick (loop bounds 0xC0300F80 / 0xC0300FF8 at 4627 0x8001E8CC / 0x8001E8D9, 5838 0x8001EAD3 / 0x8001EAE0; spec 23 §2.2 step 3). |
| The page with the OHCI registers | PDE **0x3FB** = 0xFEC00000–0xFEFFFFFF, one 4 MB uncached page that also holds AC'97 (0xFEC00000) and the NIC (0xFEF00000). USB0 is 0xFED00000–0xFED00FFF, USB1 0xFED08000–0xFED08FFF. Trapping only the OHCI pages needs this PDE split into a 4 KB page table. |
| What the title uses | the physical address as a pointer (0xFED00000), at CPL 0 through this PDE. The XDK library imports no `MmMapIoSpace`. `MmMapIoSpace(pa, n, RW\|NOCACHE)` for this window would return `pa` itself (spec 09). |

### 1.3 The 5530/5713/5838 dummy-ED hook in `KeInitializeInterrupt` (A1, A3)
- `KeInitializeInterrupt` (ordinal 109, 5838 0x800198CB): when **Vector − 0x30 == 1** (vector 0x31, IRQ 1, USB0) it calls 0x80019848 with
  (ServiceContext, ShareVector). The routine acts only when **ShareVector == 1** and **XboxHardwareInfo.Flags & 0x09 == 0** (flag 0x01 = MCPX revision
  ≤ 0xB3, flag 0x08; spec 24 §6.1). Then, in order:
  1. Two 32-byte records in kernel `.data`, ED-A at 0x80036F00 and ED-B at 0x80036F20 (zero in the image), get their physical addresses
     (`MmGetPhysicalAddress`, 0x8001DDD4).
  2. Each one's first dword ← (old & 0xF808FFFF) | 0x00080000 (max packet size 8, function address 0, endpoint 0, direction from TD, full speed, not skipped,
     general format). Tail and head pointers stay 0 (no TDs).
  3. ED-A +0x0C (NextED) ← physical ED-B; ED-A +0x14 ← physical ED-A; ED-A +0x18 ← virtual ED-B; ED-B +0x14 ← physical ED-B. ED-B's NextED stays 0.
  4. ServiceContext +0x40C ← virtual ED-A (the XDK host driver keeps its control-list head there, §6.8).
  5. **[ServiceContext +0] + 0x20 (`HcControlHeadED`) ← physical ED-A**: the register base read from the caller's record.
- Halo 2 (XDK 5849) and Brute Force (XDK 5233) pass ShareVector = 0 (§6.3, question 13) and add the same two dummy EDs themselves (§4 step 15), so on
  them the hook does nothing. Titles built with XDK 4627 or older libraries pass ShareVector = 1 and get the dummy EDs from the kernel (§12.2).
- Present (same byte pattern) in the 5530, 5713 and 5838 images; absent in 4627, 4817 and 5101. 4627's `KeInitializeInterrupt` (0x800195F0) only fills
  the interrupt object.
- **Ours** (`kernel/src/core/interrupts.cpp`): the same five steps under the same conditions (vector 0x31, ShareVector 1, flags 0x09 clear), and two more
  conditions. The context must be mapped memory, its word at +0x40C included, with 0xFED00000 as its first word: a caller's context that is not the
  library's controller record is not written to. And the page of the register must be mapped: while the virtual controller of spec/oxos_internal/50
  holds that page the step is left out, and the title's driver runs as it does on a 1.0 console. Unit test `Interrupt.UsbControlEndpoints`; on a 1.6
  console a title built with a 3911 library got the two endpoints at its start (the serial log's `usb:` line) and its pad worked.

### 1.4 Kernel exports and data the USB library relies on (A3)
| Export | Use (Halo 2 call sites; Brute Force the same set) |
|---|---|
| `XboxHardwareInfo` | +5 McpRevision: **no USB at all if it is 0xA1** (0x0040918A); Flags bit 0: root-port numbering (§7.5) and the two dummy control EDs (§4 step 15) |
| `HalGetInterruptVector(1, &irql)` | vector 0x31, IRQL 25 (0x30 + level, IRQL 0x4A − vector; spec 06) |
| `KeInitializeInterrupt` / `KeConnectInterrupt` | one interrupt object (0x0055F040 + 0x70 × index), routine 0x0040F07C, context = controller record, the vector and IRQL above, mode 0 (**level-sensitive**), ShareVector 0. The kernel's connect fails if the vector already has a handler; `HalEnableSystemInterrupt` sets the ELCR bit of a level-sensitive line and unmasks it (4627 0x80014FE4) |
| `KeInitializeDpc` / `KeInsertQueueDpc` | one DPC per controller (0x0040F750), queued only by the interrupt routine |
| `HalRegisterShutdownNotification` | one record, priority 1, routine 0x0040DA66 (§6.9); runs at `HalReturnToFirmware(2)` (spec 29 §1) |
| `MmAllocateContiguousMemory(size)` | **one** block for HCCA, EDs and TDs, size rounded up to pages (alignment: page, the highest free run; spec 09); then `MmLockUnlockBufferPages` and **one** `MmGetPhysicalAddress` that sets a constant virtual-minus-physical offset used for every descriptor (0x00409463) |
| `MmGetPhysicalAddress`, `MmLockUnlockBufferPages`, `MmLockUnlockPhysicalPage` | transfer buffers (per page) and isochronous buffers |
| `KeStallExecutionProcessor(10)` | the only busy wait: 10 µs after the host-controller reset |
| `KeDelayExecutionThread` | 20 ms after asking a suspended controller to resume (§6.4 step 2); 1 ms waits while an isochronous stream stops |
| `KeInitializeTimerEx`, `KeSetTimer`, `KeCancelTimer`, `KeQuerySystemTime` | the enumeration and hub timers of §7.6 |
| `KeRaiseIrqlToDpcLevel`, `KfRaiseIrql`, `KfLowerIrql` | list and queue manipulation at DISPATCH_LEVEL; the shutdown routine raises to the device IRQL |
| `ExAllocatePoolWithTag` | the controller record ('USBD', 0x44425355, 0x4E0 + 0x18 bytes), class-driver records |
| `ObReferenceObjectByHandle`, `ObfDereferenceObject` | the optional completion event a title passes with an XInputSetState request (§7.7) |
| not imported | `MmMapIoSpace`, `HalReadWritePCISpace`, `HalEnableSystemInterrupt`, `KeDisconnectInterrupt` |

## 2. Which controller the title drives (B4)
| Item | Behaviour (Halo 2 0x0040918A; BF 0x0037F6D0) |
|---|---|
| Controllers used | **only USB0**: register base 0xFED00000, size 0x1000, IRQ 1. USB1 (0xFED08000, IRQ 9) is not referenced anywhere in either XBE. |
| Discovery | fixed constants; no PCI configuration read, no BAR read |
| Condition | skipped entirely when McpRevision == 0xA1 |
| Interrupt | `HalGetInterruptVector(1)`, then `KeInitializeInterrupt` (call 0x004092F8; BF 0x0037F83E) with routine 0x0040F07C, the controller record as context, that vector and IRQL, **mode 0 (level-sensitive), ShareVector 0**, then `KeConnectInterrupt` |
| Order at start-up | the class drivers' init routines, the resource count, the descriptor block (0x0040917E → 0x00409463), then the controller (0x0040918A → record 0x00408CD0 → set-up 0x004091CC); called once from the start-up routine 0x00408A4C (XInitDevices path; member `usb_usbd_usbd`, `usb_ohcd_ohcd`) |

## 3. Descriptor memory (B8)
| Item | Behaviour (0x00409463; member `usb_ohcd_pool`) |
|---|---|
| Block | one contiguous allocation, zero-filled, page aligned, write-back cached (no flushes anywhere: the MCPX snoops) |
| HCCA | the first 256 bytes of the block (so 256-byte aligned); interrupt table all zero at start |
| Pools after it | a free list of EDs (0x30 bytes each; isochronous EDs 0x30 + 0x40 × N bytes, the ITD ring in front of the ED) and a free list of TDs (0x20 bytes) |
| Physical addresses | virtual − constant offset (the offset is 0x80000000 with the stock kernel's contiguous mapping) |
| Software fields | ED +0x10 flags, +0x11 transfer type (0 control, 1 isochronous, 2 bulk, 3 interrupt), +0x12 tree node, +0x13 interval, +0x14 own physical address, +0x18 next ED (virtual), +0x1C frame stamp, +0x20 pending count, +0x22 bandwidth; TD +0x10 own physical, +0x14 ED, +0x18 request, +0x1C.. flags |

## 4. Register-level initialisation, in order (B5)
Halo 2 0x004091CC (BF 0x0037F712); register offsets from the base. All accesses are 32-bit.

| # | Address | Register | Access | Value / condition |
|---|---|---|---|---|
| 1 | 0x0040968F | HcRevision (0x00) | read | **value ignored** (no check) |
| 2 | 0x0040969E | HcControl (0x04) | read | if InterruptRouting (bit 8) is set: HcCommandStatus \|= OwnershipChangeRequest (0x08) (read 0x004096AB, write 0x004096B1), then read HcControl until bit 8 clears, **no time limit** (0x004096B6). Else if HCFS is Resume (1) or Suspend (3): write HcControl with HCFS = Resume (0x004096D5) and wait 20 ms (`KeDelayExecutionThread`, relative −200 000). Reset (0) or Operational (2): nothing |
| 3 | 0x0040920E | HcRhDescriptorA (0x48) | write | 0x00001200 (NoPowerSwitching, NoOverCurrentProtection, POTPGT 0) |
| 4 | 0x00409215 | HcRhDescriptorB (0x4C) | write | 0 |
| 5 | 0x0040921C | HcRhStatus (0x50) | write | 0x80000000 (ClearRemoteWakeupEnable) |
| 6 | 0x00409234 | HcCommandStatus (0x08) | read | (then raise to DISPATCH_LEVEL) |
| 7 | 0x00409249 | HcCommandStatus | write | read value \| 1 (HostControllerReset) |
| 8 | — | — | wait | **10 µs** (`KeStallExecutionProcessor`); the reset bit is **not** polled |
| 9 | 0x00409636 | HcHCCA (0x18) | write | physical HCCA |
| 10 | 0x0040963D–0x00409656 | 0x1C, 0x20, 0x24, 0x28, 0x2C, 0x30 | write | 0 each (also the read-only HcPeriodCurrentED and HcDoneHead) |
| 11 | 0x00409668 | HcPeriodicStart (0x40) | write | 0x2A29 (10793) |
| 12 | 0x00409684 | HcLSThreshold (0x44) | write | 0x620 (1568: the bandwidth routine 0x0040B054 for 8 bytes, interrupt, low speed) |
| 13 | 0x0040925B | HcControl | write | **0xBE**: ControlBulkServiceRatio 2 (3:1), PeriodicListEnable, IsochronousEnable, ControlListEnable, BulkListEnable, HCFS Operational |
| 14 | 0x00409262 / 0x0040927F | HcFmInterval (0x34) | read, write | FI = **0x2ED8 (11992)**, FSMPS = 0x2772 (10098), FrameIntervalToggle inverted, bits 14-15 kept |
| 15 | 0x0040EC47 (via 0x0040EC0D) | HcControlHeadED (0x20) | write ×2 | only when XboxHardwareInfo.Flags bit 0 is clear: two empty dummy control EDs (dword 0 = 0x00080000, MPS 8, no TDs) put at the list head; every later control ED is inserted in front of them (§6.4) |
| 16 | — | — | — | lower IRQL; connect the interrupt (§2); register the shutdown notification |
| 17 | 0x00409332 | HcInterruptEnable (0x10) | write | **0x80000033**: MasterInterruptEnable, SchedulingOverrun, WritebackDoneHead, UnrecoverableError, FrameNumberOverflow |
| 18 | 0x004093E8 / 0x004093F8 | HcRhStatus | read, write | written back as (read & 0xFFFF0000) |
| 19 | 0x0040940F / 0x0040942A | HcRhPortStatus[1..4] (0x54..0x60) | read, write per port | written back as (read & 0xFFFF0000): acknowledges every change bit present; ports with CurrentConnectStatus are recorded as "changed and connected" |
| 20 | 0x0040943D | HcInterruptEnable | write | 0x40 (RootHubStatusChange) |
| 21 | 0x00409451 | — | — | at DISPATCH_LEVEL, the recorded connected ports go through the arrival path (§7.1) |

Steps 18-21 are the root-hub start-up 0x004093B3 (member `usb_ohcd_roothub`).
- The port count is **fixed at 4** (record +0x460); HcRhDescriptorA.NDP is never read. No port is powered or reset here; no PowerOnToPowerGoodTime wait.
- HcFmNumber, HcFmRemaining, HcPeriodCurrentED, HcControlCurrentED, HcBulkCurrentED and HcDoneHead are **never read**. HcRevision is read once and ignored.
- Never enabled: ResumeDetected (0x08), OwnershipChange (0x40000000). StartOfFrame (0x04) is enabled on demand (§6.6).

## 5. Root-hub ports (B6)
| Event | Behaviour (Halo 2; member `usb_ohcd_roothub`) |
|---|---|
| Status-change interrupt | DPC → 0x0040EB31: one discarded read of port 1 (0x0040EB46); then for each of the 4 ports: read HcRhPortStatus (0x0040EB65); if **PortResetStatusChange** (bit 20) and a reset is pending, cancel its watchdog and report completion with "low speed" = LowSpeedDeviceAttached (bit 9); if **ConnectStatusChange** (bit 16), record the port as changed and, with CurrentConnectStatus (bit 0), as connected; **write back (read & 0xFFFF0000)** (0x0040EBD4), which clears every change bit that was set (CSC, PESC, PSSC, OCIC, PRSC). Then the change list goes to 0x0040EA0D. |
| Connect / disconnect (0x0040EA0D) | changed and now disconnected, known device → removal. Changed and connected: a known device is removed first (re-plug), then the arrival path (§7.1). PortEnableStatus is not looked at. |
| Port reset (0x0040EA9C) | one write to HcRhPortStatus[n] (0x0040EAC3): **low 16 bits 0x0010 (SetPortReset)**; the upper 16 bits are a leftover value (the upper half of the caller's controller-record pointer, so bits 16-20 may be 1 and then clear change bits). Then a **100 ms** watchdog (relative −1 000 000); on expiry (0x0040EB06) the reset is reported failed (0x80000600). |
| Port disable (0x0040EAE9) | one write (0x0040EAFE): low 16 bits 0x0001 (ClearPortEnable), upper half leftover from a scratch register; after a failed enumeration (§7.1) |
| PRSC with nothing pending | cleared, ignored |
| Debounce / timing | no wait between connect and reset other than the 100 ms arrival delay of §7.1; 10 ms after the reset completes (§7.1) |

## 6. Interrupt routine, DPC and lists (B7, B8)

### 6.1 Interrupt routine (0x0040F07C; member `usb_ohcd_isr`), at IRQL 25
1. Read HcInterruptEnable (0x0040F089), read HcInterruptStatus (0x0040F08C). If (status & enable) == 0 or MasterInterruptEnable is clear: return "not mine".
2. Write HcInterruptDisable (0x14) ← 0x80000000 (0x0040F0A2).
3. SchedulingOverrun (bit 0): write HcInterruptStatus ← 1.
4. FrameNumberOverflow (bit 5): update the driver's 32-bit frame count from the HCCA frame number (HCCA +0x80, read from RAM, bit 15 against the stored
   high part) and write HcInterruptStatus ← 0x20.
5. Anything else left: store it, queue the DPC. Nothing left: write HcInterruptEnable ← 0x80000000. Return "mine".

### 6.2 DPC (0x0040F750)
1. Frame-interval tuning (§6.7).
2. WritebackDoneHead (bit 1): read the done list from **HCCA +0x84** (RAM), masked with 0xFFFFFFF0 — **bit 0 is ignored** (the routine reads HcInterruptStatus
   itself, never relying on the done-head flag); write 0 to HCCA +0x84; reverse the list and complete each TD (general or isochronous by a TD software flag);
   write HcInterruptStatus ← 2 (0x0040F7C4); write HcCommandStatus ← 6 (ControlListFilled, BulkListFilled; 0x0040F7CD).
3. StartOfFrame (bit 2): write HcInterruptStatus ← 4 and HcInterruptDisable ← 4.
4. Read the 32-bit frame number (HCCA +0x80 and the stored high part); process the three "remove at the next frame" queues (aborts, endpoint closes,
   isochronous stops; 0x0040F497, 0x0040F5EF, 0x0040F676). If any request still waits: HcInterruptStatus ← 4 and HcInterruptEnable ← 4 (StartOfFrame on).
5. RootHubStatusChange (bit 6): §5, then HcInterruptStatus ← 0x40.
6. Any other bit left (e.g. UnrecoverableError 0x10): written to HcInterruptStatus (acknowledged, no recovery).
7. HcInterruptEnable ← 0x80000000.

There is **no polling**: the DPC is queued only by the interrupt routine; no timer reads a controller register.

### 6.3 Interrupt connection
Vector 0x31, IRQL 25, level-sensitive, ShareVector 0 (question 13: both titles), one interrupt object per controller (§1.4, §2). The routine depends on the
line staying asserted while (status & enable & MIE) is non-zero and dropping when it writes MIE off.

### 6.4 Endpoint descriptors (ED) the driver builds (0x0040D74F; isochronous 0x0040F878; member `usb_ohcd_ohcd`, `usb_ohcd_isoch`)
| Field | Value |
|---|---|
| FunctionAddress, EndpointNumber | from the request |
| Direction | control: 00 (from TD); others: IN 10 / OUT 01 from bit 7 of the endpoint address |
| Speed | low-speed flag of the device (from LSDA at reset, §5) |
| sKip | **set when the ED is created**; cleared when a transfer is queued on it (0x0040FF8C) and set again to take the ED off the schedule (§6.6) |
| Format | 0 for control, bulk, interrupt; **1 for isochronous** (with sKip) |
| MaximumPacketSize | from the request (XID endpoints are opened with 32, §7.4) |
| TailP / HeadP | 0 for an idle general ED; an isochronous ED points at its own ITD ring |
| Control and bulk lists | new EDs are inserted **at the list head**: HcControlHeadED / HcBulkHeadED ← new ED (0x0040EC0D, store at 0x0040EC47); removing the head ED writes its successor (0x0040EC4A, store at 0x0040EC95) |
| Dummy control EDs | §4 step 15 (Flags bit 0 clear): two empty control EDs (MPS 8, address 0, no TDs) inserted first, so they stay at the **tail** of the control list behind every later ED |

### 6.5 Periodic schedule (0x0040ED27, 0x0040ECB0; member `usb_ohcd_schedule`)
- A binary tree of 63 nodes kept in the controller record (32 leaves = HCCA interrupt-table entries, then 16, 8, 4, 2, 1). Each HCCA entry holds the
  physical address of the first ED of its leaf's chain (bit-reversed 5-bit leaf index), and chains link towards the root through NextED.
- **Interrupt EDs**: interval = the largest power of two ≤ the requested interval, at most 32; the node is the least-loaded one of that level.
- **Isochronous EDs**: the root (every frame), behind all interrupt EDs.
- Bandwidth admission: per node a load sum in bit times; limit 0x236F (9071) per frame (record +0x414); cost = ((MPS + overhead) × 56) / 6, overhead 9
  isochronous, 13 interrupt, 0 others, × 8 for low speed. Over the limit: error 0x80000800.

### 6.6 Transfer descriptors (0x0040FF8C; member `usb_ohcd_transfer`) and removal at the next frame
| Item | Value |
|---|---|
| Control transfer | SETUP TD: ConditionCode 0xE (not accessed), toggle DATA0 from TD, DelayInterrupt 7, DP SETUP; data TDs: toggle DATA1/DATA0 alternating from TD, DI 7, direction from the request, BufferRounding on the last data TD when short transfers are allowed; status TD: opposite direction (IN for no-data and OUT-data transfers), toggle DATA1, **DI from the request** |
| Bulk / interrupt | TDs with CC 0xE, DI 7 except the last (DI from the request), toggle from the ED's carry |
| Buffers | at most two physical pages per TD (CBP and BE from `MmGetPhysicalAddress` per page) |
| Queue | TDs written from the current TailP TD on, a new empty TD becomes TailP; then HcCommandStatus ← 2 (control, 0x00410269) or 4 (bulk, 0x0041027C); nothing for periodic |
| Isochronous TD | 64 bytes (32 hardware); FrameCount ≤ 8 frames; PSW n = 0xE000 \| offset; StartingFrame = current frame + 1, or continuing from the last scheduled frame if that is later (0x0040FAF2) |
| Abort / close / stop | set sKip, stamp the ED with frame + 1, write HcInterruptStatus ← 4 and HcInterruptEnable ← 4 (0x0040DA29); at a later StartOfFrame DPC (frame number greater than the stamp) the TDs are taken off (their CC set to "not accessed"), the requests completed as cancelled (0xC000000F), the ED freed or unskipped |

### 6.7 Frame-interval tuning against the audio clock (0x0040F136) — timing-sensitive
- On every DPC, when at least 20 frames have passed since the last check: read the frame number (HCCA, RAM) and **APU register 0xFE80200C** (absolute
  address, interrupts off, 0x0040F14D), compute drift = frame × 48 − APU count, in units of 48 (1 ms of 48 kHz samples).
- First check, or a jump of more than 3 ms: only store the reference. Same drift as last time: nothing, except every 25 000 frames when it is non-zero.
- Otherwise, if the drift grew in the positive direction: FI + 1, at most **12000**; in the negative direction: FI − 1, at least **11985**. Read
  HcFmInterval (0x0040F202) and write it back with the new FI and **FrameIntervalToggle inverted** (0x0040F241).
- So a title writes HcFmInterval repeatedly while it runs; it never reads HcFmNumber or HcFmRemaining.

### 6.8 The controller record (offsets the kernel hook of §1.3 relies on)
+0x000 register base; +0x008 HCCA (virtual); +0x00C.. periodic tree; +0x40C control-list head (virtual); +0x410 bulk-list head; +0x414 bandwidth limit;
+0x418 frame-number high part; +0x438 pending interrupt bits; +0x440 DPC; +0x45C controller index; +0x460 port count (4); +0x461 connected-port bitmap;
+0x470/+0x474 pending port-reset callback; +0x478 timer; +0x4A0 timer DPC; +0x4C0 shutdown record. The same in both titles.

### 6.9 Shutdown notification (0x0040DA66; BF 0x003838C9)
At `HalReturnToFirmware(2)` (title exit or launch): raise to the device IRQL, **HcInterruptDisable ← 0x80000033** (0x0040DA85), **HcControl ← 2**
(0x0040DA8E: HCFS UsbReset, all lists off, ratio 3:1), lower. Nothing else: HcHCCA keeps pointing into the ended title's memory. This is the only place the
controller is stopped; the stock kernel itself stops nothing (§1.1).

### 6.10 Instruction forms that touch the OHCI registers (B10)
All 59 instructions (Halo 2; the same functions in BF) access **32 bits**. None is 8- or 16-bit, none is a read-modify-write instruction with the register
as its destination (every RMW is a load, a register operation, a store), no string instruction (`movs`, `stos`) and no absolute-address form touches the
registers.

| Form | Count | Where (Halo 2) |
|---|---|---|
| 32-bit load into a general register; address = base register + 8-bit displacement | 8 | 0x0040969E, 0x004096AB, 0x00409234, 0x00409262, 0x004093E8, 0x0040F089, 0x0040F08C, 0x0040F202 |
| 32-bit load into a general register; address = base register, no displacement | 4 | 0x0040968F (HcRevision), 0x0040940F (port loop pointer), 0x0040EB46, 0x0040EB65 |
| 32-bit store from a general register; address = base register + 8-bit displacement | 23 | init 0x004096B1, 0x004096D5, 0x00409249, 0x0040927F, 0x004093F8, 0x00409636–0x00409656 (7), 0x00409684; interrupt routine 0x0040F0A2, 0x0040F0A7; 0x0040F241; DPC 0x0040F7E1, 0x0040F7E4, 0x0040F82E, 0x0040F833, 0x0040F855; 0x0040DA57, 0x0040DA5C |
| 32-bit store of a 32-bit immediate; address = base register + 8-bit displacement | 17 | 0x0040920E, 0x00409215, 0x0040921C, 0x0040925B, 0x00409332, 0x00409668, 0x0040943D; 0x0040F0D6, 0x0040F100; DPC 0x0040F7C4, 0x0040F7CD, 0x0040F847, 0x0040F85A; shutdown 0x0040DA85, 0x0040DA8E; 0x00410269, 0x0041027C |
| 32-bit store from a general register; address = base register, no displacement (pointer to a port register or to HcControlHeadED / HcBulkHeadED computed beforehand) | 4 | 0x0040942A, 0x0040EBD4, 0x0040EC47, 0x0040EC95 |
| 32-bit store from a general register; address = base register + index register × 4 + 8-bit displacement (0x50) | 2 | 0x0040EAC3 (port reset), 0x0040EAFE (port disable) |
| 32-bit `test` of a general register against memory; address = base register + 8-bit displacement | 1 | 0x004096B6 (ownership wait; runs only if HcControl.IR is set) |

Every base register is a 32-bit general register other than ESP (EAX, EBX, ECX, EDX, ESI seen). The kernel hook of §1.3 adds one more site of the third
form (5838 0x800198C4).

## 7. Enumeration and class drivers (B9, B12, B14)

### 7.1 Arrival and the enumeration state machine (USB core, one device at a time; member `usb_usbd_tree`)
| Step | What | Timing / check | Halo 2 |
|---|---|---|---|
| 1 | device record created with a retry budget of 5; if no enumeration runs, a 100 ms timer starts it; else it is queued with "now + 100 ms" (`KeQuerySystemTime`) | 100 ms (−1 000 000) | 0x0040C295 |
| 2 | port reset: root port §5, hub port SET_FEATURE(PORT_RESET) §7.3 | watchdog 100 ms root, 500 ms hub | 0x0040C47F |
| 3 | reset done: remember low speed; **10 ms** reset recovery | −100 000 | 0x0040C37B |
| 4 | open endpoint 0 at address 0, MPS 8; **GET_DESCRIPTOR(DEVICE), wLength 8**: 80 06 0100 0000 0008 | watchdog **5 s** for each request (−50 000 000, 0x0040C359) | 0x0040CC94 |
| 5 | accept only: ≥ 8 bytes received, bLength 8 or 18, bDescriptorType 1, bMaxPacketSize0 ≤ 64; **the 18-byte device descriptor is never read**; VID/PID never looked at | — | 0x0040CA72 |
| 6 | lowest free address 1-127; **SET_ADDRESS**: 00 05 addr 0000 0000 | 5 s | 0x0040CA72 |
| 7 | close endpoint 0 at address 0; **2 ms** set-address recovery | −20 000 | 0x0040C84D, 0x0040C3CC |
| 8a | bDeviceClass 0: open endpoint 0 at the new address with bMaxPacketSize0; **GET_DESCRIPTOR(CONFIGURATION), wLength 0x50**: 80 06 0200 0000 0050; accept only wTotalLength ≤ 80 **and equal to the bytes received** | 5 s | 0x0040CE4D, 0x0040CD94 |
| 9a | **SET_CONFIGURATION(bConfigurationValue)**: 00 09 value 0000 0000; then the first interface descriptor is found; one interface (or composite support off): the device gets the class driver of that interface (key: interface class, subclass, protocol, 0xFF = any) | 5 s | 0x0040CB4D |
| 8b | bDeviceClass ≠ 0: no configuration read here; class 9 → hub driver (§7.3), other classes → driver by device class | — | 0x0040CE4D |
| fail | the port is disabled (root: §5; hub: CLEAR_FEATURE(PORT_ENABLE)); if the budget is not 0 the device is queued again with budget − 1 (up to 6 attempts); descriptor validation failures end it (budget 0) | — | 0x0040C719 |

### 7.2 Class drivers (table in XPP data)
| Key (byte 0 0x82 = by interface, 0x81 = by device; class; subclass; protocol) | Driver (init / add / remove) |
|---|---|
| 82 58 FF FF (XID) at 0x00408824, and 82 03 FF FF (HID) at 0x0040883C | XID: 0x00408A4C / 0x0040AE42 / 0x0040A823 (member `usb_xid_xid`) |
| 82 08 FF FF at 0x004087B8 | memory unit: 0x00408940 / 0x00409C55 / 0x00409DF4 (member `usb_mu_mu`) |
| 82 79 FF FF at 0x004088E0, 82 78 FF FF at 0x004088F8 | voice: 0x0040975D / 0x004104A8 / 0x00411295 (member `usb_hawk_hawk2`) |
| 81 09 00 00 at 0x0040886C | hub: 0x00409347 / 0x0040E92B / 0x0040E314 (member `usb_hub_hub`) |

### 7.3 Hub driver (Duke's internal hub; also the 1.0 console's internal hub)
1. Open endpoint 0; **GET_DESCRIPTOR(CONFIGURATION), wLength 0x30**: 80 06 0200 0000 0030; accept wTotalLength ≤ 48 and ≤ bytes received; take the first
   endpoint descriptor; packet size = wMaxPacketSize if < 5, else 4 (0x0040E92B and its completion). Watchdog 10 s.
2. Open that interrupt endpoint with **interval 16 ms** (the descriptor's bInterval is ignored); **SET_CONFIGURATION**: 00 09 value.
3. **GET_DESCRIPTOR(HUB)**: A0 06 2900 0000 0008 (0x0040E789); ports = bNbrPorts, at most 7 (0x0040E6DE). A 75 ms timer keeps the enumeration status busy.
4. **SET_FEATURE(PORT_POWER)** per port: 23 03 0008 port 0000, ports 1..n in turn (0x0040E6DE onwards).
5. Status-change interrupt transfer on the hub endpoint; for each changed bit: hub (bit 0): GET_STATUS(hub) A0 00 0000 0000 0004; port n: **GET_STATUS(port)**
   A3 00 0000 n 0004 (0x0040E55B). Up to 4 tries per request, then the hub is dropped.
6. Port change bits handled one per round, each acknowledged with CLEAR_FEATURE (23 01 feature port): C_PORT_CONNECTION (0x10) → arrival or removal by
   PORT_CONNECTION; C_PORT_ENABLE (0x11); C_PORT_SUSPEND (0x12); C_PORT_OVER_CURRENT (0x13); C_PORT_RESET (0x14) → reset reported failed unless PORT_ENABLE
   is set and PORT_RESET clear; low speed from PORT_LOW_SPEED (0x0200) (0x0040DEE1).
7. Port reset for a child: **SET_FEATURE(PORT_RESET)** 23 03 0004 port 0000, watchdog 500 ms; port disable after a failure: CLEAR_FEATURE(PORT_ENABLE) 23 01
   0001 port 0000 (0x0040E092). Watchdogs: 10 s / 75 ms / 500 ms (0x0040DE7E).

### 7.4 XID driver: what makes a device a gamepad
1. The interface needs an **interrupt IN endpoint** (its wMaxPacketSize low byte is kept); an interrupt OUT endpoint is optional (0x0040AE42).
2. **GET_DESCRIPTOR(XID)**: **C1 06 4200 iface 0010** (16 bytes), watchdog 5 s.
3. Accept (0x0040AAFE): request success, ≥ 8 bytes received, bLength ≥ 8, bDescriptorType **0x42**, byte 2 (bcdXid low byte) non-zero; bType (byte 4) must be
   in the XID type table (gamepad entry 0x00408730: bType **1**, at most 4 devices); bMaxInputReportSize (byte 6) **2..32** and ≤ the IN endpoint's packet
   size; with an OUT endpoint, bMaxOutputReportSize (byte 7) ≤ the OUT packet size. bSubType (byte 5) is stored for XInputGetCapabilities. A Duke (20-byte
   input, 6-byte output, 32-byte endpoints) passes.
4. If the XID request fails on an HID interface: protocol 1 (keyboard) gets SET_PROTOCOL 21 0B 0000 iface 0000 then SET_IDLE 21 0A 0000 iface 0000; protocol
   2 (mouse) SET_IDLE only (0x0040AA20). Otherwise the device is rejected.
5. **XInputOpen** (0x00409932 → 0x0040ABF2; member `usb_xid_xidinp`): open the IN endpoint (type interrupt, MPS **32**, interval from the polling parameters;
   default for the gamepad (0x0040872C): auto-poll on, interrupt-OUT **off**, input interval **8 ms**), and an OUT endpoint only if the polling parameters
   ask for interrupt OUT. Halo 2 and BF pass no polling parameters, so they get the defaults. Then **GET_REPORT** A1 01 0100 iface len (len =
   bMaxInputReportSize, 20), waiting 50 ms (0x0040A4F7) and then cancelling it and waiting for the cancel (skipped for types with table flag 0x40). Then the
   first interrupt-IN transfer of len bytes; each completion copies the report (bytes 2.. into the 18-byte state; analog-button bytes below 0x20 read as 0,
   0x0040A3F5) and re-arms it (0x0040A297).
6. Interrupt-IN error (0x0040A297): CLEAR_FEATURE(ENDPOINT_HALT) 02 01 0000 ep 0000, reset the ED's halt/toggle, re-arm; after 4 errors in a row the device
   is dropped.
7. **XInputGetCapabilities** (0x00409994): C1 01 0200 iface (out size + 2), then C1 01 0100 iface (in size + 2) (skipped for types with table flag 0x01).
8. **XInputGetState** (0x00409B6C) only copies the last report; it sends nothing.

### 7.5 Which port is which controller (0x0040B60B, 0x0040B46A, 0x0040B5C9) — identity-sensitive
- **Flags bit 0 clear** (MCPX ≥ 0xB4: consoles 1.1-1.6): a device at root port r (1-4) is controller **((r − 1) XOR 2)**: root 3 = port 1, root 4 = port 2,
  root 1 = port 3, root 2 = port 4. A device behind a hub on that root port takes its slot from its port on that first hub: hub port 3 = "bottom" slot
  (+0x10), hub ports 1, 2, 4 = the plain index (the Duke: pad on port 1, top slot port 2, bottom slot port 3); hub port > 4 is not usable. A hub behind a
  hub is not usable (unless a library switch is set); root port > 4 is not usable.
- **Flags bit 0 set** (MCPX ≤ 0xB3, the 1.0 console): the device at **root port 1 must be a hub** (the internal hub); its ports then map as root ports above.
  Anything else on the root ports is not usable.

### 7.6 Timers (relative, 100 ns units)
| Value | Time | Use |
|---|---|---|
| −1 000 000 | 100 ms | arrival delay (debounce) before the reset; root-port reset watchdog |
| −100 000 | 10 ms | reset recovery |
| −20 000 | 2 ms | set-address recovery |
| −50 000 000 | 5 s | each enumeration request; XID descriptor request |
| −500 000 | 50 ms | GET_REPORT at XInputOpen |
| −100 000 000 / −750 000 / −5 000 000 | 10 s / 75 ms / 500 ms | hub configuration watchdog / hub settling / hub port reset and disable watchdog |
| −200 000 | 20 ms | controller resume (§4 step 2) |
| −10 000 | 1 ms | waits while an isochronous stream stops |

### 7.7 Rumble: XInputSetState (question 12)
| Item | Behaviour |
|---|---|
| Entry | XInputSetState 0x00409BDF (BF 0x0037FE22; member `usb_xid_xidinp`): refused (error 0x57) for types with table flag 0x20; otherwise sets the report header in the title's feedback block: **report ID 0**, **length = the type's output size + 2 = 6** for the gamepad (output state 4 bytes, type entry +0x0C → 0x00408724) |
| Report | 6 bytes: 0x00, 0x06, left motor (16-bit, little-endian), right motor (16-bit) — the two 16-bit values the title wrote. With report ID 0 the length is cut to the device's bMaxOutputReportSize. Types with table flag 0x02 send the data without the 2-byte header. |
| Path (0x0040A8F2, member `usb_xid_xid`) | **no interrupt OUT endpoint open** (the default, and so in Halo 2 and BF): a control transfer on endpoint 0, **SET_REPORT 21 09 0200 iface 0006** with the 6 bytes as data. With an OUT endpoint open (polling parameters asked for it): an interrupt-OUT transfer of the 6 bytes on that endpoint, its interval from the polling parameters. |
| Completion (0x0040A689) | a stall on the interrupt-OUT path → CLEAR_FEATURE(ENDPOINT_HALT) 02 01 0000 out-ep 0000 (0x0040A480), then the request completes; otherwise the title's status word and optional event are set |
| Rate | one request per call; the library does not throttle. Halo 2's rumble routine (0x00124EE0, entered by a jump from 0x00124993) calls it for each open pad only when that pad's previous request is no longer pending (status 0x3E5 = pending), sending both motor values as 0 while one of its game-state flags is set. How often the routine runs is not established. |
| Device state | the device must not be removed (else error 0x48F) and must have an output size ≠ 0 (else error 0x32) |

### 7.8 Memory units and the voice device (question 14, for later phases)
| Device | Endpoints and requests |
|---|---|
| Memory unit (class 8; 0x00409C55, members `usb_mu_mu`, `usb_mu_mrb`, `usb_mu_disk`) | one **bulk IN** and one **bulk OUT** endpoint; bulk-only transport: a 31-byte command block "USBC" on bulk OUT (0x0040D46C), data on bulk IN/OUT, a 13-byte status "USBS" on bulk IN (checked at 0x0040D160). SCSI commands: READ(10) 0x28, WRITE(10) 0x2A (0x0040BAB8, 0x0040BC9E, 0x0040BFE8), READ CAPACITY(10) 0x25 (0x0040BE19), VERIFY(10) 0x2F (0x0040B969). Error recovery (0x0040D50E): **Bulk-Only Mass Storage Reset 21 FF 0000 iface 0000**, then CLEAR_FEATURE(ENDPOINT_HALT) 02 01 0000 ep 0000 on the bulk endpoints. Slot from the hub port (§7.5). |
| Voice / Communicator (classes 0x78 and 0x79; 0x004104A8, member `usb_hawk_hawk2`) | each interface has **one isochronous endpoint**: IN if present, else OUT (presumably microphone and speaker); the interface's subclass byte must be 0 or 1. Vendor requests on endpoint 0, each between an open and a close of the default endpoint: **41 03 (0x100 \| rate code) 0000 0000** (sample rate, 0x00410646) and **41 03 value 0001 0000** (gain control, 0x00410755). The stream (0x0041088C): an isochronous ED at the periodic root with a ring of ITDs (§6.6), one packet per 1 ms frame of up to the endpoint's packet size, started at the next frame. |

## 8. What a virtual controller must reproduce (B11)
| Item | Why |
|---|---|
| HCCA frame number (HCCA +0x80) advancing once per ms, in step with real time | the driver's only clock: removal "at the next frame", isochronous StartingFrame, the 20-frame tuning check |
| FrameNumberOverflow (bit 5) when frame bit 15 toggles, if enabled | the driver's 32-bit frame count; without it removals compare against a wrapped count |
| StartOfFrame (bit 2) each frame while enabled | the abort / close / isochronous-stop paths wait for it |
| WritebackDoneHead with HCCA +0x84 written, no new done head until bit 1 is cleared | the DPC reads HCCA, not HcDoneHead; bit 0 of HCCA +0x84 is ignored; it reverses the list itself |
| RootHubStatusChange with CSC on plug/unplug and **PRSC within 100 ms of the reset write**, LSDA correct | otherwise the reset is reported failed and retried |
| A level-sensitive interrupt: asserted while status & enable and MIE, dropped when MIE is written off | the routine returns "not mine" otherwise |
| Write-1-to-clear on HcInterruptStatus and HcRhPortStatus bits 16-20, including the leftover upper-half bits of the reset/disable writes | §5 |
| ED sKip honoured; F=1 isochronous EDs; TD condition code 0xE on queued TDs, PSW 0xE000 \| offset | §6.4, §6.6 |
| HcFmInterval writes accepted (FI 11985-12000, FIT toggling) and read back | §6.7; the value need not change the virtual frame rate |
| Nothing checked: HcRevision, PCI IDs, NDP, HcFmNumber, HcFmRemaining | §4 |
| The decoder: besides the XDK forms (§6.10), `or`/`and` with a memory destination, `test`/`push` with a memory operand, absolute addresses and an access at offset 0x20C | a clang-built homebrew stack uses them (§12.3) |
| The port layout of §7.5, and on a 1.0 console (flag 0x01) a hub on root port 1 | otherwise pads are on the wrong player or unusable |
| GET_REPORT at open answered within 50 ms, GET_DESCRIPTOR(DEVICE) with 8 bytes, configuration ≤ 80 bytes and exactly wTotalLength, XID descriptor as §7.4 | enumeration and XInputOpen |
| SET_REPORT 21 09 0200 with 6 bytes on endpoint 0 (rumble), as well as interrupt OUT for titles that ask for it | §7.7 |
| The shutdown writes of §6.9 (HcInterruptDisable, HcControl ← 2) at title exit | the virtual controller stops its frames; the real controller is not stopped by anyone else |
| 5530+ kernels: the §1.3 hook writes HcControlHeadED on the title's behalf when ShareVector = 1 | the write lands in the virtual controller like the title's own |

## 9. Checked and ruled out
- The kernels touch no OHCI register by immediate address outside the PCI set-up (searched every 0xFEDxxxxx dword; other matches at 4627 0x80067198 and 5838
  0x80026CBF/0x80026CCC/0x80066FC8 are data and call displacements).
- The titles contain 0xFED00000 once as code (Halo 2 0x004091AF, BF 0x0037F6F5); the other match in Halo 2 (0x00581CD2) is in the DSP image. 0xFED08000:
  none.
- No `HalReadWritePCISpace` call by the XDK library; no PCI vendor/device check; no MCPX revision test other than == 0xA1.
- No read of HcFmNumber, HcFmRemaining, HcDoneHead, HcPeriodCurrentED, HcControlCurrentED, HcBulkCurrentED or HcRhDescriptorA/B anywhere in XPP.
- No timer- or thread-driven polling of controller registers; no busy-wait on the reset bit.
- 8- and 16-bit register accesses, `or`/`and` with a register as destination, string instructions: none (§6.10).
- `KeConnectInterrupt` of the stock kernel does no USB-specific work; only 5530+ `KeInitializeInterrupt` does (§1.3); neither title triggers it.
- Every XPP function was checked for the register base (offset 0 of the controller record); the XID output-stall path (0x0040A480) uses a different record.

## 10. Versions compared
| Item | Brute Force (5233) | Halo 2 (5849) |
|---|---|---|
| Controller set-up, registers, values, order (§4), interrupt routine, DPC, root hub, lists, TDs, periodic tree, shutdown, frame tuning (FI 11985-12000) | the same (identical functions after normalising addresses; set-up 0x0037F712 differs only in instruction order) | — |
| Enumeration requests and timings (§7.1, §7.6), hub driver (§7.3) | the same constants and requests | — |
| XID descriptor checks, XInputOpen with GET_REPORT (50 ms), XInputSetState and its SET_REPORT / interrupt-OUT paths | the same (0x0038099A, 0x00380A8E, 0x0037FE22, 0x003807B0) | — |
| HID fallback when the XID request fails | keyboard only (0x003808DE) | keyboard and mouse |
| Device types | gamepad, keyboard, memory unit, voice, hub | the same, plus code for mouse and light-gun descriptions |
| KeInitializeInterrupt for vector 0x31 | ShareVector 0, level-sensitive | ShareVector 0, level-sensitive |

| Item | 4627 | 5838 |
|---|---|---|
| PCI set-up of both controllers | spec 23 §3.1 rows 7-8 | the same |
| OHCI mapping (PDE 0x3E0-0x3FE, 0xF80000FB) | 0x8001E8CC | 0x8001EAD3, the same values |
| `KeInitializeInterrupt` dummy-ED hook | absent | present (also 5530, 5713; absent 4817, 5101) |
| `HalGetInterruptVector`, `HalEnableSystemInterrupt`, `KeConnectInterrupt` | spec 06 | not re-read; same exports |

## 11. Unknown, and what to check on hardware
- Why two empty control EDs are needed on MCPX ≥ 0xB4 (a controller erratum is likely; not established; §12.2), and why the 4817 and 5101 kernels lack
  the hook for XDK ≤ 4627 titles.
- Whether a real Duke ACKs or stalls SET_REPORT 21 09 0200 on endpoint 0 (every XDK title checked sends rumble that way, §12.1).
- How often Halo 2's input update (and so its rumble request) runs.
- Titles that open the gamepad with interrupt OUT: which ones, and with what output interval.
- PCI 0x50 ← 0x0F (USB0) / 0x30 (USB1): meaning not established (a port-enable mask is a guess).
- The meaning of the configuration bytes that size the descriptor pools (ITD ring length, TD count) and of record +0x10 = 3 in the controller parameters.
- The voice device's sample-rate codes and the size and count of its isochronous packets per stream.
- On a console: does the real MCPX complete a root-port reset in ~10 ms, and does the leftover upper half of the reset write ever clear a pending
  connect change (log HcRhPortStatus around the reset in a debugger)? Does the frame-interval tuning visibly change FI while Halo 2 runs (read
  HcFmInterval)? What does a real Duke send back to SET_REPORT (stall or ACK) when rumble is set over endpoint 0?
- On a 1.0 console (flag 0x01): confirm the internal hub on root port 1 and its port numbering.

## 12. Follow-ups (questions 15-18)

### 12.1 What selects the rumble path (question 15)
| Item | Behaviour (Halo 2; BF identical: 0x00380125, 0x003807B0, 0x0037FC73) |
|---|---|
| The deciding test | XInputOpen's endpoint set-up (0x0040A13B) opens an interrupt-OUT pipe only when **both** hold: the polling parameters in use have the interrupt-OUT flag (bit 1 of their first byte) set, **and** the device's interface has an interrupt-OUT endpoint descriptor (its address, found at add-device time 0x0040AE42, is non-zero). XInputSetState's send routine (0x0040A8F2) then uses an interrupt-OUT transfer if that pipe exists, else SET_REPORT 21 09 0200 on endpoint 0 (§7.7). |
| The polling parameters | the title's own (XInputOpen's fourth argument), or, when it passes none, the device type's defaults (type lookup 0x00409837, entry +0x10): for the gamepad **0x01 0x08 0x00** at 0x0040872C = auto-poll on, **interrupt-OUT off**, input interval 8 ms, output interval 0 |
| Not deciding | the XID descriptor (its output size only caps the report length and must fit the OUT endpoint's packet size if one exists), the XID subtype, the device type table's flags (0 for the gamepad), any library build switch |
| Halo 2 and BF | both call XInputOpen with no polling parameters (Halo 2 at 0x00124B1F, BF at 0x001F2C13), so **a Duke with an interrupt-OUT endpoint still gets its rumble as SET_REPORT on endpoint 0**; its OUT endpoint is recorded, checked against bMaxOutputReportSize, and never opened |

### 12.2 ShareVector = 1 in older released titles (question 16)
The game's own `\default.xbe` of eight released titles, by XAPILIB version of its library table; the USB controller's `KeInitializeInterrupt` call in XPP
(vector from `HalGetInterruptVector(1)`, routine and record as in §2):

| XDK libraries | ShareVector | Mode | Own dummy control EDs | Frame interval written at start-up |
|---|---|---|---|---|
| 1.0.3911 | **1** | 0 (level-sensitive) | no | FI 0x2EDF (11999), FSMPS 0x2778 |
| 1.0.4134 | **1** | 0 | no | 0x2EDF / 0x2778 |
| 1.0.4361 | **1** | 0 | no | 0x2EDF / 0x2778 |
| 1.0.4432 | **1** | 0 | no | 0x2EDF / 0x2778 |
| 1.0.4627 | **1** | 0 | no | 0x2EDF / 0x2778 (register sequence otherwise as §4 steps 3-17) |
| 1.0.4831 | 0 | 0 | yes (mask 0xF808FFFF, as §4 step 15) | 0x2ED8 / 0x2772, with the tuning of §6.7 |
| 1.0.5028 | 0 | 0 | yes | 0x2ED8 / 0x2772 |
| 1.0.5455 | 0 | 0 | yes | 0x2ED8 / 0x2772 |

- The change is between 4627 and 4831: from 4831 on, the library inserts the two empty control EDs itself (on MCPX ≥ 0xB4) and passes ShareVector 0; up to
  4627 it inserts none and passes ShareVector 1. The libraries up to 4627 keep the control-list head at the same record offset +0x40C (their list-insert
  code, e.g. 1.0.4627 at 0x00190135), which is what the kernel hook writes.
- So the 5530+ kernel's hook (§1.3) **gives titles built with XDK 4627 or older the same two dummy EDs that 4831+ libraries add themselves**, on every
  console whose MCPX is ≥ 0xB4 (1.1-1.6), and on no title built with 4831 or later. The kernels shipped for 1.1-era consoles (4817, 5101) lack the hook.
- What the dummy EDs fix in the hardware is not visible in any of the code: both the libraries and the kernel add them without a further condition than
  the MCPX revision. What they guarantee: the control list is never empty and never ends with a real ED (both stay behind every title ED, with no TDs),
  so the controller always has two idle EDs at the end of its control-list walk. A virtual controller only needs to walk them as empty EDs.
- Also changed at 4831 (for comparison): the frame interval (11999 → 11992 with drift tuning against the APU counter).

### 12.3 Register-access forms of a clang-built homebrew title (question 17)
`build/tests/controller_test_title/xbox/default.xbe` (an XODK title, sha256 94011bba597a3f8e925514a34c1791a59233f2b9b9905cad70edccbeffa91a41; read with
the symbols of its own `bin/main.exe`). Its USB host stack keeps the register base in one global (0x00153F9C, set to 0xFED00000 at 0x0010530E, never
passed to another function) and also uses absolute addresses. Counted statically by following that global through the 17 functions that use it
(init, interrupt service and DPC, transfers, root-hub polling and port reset, suspend/resume/shutdown, the allocator's interrupt masking):

| Form (all 32-bit) | Count |
|---|---|
| store of a 32-bit immediate; base register + 8-bit displacement | 41 |
| `test` of an immediate against memory (read only); base + 8-bit displacement | 22 |
| `or` of an immediate into memory (**read-modify-write**); base + 8-bit displacement | 18 |
| store from a general register; base + 8-bit displacement | 11 |
| load into a general register; base + 8-bit displacement | 7 |
| load into a general register; base only (pointer to a port register computed beforehand) | 4 |
| `test` of an immediate against memory; base + index × 4 + 8-bit displacement (HcRhPortStatus[n]) | 4 |
| store of a 32-bit immediate; **absolute address** | 3 |
| load into a general register; **absolute address** | 3 |
| `push` of a memory operand (read); base + 8-bit displacement | 3 |
| store of a 32-bit immediate; base + index × 4 + 8-bit displacement | 3 |
| store of a 32-bit immediate; base only | 3 |
| `and` / `or` of memory into a general register (read); absolute address | 2 + 2 |
| `test` of an immediate against memory; base only | 2 |
| `and` of an immediate into memory (read-modify-write); base + 8-bit displacement | 1 |
| `and` of an immediate into memory (read-modify-write); base + **32-bit displacement 0x20C** (outside the OHCI operational registers: bit 3 cleared at start-up, 0x00105395) | 1 |
| `push` of a memory operand; base + index × 4 + 8-bit displacement | 1 |
| **Total** | **131** |

Compared with the XDK titles (§6.10): this title adds read-modify-write instructions (`or`, `and` with memory destination), `test` and `push` with
memory operands, absolute addresses (4-byte moffs-style operands), and an access at offset 0x20C. Still no 8- or 16-bit access and no string instruction.
Its interrupt service routine (0x0010A3E0) only writes HcInterruptDisable ← MIE and queues its DPC, returning "mine" without reading HcInterruptStatus;
the DPC re-enables MIE by an `or` into HcInterruptEnable.

### 12.4 The kernel's dummy EDs, exactly (question 18; 5838, the same pattern in 5530 and 5713)
| Item | ED-A | ED-B |
|---|---|---|
| Location | kernel `.data` 0x80036F00 (32 bytes; physical 0x00036F00 through `MmGetPhysicalAddress`) | 0x80036F20 (physical 0x00036F20) |
| Initial contents | zero (`.data` image; re-copied from flash at every quick reboot, spec 29 §1 step 5) | zero |
| Dword 0 (flags) | 0x00080000: FunctionAddress 0, EndpointNumber 0, Direction 00 (from TD), Speed full, sKip 0, Format 0 (general), MaximumPacketSize 8 | 0x00080000, the same |
| Dword 1 (TailP) | 0 | 0 |
| Dword 2 (HeadP, halted, toggle carry) | 0 | 0 |
| Dword 3 (NextED) | physical ED-B (0x00036F20) | 0 (end of list) |
| +0x14 (library's "own physical address" field) | 0x00036F00 | 0x00036F20 |
| +0x18 (library's "next ED, virtual" field) | 0x80036F20 | 0 |
| +0x1C | 0 | 0 |
| Then | controller record +0x40C ← 0x80036F00; HcControlHeadED ← 0x00036F00 | — |

- Dword 0 is computed as (old & 0xF808FFFF) | 0x00080000, so a second title gets the same value; nothing else in the records is cleared again (the
  NextED and software fields are rewritten with the same values).
- HeadP == TailP == 0: the controller sees no TD on either and moves on. The title's later control EDs are inserted in front of ED-A (list head), so the
  two stay at the tail; the library never removes them.
- When it runs: inside the title's `KeInitializeInterrupt` call, i.e. after the title's reset and register set-up (§4 steps 1-15) and before
  `KeConnectInterrupt`, with HcControl already operational and the control list empty.
