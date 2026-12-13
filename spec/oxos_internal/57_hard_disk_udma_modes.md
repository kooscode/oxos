# 57. Faster hard disk transfer modes (UDMA 3 to 6)

Status: pilot 2026-12-10 (user: "write up the spec"; the three test consoles have 80-wire cables and SATA SSDs on IDE adapters). Code:
`kernel/modules/disk_transfer_mode.cpp` (the switch at a cold boot, §4) on `shared/disk_udma/disk_udma.cpp` (the switch and the check read, shared with
the Boot Manager), `shared/ini_file/settings_ini.cpp` (`ReadMasterUdma`), `kernel/settings/oxos_settings.ini` (`[compatibility]` `master_udma`), one call in
`titles/title_loader.cpp` (`LaunchAtColdBoot`); the Boot Manager's UDMA tab (§10); measured with `tests/disk_speed_title` (§8). Nothing resident.
User decisions (2026-12-10): the stock UDMA 2 is the default; the setting is `master_udma` in `[compatibility]` with 2 to 6, 6 included ("people have
reported it works with different SATA adapters"); the DVD drive (the slave) stays at the stock mode.

## 1. What the stock kernel does
| Item | Stock behaviour | Source |
|---|---|---|
| Disk | at the cold boot, before IDENTIFY: SET FEATURES transfer mode PIO 4 (0x0C), then UDMA 2 (0x42); failure is fatal error 9 | spec/stock/04 §2 |
| DVD drive | the same two commands to device 1; failure is fatal error 12 | spec/stock/04 §2, 04c |
| Controller | the IDE function (bus 0, device 9) written once: 0x50 ← 2, 0x58 ← 0x20202020 (drive timings), **0x60 ← 0xC0C0C0C0** (UDMA timings, every device at UDMA 2) | spec/stock/23 §3.1 row 5 |
| Quick reboots | the disk gets no command (no SET FEATURES, no IDENTIFY, no software reset) and the controller is not written again: the cold boot's set-up stays | spec/stock/29 §3 |

UDMA 2 moves at most 33 MB/s. OXOS does the same today (`hardware/ide/hard_disk.cpp` `IdentifyDisk`, `hardware/chipset/chipset.cpp`).

## 2. The controller's UDMA timings
The Xbox's IDE function is expected to be the nForce IDE controller (PCI 10DE:01BC). Linux drives that part with `drivers/ata/pata_amd.c`
(GPL-2.0-only, board 7 "Nvidia Nforce", `nv100` operations): register block at 0x50, UDMA clock unit 15 ns, **at most UDMA 5 (ATA/100)**. The ID is to
be confirmed on the consoles: the module logs it (§4 step 1).

UDMA timing register 0x60-0x63, one byte per device (`pata_amd.c` `timing_setup`: 0x50 + 0x10 + (3 - device number)):

| Byte | Device |
|---|---|
| 0x63 | primary master: **the hard disk** |
| 0x62 | primary slave: the DVD drive |
| 0x61, 0x60 | secondary channel (not wired on the Xbox) |

Each byte: bits 7-6 `11` = UDMA on; bits 2-0 the cycle code (`timing_setup` with `amd_cyc2udma`, and `nv_mode_filter` reading it back):

| Mode | Cycle (ns) | Byte | Max rate |
|---|---|---|---|
| UDMA 2 | 60 | **0xC0** (the stock value) | 33 MB/s |
| UDMA 3 | 45 | **0xC4** | 44 MB/s |
| UDMA 4 | 30 | **0xC5** | 66 MB/s |
| UDMA 5 | 20 | **0xC6** | 100 MB/s |
| UDMA 6 | 15 | **0xC6**, UDMA 5's (Linux gives 0xC7 only to the ATA/133 parts, nForce2 and later; see below) | 133 MB/s |

**UDMA 6 is offered (user, 2026-12-10) but not promised:** Linux limits this controller to UDMA 5 (board 7's `udma_mask`) and gives UDMA 6 its code (0xC7)
only on the ATA/133 parts; users report it working with some SATA adapters. OXOS selects UDMA 6 in the disk and keeps the controller at 0xC6, its fastest
documented timing. On the test consoles UDMA 6 ran nowhere (§9): with 0xC7 and with 0xC6 the 1.4 froze outright as soon as its disk was at UDMA 6, before the
check read could fall back; the 1.6 failed the check read and fell back. A console that freezes is booted in safe mode (§3).

**Cable detection is not used.** `pata_amd.c` (`nv_mode_filter`): "Both host-side and drive-side detection results are worthless on NV PATAs". UDMA 3 and
above need an 80-wire cable (ATA/ATAPI-7); the Xbox ships with a 40-wire one. The user says which cable the console has, through the setting (§3). The 1.4
reports the IDE function as **10DE:01BC** (2026-12-10, the module's log), the nForce IDE controller.

## 3. The setting
`C:\OXOS\oxos_settings.ini`:
```ini
[compatibility]
; The hard disk's (IDE master's) UDMA mode. 2 = 33 MB/s, as on the stock kernel: right for the console's own 40-wire IDE cable.
; 3, 4, 5, 6 = 44, 66, 100, 133 MB/s: need an 80-wire IDE cable. Test and choose them in the OXOS Boot Manager's UDMA tab.
; A mode the disk fails at boot falls back to 2; hold B at power-on for 2.
master_udma = 2
```

| Item | Behaviour |
|---|---|
| Values | 2, 3, 4, 5, 6. A key given twice: the last one counts |
| Missing, not understood | 2; the log says "master_udma not understood" for the latter |
| Default | 2 (shipped file and missing key): the stock mode, right for the stock 40-wire cable |
| Safe mode (B held) | **2** (user, 2026-12-10): nothing is switched (§4). A mode that hangs or freezes the boot (UDMA 6 on the 1.4, §9) is undone by powering off, holding B at power-on and setting `master_udma` back (XODK Dash's FTP, or the File Manager with X). With Kernel From Disk, B also keeps the flashed kernel (spec 54 §3). Checked in xemu: `master_udma = 5` with B held logs no switch |
| When | the cold boot only (§4); a change takes effect at the next power-on |
| The File Manager (X held) | 2, as safe mode: it starts before the switch (§4), and X keeps the flashed kernel with Kernel From Disk. When the network card cannot be used and the boot goes on as usual, the switch runs |

## 4. The switch
A kernel module function (spec 43), called once from `LaunchAtColdBoot` after the Kernel From Disk hand-over decision (spec 54 §3), so only the kernel that
runs titles switches; not in safe mode, not for the File Manager (X held), not without the kernel modules. The disk is already up at UDMA 2 (§1): the setting
is read from it first.

| Step | What | On failure |
|---|---|---|
| 1 | Read `[compatibility] master_udma`. 2: stop, nothing logged. Else log it with the IDE function's vendor and device ID (bus 0, device 9, offset 0) and its UDMA timing bytes | — |
| 2 | **Check read at UDMA 2:** the disk's first 8 MB by the module's own DMA (§4.1), its SHA-1 and the time the transfers took | a chunk failed: stop, UDMA 2 |
| 3 | Take the IDE channel: raise to its interrupt IRQL and wait until `IdexChannelObject.CurrentIrp` is empty (no transfer in flight, none can start) | busy for 1 s: stop, UDMA 2 |
| 4 | IDENTIFY DEVICE (PIO). The mode asked for is tried first even when word 88 does not list it (an IDE adapter may list less than it takes, and the Boot Manager's test may have passed it); an unlisted mode the disk refuses: the highest listed mode below it, logged ("the disk refused UDMA 6 (modes 0x3f): UDMA 5 tried") | none listed from 3: stop |
| 5 | Controller byte 0x63 ← the mode's byte (§2), through `HalReadWritePCISpace`. 0x62 (the DVD drive) is left at 0xC0 | — |
| 6 | SET FEATURES (0xEF) subcommand 0x03, count 0x40 + mode; then subcommand 0x66 (keep settings over a software reset, §6) | error: 0x63 ← 0xC0, SET FEATURES UDMA 2, stop |
| 7 | IDENTIFY again: word 88 bit (8 + mode) must be set (the mode selected); lower the IRQL | not selected: as step 6's failure |
| 8 | **Check read at the new mode:** the same 8 MB, SHA-1 and time | a chunk failed or another SHA-1: back to UDMA 2 (as step 6), logged with the failing sector |
| 9 | Log the result on the serial port and in `C:\OXOS\log\disk.log` (spec 35's log files, so a release kernel shows it too): `UDMA 5 (asked 5, the disk offers 0-6): 8 MB in 85 ms (98 MB/s), UDMA 2 256 ms (32 MB/s), same data`; every outcome of steps 1-8 is logged the same way | — |

The check reads only read: nothing on the disk is written.

### 4.1 The check read's own DMA
The first pilot read through the disk driver (`storage::ReadDiskSectors`). On the 1.4 at UDMA 5 a transfer then stalled: no completion interrupt, and the
driver's recovery (10 s per try, a channel reset, up to 4 tries, spec/stock/29 §4) plus the sector reader's two more attempts held the boot for two minutes,
after which a retry went through and the mode was kept (2026-12-10). The check read is therefore the module's own:

| Item | Value |
|---|---|
| Memory | 64 KB of contiguous memory on a 64 KB boundary, so one bus master entry (its PRD, in the page after it) covers it; freed after step 8 |
| Per chunk | the channel held (step 3), READ DMA of 128 sectors, the bus master started, its status polled for the interrupt bit |
| Time limit | **200 ms** per chunk; no retry. A chunk past it: bus master stopped, channel reset (SRST and a wait for the disk, `shared/disk_udma`), the check failed |
| Errors | the bus master's error bit, or the disk's ERR or DF after the transfer: the check failed |
| Afterwards | the bus master's table pointer back to the driver's (`IdexChannelObject.PhysicalRegionDescriptorTablePhysical`) |
| Time measured | the transfers only, not the SHA-1, so the rate is the bus and the disk |

A transfer error at UDMA shows as an interface CRC error (the device's error register, ICRC) or as a transfer that never finishes; either fails the check.

## 5. The order of the two writes
As Linux's libata: the controller's timing first (`set_dmamode`), then SET FEATURES (`ata_dev_set_mode`), with no transfer between them (step 3 holds the
channel). The controller's byte only paces transfers, which none is during the switch.

## 6. After the switch
| Case | Behaviour |
|---|---|
| Quick reboots | nothing: the drive keeps its mode, and the controller is not written again (§1) |
| Kernel From Disk | the flashed kernel hands over before step 1 (§4); the disk kernel's own cold boot sets UDMA 2 (§1) and then switches |
| The OXOS Loader (spec 55) | its kernel's cold boot does the same |
| A channel reset in the read path (a disk that timed out: software reset, then the chunk again, up to 4 times; spec/stock/29 §4) | SET FEATURES 0x66 (step 6) keeps the transfer mode over a software reset (ATA/ATAPI-7 SET FEATURES), so drive and controller still agree |
| Errors later on | read and written as now: each chunk retried up to 4 times, then failed. A mode that passes step 8 and fails later is a bad cable or adapter: hold B (UDMA 2) and set a lower mode |
| The DVD drive | untouched: UDMA 2 (every Xbox DVD drive's highest), its own byte 0x62 |
| Power-off | everything back to the stock state; the next cold boot switches again |

## 7. Cost
| Item | Cost |
|---|---|
| Titles' memory | none: module code (spec 43), freed before the title starts; one boot-only call in `LaunchAtColdBoot` |
| Boot time | the two check reads: about 0.35 s at UDMA 5 (8 MB at 33 MB/s, then at the new rate); none at `master_udma = 2` |
| Memory at boot | 68 KB of contiguous memory during the switch (§4.1) |

## 8. Tests
| Where | What |
|---|---|
| Unit (`tests/unit/test_settings_ini.cpp`, `SettingsIni.MasterUDMA`) | `master_udma`: 2-6, quotes, another section, missing, not understood, a key given twice |
| xemu | the switch runs and logs (xemu takes SET FEATURES and the controller byte; its DMA finishes at once, so its rate means nothing); `master_udma = 2` changes nothing |
| xemu, safe mode | `master_udma = 5` with B held from power-on: "B pressed: safe mode", no switch logged; the same disk without B switches to UDMA 5 |
| The three consoles (80-wire cables, SATA SSDs on IDE adapters) | modes 2 to 6: step 9's log (the check read's rates, same data) and `tests/disk_speed_title` (§9) |

**`tests/disk_speed_title`** (an XODK title, `make -C tests/disk_speed_title`): writes `E:\oxos_disk_speed.bin`, 256 MB in 1 MB unbuffered writes and a
flush, reads it back the same way, checks every word (block-specific data, so a block from the wrong place shows), deletes it and writes the rates to
`E:\oxos_disk_speed.txt`, then starts the dashboard. Only the file system calls are timed. It runs under any kernel.

## 9. Measured (2026-12-10)
The three test consoles, each with an 80-wire cable and a SATA SSD on an IDE adapter: the 1.4 (WD Blue 500 GB, `WDS500G2B0A`), the debug kit (Crucial M4
256 GB, `M4-CT256M4SSD2`) and the 1.6 (Samsung 850 EVO 250 GB); all three report the IDE function as 10DE:01BC. One cold boot per mode (the serial build of
the pilot), then `tests/disk_speed_title`; MB/s = 10^6 bytes per second.

<table><tr><td><img width="100%" src="../../docs/udma_performance.png"></td></tr><tr><td align="center"><em>Sequential write and read of a 256 MB file on E:
per master_udma, on the three consoles</em></td></tr></table>

| `master_udma` | 1.4: write / read | Debug kit: write / read | 1.6: write / read | Check read (8 MB, step 9) |
|---|---|---|---|---|
| 2 (stock) | 31.4 / 32.5 | 31.5 / 32.4 | 31.4 / 31.7 | 30.3-32.2 MB/s |
| 3 | 37.4 / 41.5 | 37.5 / 41.4 | 37.3 / 40.3 | 38.4-40.9 |
| 4 | 60.1 / 63.5 | 60.3 / 63.3 | 60.0 / 60.6 | 56.5-62.2 |
| 5 | 85.9 / 87.6 | 86.7 / 21.2 (reads varied, below) | 85.8 / 83.5 | 75.2-85.0 |
| 6 | **froze** (0xC7 and 0xC6) | 86.6 / 87.1: the disk offers 0-5, so UDMA 5 | check read failed (0xC7): UDMA 2, 31.4 / 31.7 | — |

Every run read back all 256 MB as written (0 bad blocks), and every boot's 32 MB FTP write read back identical.

| Finding | Detail |
|---|---|
| Rates | UDMA 3 adds about 25 %, UDMA 4 doubles UDMA 2, UDMA 5 gives 2.7 times (about 86 MB/s both ways): the SSDs keep up with every mode |
| UDMA 5's margin | cold boots at `master_udma = 5`: the 1.4 passed the check read 7 of 7; the 1.6 6 of 8 (two failed, at sectors 4096 and 4480, and fell back to UDMA 2, which then ran normally); the debug kit 5 of 5, but its reads ran at 21-22 MB/s in 3 of 5 runs and at 86-87 MB/s in 2 (21.2, 86.2, 21.3, 21.8, and 87.1 asked as 6), while its writes held 86.5 MB/s: on that disk, adapter and cable UDMA 4 (63 MB/s) reads faster most of the time. The data came back intact every time |
| UDMA 6 | ran on none: the debug kit's disk does not offer it (UDMA 5 used); the 1.6 failed the check read and fell back; the 1.4 froze at every boot with the disk at UDMA 6, with the controller at 0xC7 and at 0xC6, and was recovered by netbooting a kernel without the switch (safe mode does the same, §3). The setting keeps 6 for adapters that are reported to manage it (user) |
| The first pilot | read through the disk driver: on the 1.4 a UDMA 5 transfer stalled twice; the driver's recovery held the boot for two minutes and then kept the mode. Since the module's own check read (§4.1), no stall has been seen |
| Boot-time rates | the check read's own DMA runs at 30-32 MB/s at UDMA 2, the bus's rate; the first pilot's reads through the driver at the same point of the boot gave 11-13 MB/s (not studied further) |

## 10. The Boot Manager's UDMA tab (user, 2026-12-10)
The user: "add the udma analyzer to the boot manager and make that also the place where we set udma modes"; a mode can be chosen only after its test passed.
`apps/oxos_boot_manager/udma_tab.cpp` (the tests, their results, the setting), the tab in `screen.cpp` and `main.cpp`, the switch and the check read shared
with the kernel module (`shared/disk_udma/disk_udma.cpp`), the judgement in `shared/disk_udma/udma_tests.cpp` (host unit tests:
`tests/unit/test_udma_tests.cpp`). The tab sits after SETTINGS (LIVE UPDATE, BOOT, SETTINGS, UDMA, EXTENSIONS, FTP, EXIT).

| Part | Behaviour (the user, 2026-12-10: the BOOT tab's look) |
|---|---|
| Heading | HARD DISK, a rule, the disk's model (IDENTIFY) at the right, as the BOOT tab heads each source |
| Rows | UDMA 2 to 6, as the BOOT tab's kernels. The lamp lit: `master_udma`, the mode a power up switches to. Badges level with the name, at the right: **ENABLED** (`master_udma`; green while it is the mode running, grey when another is, as in safe mode, which stays at UDMA 2 whatever is enabled: user, 2026-12-10), **ACTIVE** (the mode running now: the controller's timing byte, 0xC0 2, 0xC4 3, 0xC5 4, 0xC6 5, or 6 when IDENTIFY says the disk is at 6; xemu's IDENTIFY keeps reporting UDMA 5, so the byte decides), **DEFAULT** (always UDMA 2, the stock mode) |
| The line under a mode | supported: its test's rates, `W:86MB/s R:88MB/s` (whole MB/s, rounded; nothing for UDMA 2 untested); greyed out (the cursor passes it by): untested `UNAVAILABLE - PLEASE RUN TEST` in grey; slower than a lower mode `UNSUPPORTED` with its rates, and `UNSUPPORTED BY THE DISK`, in yellow; a failed test `UNSUPPORTED` with the rates it measured (`UNSUPPORTED: TEST FAILED` when it failed before measuring any), and `UNSUPPORTED: FROZE`, in red |
| Supported | UDMA 2 always; another once its test PASSED (`IsChoosable`) |
| A on a supported mode | ENABLE: asks "Enable UDMA N?" (its test's rates, "It's used from the next power up"), then writes `[compatibility] master_udma`: the lamp and ENABLED move there (ENABLED grey until a power up makes it the active mode) |
| Check box | above START TEST, always there and unticked at the start (user, 2026-12-10): ALSO TEST UDMA 6 (MAY HANG THE CONSOLE). Ticked, UDMA 6 is tested last even when the disk does not list it or refused it before (an IDE adapter may list less than it takes: the debug kit's lists 0-5); refused again, it shows UNSUPPORTED BY THE DISK |
| START TEST | asks first ("It writes a 128 MB file on E: and reads it back, about 15 seconds a mode"; with UDMA 6 ticked the amber line "UDMA 6 is last and may hang the console: then turn it off and on, holding B"), then tests UDMA 2 to 5, and 6 last when ticked, on its own thread. A box shows the mode, the step and a bar, and "DON'T TURN THE CONSOLE OFF"; tabs, BACK and every button wait until it ends. Then one line: PASSED: 2, 3, 4   SLOWER: 5; or, when the results file could not be written, "Couldn't save the results" |
| Safe mode | B at power up starts the Boot Manager at UDMA 2 (§3): where a console that froze at a mode comes back to |

**A mode's test:**
1. The marker `C:\OXOS\cache\oxos_udma_test_running.txt` written with the mode, written through to the disk and flushed.
2. The disk's first 8 MB read at UDMA 2 (the reference), then the disk and the controller switched to the mode (`SwitchUdmaMode`, tried even when the disk
   does not list it): an unlisted mode the disk refuses NOT_OFFERED; a listed one refused FAILED.
3. Three check reads (§4.1) at the mode, each compared with the reference (the slowest one's rate kept); a transfer that stalls or reports an error fails
   the mode at once. Then back to UDMA 2 and the reference read again: when it differs from the first, the disk changed under the check (the file
   system's own writes; the test file of the mode before changes the exFAT allocation data in the first 8 MB, which failed UDMA 3-5 on the debug kit when
   one reference served every mode, 2026-12-10), and steps 2-3 are made again, up to 3 times ("The disk kept changing during the test" after that).
4. Back at the mode, `E:\oxos_udma_test.bin`: 128 MB in 1 MB unbuffered writes and a flush, then read back twice the same way, every word checked (each
   block's words are its own, so a block from the wrong place shows); the write's rate and the slower read's kept. E: too full: the tests stop and say so.
5. The disk back at UDMA 2, the file deleted, the marker cleared (written through with 0: a delete could still be in the file cache when the console is
   turned off, and the next start would take the finished test for a frozen one), the result judged and saved.
When the tests end, the disk goes back to the mode it ran at before them.

**The judgement** (`JudgeRun`): not offered NOT_OFFERED; not switched, a check read that failed or differed, or the file back different FAILED; a write
or slowest read under 95 % of the best write or read of a lower mode tested (UDMA 2's included) SLOWER; else PASSED. The debug kit's UDMA 5 (§9, reads of
21 MB/s after UDMA 4's 63) comes out SLOWER.

**The results**: `C:\OXOS\cache\oxos_udma_tests.ini`, `[disk]` with the model and serial number IDENTIFY gives, without their padding spaces (disks often
right-justify the serial number; shown only for that disk: another disk starts untested), and `[udma_N]` with `status` (passed, slower, failed, froze,
not_offered), `check_mb_s`, `write_mb_s`, `read_mb_s`. The marker found at
the next start with a mode in it: that mode FROZE (saved), the tab opened on UDMA with "UDMA N froze the console" (key presses from before it dropped, so
B held for safe mode does not close it).

| Checked (xemu, 2026-12-10) | Result |
|---|---|
| B held: the Boot Manager, the UDMA tab at 480p | the rows, the lamp, ACTIVE and DEFAULT on UDMA 2, the rest greyed out; DOWN goes past them to START TEST |
| START TEST, A | the box with the steps; then the one-line summary; the rates (xemu's DMA finishes at once: they mean nothing there) |
| A on a supported mode, A | the lamp moved there; `master_udma` written |
| a marker for UDMA 4 put on the disk first | UDMA 4 FROZE, in red; a test afterwards replaced it; the marker read `0` after the tests |

