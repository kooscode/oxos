# 31. Sharing the network card between a debug kit's debug monitor and the title (XDK 1.0.4400.1 debug kernel, `xbdm.dll`, titles' XNet 3911–5849)

Clean-room behavioural spec: behaviour, constants, register offsets and values, data layouts and calling conventions, with the references' addresses as
citations. Static analysis only (Ghidra 12.1.4 through REA); the OXOS implementation built from it is spec/oxos_internal/52 §6.1, tested with Halo 2 on a
1.4 and a 1.6 console (2026-11-28).

## Sources
| Binary | sha256 | Identity |
|---|---|---|
| `xboxkrnl.exe`, 692 448 bytes | 19c376b284ee34b36c8c5552c7c23cb2b6707799cb6ba0ee674a763cf9975473 | XDK debug kernel 1.0.4400.1 (`XboxKrnlVersion`, export 324); PE time stamp 2003-09-17. Its dashboard fallback list also names two third-party dashboards, so the image is not a pristine build; the parts studied show no sign of change, but that is not proven. |
| `xbdm.dll`, 136 352 bytes | 6e9c211c9077bca7bc1a688133b3584dd0e64bc42a42640add989c3bfd3af48a | the debug monitor 1.00.4400.1; library versions XAPILIB, **XNETM** (its own network stack, section XNET 0x411F80–0x41C0DF) and XBOXKRNL, all 1.0.4400.1 |
| `xboxkrnl.exe` retail 1.0.4627.1 | 6bf7aecdbea49ed67a44214366520b56649f6b395b75ff346d7dd3d7115c407f | compared: the processor block layout; the retail kernel never reads the slots of §2 |
| eight retail title XBEs (each the game's `default.xbe` from its disc image), tagged by the build of their network library | A XNETS 3911 (60348317…), B XNETS 4361 (16699a87…), C XNETS 4721 (a2a8d9da…), D XONLINES 4831 (fbe15a61…), E XONLINES 5233 (ca406034…), F XONLINES 5558 (2b3a60bc…), G XONLINES 5659 (5ba0017a…), H **Halo 2**, XONLINES 5849 (ae485ae6…) | the title side (§4–§6); addresses are virtual addresses in the loaded image |

**What was searched:** every import of `xbdm.dll` and the debug kernel's exports; all of xbdm's 650 functions and the debug kernel's 971 non-INIT functions
(decompiled and searched); in the eight titles, every occurrence of the constants 0x58424436 and 0x58424456, every read of `fs:[0x20]` and the accesses at
+0x24C after it, every call of `PhyInitialize`, `PhyGetLinkState`, `HalGetInterruptVector`, `KeConnectInterrupt`, `KeDisconnectInterrupt`, and in H every
reference to the card's registers (0xFEF00000–0xFEF003FF) outside its network library (none).

## 1. Who owns the card
On a debug kit the debug monitor owns the network card for the whole boot. The debug kernel has no network driver; `xbdm.dll` (loaded by the kernel at every
boot, also after a quick reboot) contains a complete driver for the card and a TCP/IP stack of its own. Once its driver runs it publishes a frame-level
interface in the processor block. A title's network library looks for it when it starts its network:
- **set, with the right signature:** the title writes no register of the card (no reset, no rings, no interrupt) and sends and receives whole Ethernet frames
  through the interface (titles C–H);
- **0 (a retail console):** the title drives the card itself.

Nothing is enforced: no trapping of the card's registers, no page protection. A title with its own card driver would reset the monitor's card under it. The
two stacks are told apart by MAC address: the title's is the console's factory address with bit 0 of its last byte clear, the monitor's the same with that
bit set; received frames go to the owner of their destination address, broadcasts to both; each stack has its own IP address.

## 2. The processor block slots
| Slot (KPRCB +) | Debug kernel and `xbdm.dll` | Titles |
|---|---|---|
| +0x24C | `xbdm` stores the interface's address there when its driver runs (0x41A47A) and clears it when the driver stops; the kernel never reads it | read at network start (all) and by the link-status routine (C–H), through `fs:[0x20]` (KPCR+0x20, the processor block pointer) + 0x24C: no export, no fixed address (H 0x3D674D, 0x3D6753) |
| +0x1C | — | titles C–H write 0 there on every received frame (H 0x3DCD69–0x3DCD77); the slot must be a dword they may overwrite |

## 3. The monitor's driver (`xbdm.dll` 0x419FB0 onwards), for the card set-up
| # | Address | Action |
|---|---|---|
| 1 | 0x41A13A | the console's MAC: non-volatile setting 0x101; if it fails or is not 6 bytes, 00:50:F2 + 3 random bytes with the last & 0x3E |
| 2 | 0x41A2A3 | title MAC = that address with byte 5 bit 0 clear; debug MAC = the same with bit 0 set |
| 3 | 0x41A2D4 | station address (0x0A8/0x0AC) ← title MAC; multicast address (0x0B0/0x0B4) ← debug MAC with mask 0x0B8/0x0BC ← 0xFFFFFFFF/0xFFFF |
| 4 | | packet filter 0x08C ← 0x7F0020 (not promiscuous); rings, interrupt on vector 4, a DPC; `PhyInitialize(0, 0)` |
| 5 | 0x41992B | receive (in its DPC): frames to the title MAC → the title's receive callback only; to the debug MAC → its own stack only (IPv4 and ARP); broadcast → the title first, then its stack; others dropped. 802.3 frames are taken only with an LLC/SNAP header AA AA 03 00 00 00, which comes off. |
| 6 | 0x419E3D | at a quick reboot (its shutdown notification): TX drained, interrupt disconnected, DPC removed, the slot cleared; the next boot loads a new monitor |

## 4. The interface object as titles use it
| Offset | Meaning |
|---|---|
| +0x00 | pointer to the method table (9 code pointers, index × 4) |
| +0x04 | signature **0x58424436** |
| +0x08 | version word: **0x58424456** enables the version field (C–H); anything else (xbdm 4400 has its MAC here) means no extended methods |
| +0x0C | version (unsigned): ≥ 1 → method 7 is used (D–H), ≥ 2 → method 8 is used (C–H) |

**Calling convention of every method and every callback:** `thiscall`: ECX = the object, arguments pushed right to left, **the callee removes them**,
result in EAX. A wrong argument count corrupts the caller's stack.
| # | Arguments | Result | Callers | Behaviour the titles need |
|---|---|---|---|---|
| 0 | none | ignored | A, B only | give the card up: afterwards the title resets it, sets up its own rings and connects its own interrupt on vector 4 (A 0x1B39E3); whatever the provider leaves running collides with that |
| 1 | RX queue length, TX queue length, out MAC (6 bytes), out link flag (dword, preset 0) | < 0 aborts the title's network start | C–H | fill the title's MAC (it becomes the source of every frame the title sends) and the link flag (non-zero: up); the queue lengths may be ignored (xbdm does) |
| 2 | the client callback object (§5) | — | C–H | frames for the title from now on |
| 3 | none | — | C–H | no callback after it returns; every frame accepted by method 5 must have been completed first |
| 4 | one (xbdm: an out buffer, debug MAC at +2, debug IP at +8) | — | never | — |
| 5 | context, frame address (virtual), frame length | — | C–H | a whole Ethernet frame, header filled in (14 bytes, or 22 with LLC/SNAP), at most 1514 bytes, possibly crossing a page (the title does not lock its pages under the interface); the buffer is the title's until callback 0 with the same context; a frame that cannot be sent must still be completed |
| 6 | none | non-zero: room for a frame | C–H | when it answers 0 the title stops sending and waits for callback 2 (without it, its transmit stalls for good) |
| 7 | requested MAC (pointer or null), the title's current-MAC field (pointer) | — | D–H, version ≥ 1 | candidate = the method-1 address; if the request is non-null, not all zero and not a group address (byte 0 bit 0 clear), candidate = the request; receive for it from now on and **write it into the second argument** (the title does not update that field itself) |
| 8 | none | — | C–H, version ≥ 2 | everything handed to method 5 sent and completed; called from the title's shutdown notification at DISPATCH_LEVEL, so it must poll, bounded (the title's own bound: 10 000 × 50 µs) |

