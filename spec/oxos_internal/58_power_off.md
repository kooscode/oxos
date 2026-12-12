# 58. Power-off and restart: the disk is safe before the power goes

Status: implemented 2026-12-10. Code: `kernel/src/hardware/chipset/smbus.cpp` (the SMC's "OS ready", the power-off sequence, the flush before a restart),
`kernel/src/hardware/ide/hard_disk.cpp` (FLUSH CACHE through the request queue), `kernel/src/filesystems/hddfs/dispatch.cpp` (the requests in progress),
`kernel/src/toasts/toast_overlay.cpp` (the notice). The SMC's registers are in spec/stock/12.

## 1. What was wrong
- The power button cut the power 0.2 s after the press whatever the kernel did: its flush of the disk's cache had no time to run.
- That flush, and every flush a title asked for, was written straight to the disk's registers; with a command in flight it was skipped and reported done.
- A reset and the kernel's own power cycle flushed nothing.

## 2. The SMC waits only for a kernel that said it is ready (observed 2026-12-10)
A kernel that answered the power button in different ways, on a debug kit and on a 1.4 console, the power button pressed by the test rig (a 2 s pulse):

| At the cold boot | Answer to the power button (SMC interrupt reason bit 0) | The SMC cut the power after |
|---|---|---|
| nothing | none, or 0x0D ← 2 ("button seen") | about 0.2 s |
| 0x1A ← 1 ("the OS is ready") | none | about 1 s |
| 0x1A ← 1 | 0x0D ← 2, then nothing | about 5.4 s |
| 0x1A ← 1 | 0x0D ← 2, then 0x0D ← 1 ("ready to power off") | at once (0.5 s with the disk's 125 ms) |

So the kernel writes 0x1A ← 1 at every cold boot (`InitSmcColdBoot`), answers the button with 0x0D ← 2 at once, and has about 5 s for the rest. Not
measured on a 1.6.

## 3. The power-off sequence
For the power button and `HalInitiateShutdown`. It runs from DPCs and a request's completion: no thread (a stack would cost every title pages), so the
title's threads and the disk's DPCs keep running while it waits.

| Step | What | Limit |
|---|---|---|
| 1 | the notice "Powering Off - Please Wait" (user, 2026-12-10), asked from the DPC and drawn by the run loop (`toasts::RequestNotice`); none with toasts off or without a run loop; the file system holds every request that arrives from now on (`HDDFSFsd`) | 20 ms, for the drawing |
| 2 | until no file-system request is in progress (`HDDFSCallsInProgress`): a change to a volume that was half-way (a rename, a file growing) is finished | 2 s after the start |
| 2a | with no request in progress: an exFAT volume this console marked dirty is marked clean again, one sector written through the disk's request queue (spec 07 §2.0g; since 2026-12-11) | as step 3 |
| 3 | FLUSH CACHE to the disk through its request queue, behind whatever is queued | 4.2 s after the start |
| 4 | the SMC is told: 0x0B ← 1, the disk spun down (STANDBY IMMEDIATE, unless a command is in flight), 125 ms, then 0x0D ← 1 (the button) or 0x02 ← 0x80 (`HalInitiateShutdown`) | - |

An idle console is through it in 22 ms and off 0.7 s after the press. Pressed 3 s into a 64 MB upload to an exFAT disk (a debug kit): the same 22 ms, the
flush reported done; after the next boot the file held 314 whole clusters, the volume had exactly 314 fewer free, and the file was deleted without error.

## 4. A reset and the kernel's power cycle
`HalReturnToFirmware` (every routine but the quick reboot, and not after a fatal error) and `PowerCycle` first wait for the file system's requests in
progress, 1 s at most, then mark an exFAT volume this console marked dirty clean again (spec 07 §2.0g, only when no request is left in progress) and
flush the disk's cache through its request queue. At passive level only: at a raised IRQL none of it can wait, and the restart goes on without.

## 5. FLUSH CACHE through the request queue
`IRP_MJ_FLUSH_BUFFERS` on the disk is queued like a read or a write (`DiskFlush`, then `DiskFlushCache` in its turn), so it never meets a command in
flight; it is polled, 2 s at most, and its error is reported, where the earlier one was skipped, and reported done, whenever the channel was busy.

## 6. Not covered
- The power lost at the wall: nothing runs. The order of the driver's writes covers that (spec/oxos_internal/07 §2.0d).
- A title that keeps several threads writing: requests that arrive after the button are held, so the count falls; a request already inside the driver
  for over 2 s is not waited for.
- `IoMarkIrpMustComplete` stays a call that does nothing (the stock kernel counts such requests and waits for them at shutdown): the count of §3 step 2
  serves OXOS's own file system instead.