Halo 2 (H) uses methods 1, 2, 3, 5, 6, 7 and 8 (version 2), never 0 or 4; it calls method 7 with null on every network reset.

## 5. The client callback object (method 2's argument, C–H identical)
A pointer to a table of 4 `thiscall` functions, ECX = the object exactly as given to method 2 (H table 0x43B8F0).
| Slot | Arguments | Provider's duty |
|---|---|---|
| 0 | context | once per frame given to method 5, after the card has read it (or it was dropped) |
| 1 | kind, payload address, payload length, EtherType | kind 0x600 = to the title's MAC, 0x601 = broadcast (only bit 0 is used); payload = the first byte after the header (after the SNAP header for 802.3), length without header and FCS; **EtherType as it lies in the frame, read little-endian** (IPv4 0x0008, ARP 0x0608); the title processes the frame before returning, so the buffer may be reused at once |
| 2 | none | after method 6 answered 0, once there is room again |
| 3 | out buffer | optional: the title's MAC at +2..+7 and IP at +8..+11 |

**Context:** callbacks at DISPATCH_LEVEL (xbdm calls them from its card's DPC). **Re-entrancy:** callbacks 0, 1 and 2 all lead the title straight back into
methods 6 and 5 from inside the callback: no non-recursive lock may be held across a callback.

## 6. Kernel calls a title still makes under the interface
| Call | C–H under the interface |
|---|---|
| `HalRegisterShutdownNotification` | yes: its card shutdown routine (calls method 8; never method 3) |
| `PhyGetLinkState(FALSE)` | **yes, D–H**, in its IP configuration: bit 0 (link up) must be set, or it abandons the configuration. It never calls `PhyInitialize` under the interface, so the PHY must have been set up by someone else. |
| `PhyInitialize`, `HalGetInterruptVector(4)`, interrupt and DPC set-up, contiguous memory and page locking for the card, the card's registers | no |
| DHCP, IP, DNS | unchanged: the title runs its own stack with its own address |

## 7. Failure paths and builds
| Condition | A, B (3911, 4361) | C–H (4721–5849) |
|---|---|---|
| slot 0 | own driver | own driver |
| slot set, wrong signature | own driver, no error | network start fails with 0x8007277B (H 0x3D6770), no fall-back |
| slot set, right signature | method 0, then own driver | client (§4, §5) |
| method 1 < 0 | — | start fails with that status |
| version word absent or version 0 | — | no method 7 (an alternate MAC is ignored), no method 8 at shutdown |

## Unknowns
- The IRQL of the titles' calls of methods 1, 2, 3 and 7 (not traced to their API entry points; implemented for ≤ DISPATCH_LEVEL).
- What a later debug monitor (5xxx) publishes as its version and what its methods 7 and 8 do: only the titles' side was seen.
- The meaning of the titles' write of 0 to KPRCB +0x1C.
- Network library builds 4039, 4928, 5028, 5344, 5455, 5788 and XNETN were not disassembled; by build they are expected to follow A/B or C–H.
