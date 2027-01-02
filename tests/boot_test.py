#!/usr/bin/env python3
"""Boot a BIOS image in xemu and check milestone conditions through the QMP monitor.

The kernel's boot self-tests (tests/kernel_self_tests/kernel_self_tests.cpp) leave results in globals that are located through the linker map and read with HMP
`x`.

usage: boot_test.py --bios build/kernel/self_tests/bios.bin --map build/kernel/self_tests/oxoskrnl.map [--mcpx-rom mcpx.bin] [--xemu PATH]
"""
import argparse
import hashlib
import hmac, json, os, re, shutil, struct, subprocess, sys, tempfile, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from qcow2 import Qcow2
import exfat  # noqa: E402
from fatx import FATX, FATXWriter  # noqa: E402
import mkxiso  # noqa: E402
import mkudf  # noqa: E402
import mkcci  # noqa: E402
from controller_test import XEMU_UNATTENDED_DISPLAY, qmp, xemu_env  # noqa: E402
from virtual_gamepad import XEMU_NO_PAD_BINDING, XEMU_PORT1_BINDING, VirtualPad  # noqa: E402


def map_symbols(path):
    syms = {}
    for line in open(path):
        m = re.match(r"\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{16})", line)
        if m:
            syms[m.group(1)] = int(m.group(2), 16)
    return syms


class Monitor:
    def __init__(self, path, syms):
        self.path, self.syms = path, syms

    def hmp(self, cmd):
        r = qmp(self.path, "human-monitor-command", **{"command-line": cmd})  # fails the test when xemu does not answer (it froze)
        return r.get("return", r)

    def addr(self, name):
        """A symbol's address: a C name, a global C++ name, or a namespaced one ("hardware::ide::DiskLengthInSectors", in
        namespace xk), as the linker map spells them."""
        if "::" in name:
            parts = name.split("::")
            parts = parts if parts[0] == "xk" else ["xk"] + parts
            prefix = "?" + parts[-1] + "@" + "@".join(reversed(parts[:-1])) + "@@"
        else:
            prefix = f"?{name}@@"
        for k, v in self.syms.items():
            if k in ("_" + name, name) or k.startswith(prefix):
                return v
        sys.exit(f"symbol {name} not in map")

    def read(self, name):
        out = self.hmp(f"x/1wx {self.addr(name):#x}")
        return int(out.split(":")[1].split()[0], 16)

    def read_offset(self, name, offset):
        out = self.hmp(f"x/1wx {self.addr(name) + offset:#x}")
        return int(out.split(":")[1].split()[0], 16)

    def pause(self):
        """Stops the emulated CPU: what the checks read next cannot change under them."""
        self.hmp("stop")

    def resume(self):
        self.hmp("cont")

    def rate(self, name, seconds=2.0):
        return self.rates([name], seconds)[0]

    def rates(self, names, seconds=2.0):
        """The rates of several counters over the same window."""
        v0, t0 = [self.read(n) for n in names], time.monotonic()
        time.sleep(seconds)
        v1, t1 = [self.read(n) for n in names], time.monotonic()
        return [(b - a) / (t1 - t0) for a, b in zip(v0, v1)]


def run_checks(mon, hdd=None, title_map=None):
    exc = mon.read("core::LastExceptionVector")
    tick_rate = mon.rate("KeTickCount")
    timer_rate = mon.rate("KiTestTimerTicks")
    eip = int(re.search(r"EIP=([0-9a-f]+)", mon.hmp("info registers")).group(1), 16)
    values = {name: mon.read(name) for name in (
        "core::BootStage", "KiTestDpcCount", "KiTestOneShotFired", "KiTestEventState",
        "KiTestRtcCount", "KiTestRtcDisconnected", "KiTestRtcIrqlOk")}
    m2b = {name: mon.read(name) for name in ("core::LastBugCheckCode", "KiTestPingA", "KiTestPingB", "KiTestSleepMs", "KiTestSemaphoreConsumed",
        "KiTestMutantOk", "KiTestWaitAnyIndex", "KiTestWaitAllStatus", "KiTestTimeoutStatus", "KiTestJoinOk", "KiTestFpuOk", "KiTestThreadsDone")}
    m2bp = {name: mon.read(name) for name in ("KiTestApcKernelRan", "KiTestApcNormalAtPassive", "KiTestApcRewaitOk", "KiTestSpecialApcAtApcLevel",
        "KiTestUserApcRan", "KiTestUserApcStatus", "KiTestAlertStatus", "KiTestCriticalRegionOk", "KiTestSuspendOk", "KiTestQueueProcessed",
        "KiTestQueueTimeout", "KiTestDeviceQueueOk", "KiTestBoostPriority", "KiTestApcSuiteDone")}
    m2c = {name: mon.read(name) for name in ("KiTestMmContiguousOk", "KiTestMmAlignedOk", "KiTestMmReuseOk", "KiTestMmRelocateOk", "KiTestMmSystemOk",
        "KiTestMmIoSpaceOk", "KiTestMmPoolOk", "KiTestMmLayoutOk", "KiTestMmThreadChurnPages", "KiTestMmContiguousVa", "KiTestMmDone",
        "KiTestVmReserveCommitOk", "KiTestVmImageOk", "KiTestVmTopDownOk", "KiTestVmFreeRulesOk", "KiTestVmProtectOk", "KiTestVmPagesRestored",
        "KiTestVmStatsOk")}
    m3a = {name: mon.read(name) for name in ("KiTestObHandlesOk", "KiTestObNamedOk", "KiTestObNamespaceOk", "KiTestObNameErrorsOk", "KiTestPsThreadOk",
        "KiTestPsNotifyCount", "KiTestNtApcOk", "KiTestNtWaitMultipleOk", "KiTestObDuplicateOk", "KiTestObPoolBalanced", "KiTestObDone")}
    m3b = {name: mon.read(name) for name in ("KiTestIoOpenOk", "KiTestIoSyncRwOk", "KiTestIoQueryOk", "KiTestIoAsyncOk", "KiTestIoApcOk", "KiTestIoPortOk",
        "KiTestIoIoctlOk", "KiTestIoRelativeOk", "KiTestIoErrorsOk", "KiTestIoStartIoOk", "KiTestIoCloseOk", "KiTestIoDeleteOk", "KiTestIoPoolBalanced",
        "KiTestIoDone")}
    # The spinners (priority 1) get what the test suites leave over, which changes from one second to the next: both are measured over the same second, up to 5
    # times until both have run.
    for _ in range(5):
        spin_a, spin_b = mon.rates(["KiTestSpinA", "KiTestSpinB"], 1.0)
        if spin_a > 0 and spin_b > 0 and min(spin_a, spin_b) / max(spin_a, spin_b) > 0.3:
            break
    switches = mon.read_offset("KiPcr", 0x28 + 0x20)

    code, at = mon.read("core::LastExceptionCode"), mon.read("core::LastExceptionEip")
    print(f"exception vector {exc:#x} code {code:#x} at {at:#x}, EIP {eip:#x}, clock {tick_rate:.0f}/s, " f"periodic timer DPC {timer_rate:.1f}/s")
    print("  " + ", ".join(f"{k}={v}" for k, v in values.items()))
    print("  " + ", ".join(f"{k}={v:#x}" if k.endswith(("Status", "Code")) else f"{k}={v}" for k, v in m2b.items()))
    print("  " + ", ".join(f"{k}={v:#x}" if k.endswith("Status") or k.endswith("Timeout") else f"{k}={v}" for k, v in m2bp.items()))
    print("  " + ", ".join(f"{k}={v:#x}" if k.endswith("Va") else f"{k}={v}" for k, v in m2c.items()))
    print("  " + ", ".join(f"{k}={v}" for k, v in m3a.items()))
    print(f"  spinner rates {spin_a:.0f}/s and {spin_b:.0f}/s, context switches {switches}")
    return {
        "M1": {
            "reached idle (stage 0x30)": values["core::BootStage"] == 0x30,
            "no exception": exc == 0xFFFFFFFF,
            "clock ~1000 ticks/s": 900 <= tick_rate <= 1100,
            "EIP inside kernel": 0x80010000 <= eip < 0x80100000,
        },
        "M2a": {
            "DPC queued at boot ran once": values["KiTestDpcCount"] == 1,
            # A timer fires at the first tick after its due time (spec/stock/06 §5): every 11 ticks for a 10 ms period, 90.9 a second. The two counters
            # are read a few milliseconds apart, so the rate is within a tenth of that.
            "10 ms periodic timer: a DPC every 11 ticks (~91 a second)": 82 <= timer_rate <= 100,
            "300 ms one-shot timer fired once": values["KiTestOneShotFired"] == 1,
            "event set from timer DPC": values["KiTestEventState"] == 1,
            "RTC KINTERRUPT serviced 16 times": values["KiTestRtcCount"] == 16,
            "ISR ran at its IRQL": values["KiTestRtcIrqlOk"] == 1,
            "interrupt disconnected from a DPC": values["KiTestRtcDisconnected"] == 1,
        },
        "M2b": {
            "no bug check": m2b["core::LastBugCheckCode"] == 0,
            "event ping-pong 1000 rounds each": m2b["KiTestPingA"] == 1000 and m2b["KiTestPingB"] == 1000,
            "10 x 50 ms sleep ~500 ms": 495 <= m2b["KiTestSleepMs"] <= 530,
            "semaphore: 100 releases consumed": m2b["KiTestSemaphoreConsumed"] == 100,
            "mutant: recursion + hand-off to waiter": m2b["KiTestMutantOk"] == 1,
            "WaitAny returns index of timer": m2b["KiTestWaitAnyIndex"] == 1,
            "WaitAll on signalled events -> WAIT_0": m2b["KiTestWaitAllStatus"] == 0,
            "wait timeout -> STATUS_TIMEOUT": m2b["KiTestTimeoutStatus"] == 0x102,
            "join: terminated thread is signalled": m2b["KiTestJoinOk"] == 1,
            "x87 state survives switches (2 threads)": m2b["KiTestFpuOk"] == 2,
            "controller thread finished": m2b["KiTestThreadsDone"] == 1,
            "equal-priority spinners both run (quantum)": spin_a > 0 and spin_b > 0
                and min(spin_a, spin_b) / max(spin_a, spin_b) > 0.3,
        },
        "M2b+": {
            "kernel APC routines ran (3 APCs share the counter)": m2bp["KiTestApcKernelRan"] == 3,
            "normal kernel APC routine at PASSIVE": m2bp["KiTestApcNormalAtPassive"] == 1,
            "wait resumed after kernel APC": m2bp["KiTestApcRewaitOk"] == 1,
            "special APC at APC_LEVEL": m2bp["KiTestSpecialApcAtApcLevel"] == 1,
            "user APC ran and ended alertable wait": m2bp["KiTestUserApcRan"] == 1 and m2bp["KiTestUserApcStatus"] == 0xC0,
            "alert -> STATUS_ALERTED": m2bp["KiTestAlertStatus"] == 0x101,
            "critical region defers kernel APC": m2bp["KiTestCriticalRegionOk"] == 1,
            "suspend stops / resume restarts a thread": m2bp["KiTestSuspendOk"] == 1,
            "queue: 10 items processed": m2bp["KiTestQueueProcessed"] == 10,
            "queue: KeRemoveQueue timeout": m2bp["KiTestQueueTimeout"] == 0x102,
            "device queue semantics": m2bp["KiTestDeviceQueueOk"] == 1,
            "wake-up boost 8 + 2 = 10": m2bp["KiTestBoostPriority"] == 10,
            "APC suite finished": m2bp["KiTestApcSuiteDone"] == 1,
        },
        "M2c": {
            "contiguous: VA=0x80000000|PA, top-down, size, data": m2c["KiTestMmContiguousOk"] == 1,
            "contiguous Ex: <16 MB, 64 KB aligned, write-combine": m2c["KiTestMmAlignedOk"] == 1,
            "free + realloc reuses block, pages restored": m2c["KiTestMmReuseOk"] == 1,
            "contiguous request moves an unlocked page in use, not a locked one": m2c["KiTestMmRelocateOk"] == 1,
            "system memory mapped/unmapped": m2c["KiTestMmSystemOk"] == 1,
            "MmMapIoSpace alias + MMIO pass-through": m2c["KiTestMmIoSpaceOk"] == 1,
            "pool: 500 blocks + large block": m2c["KiTestMmPoolOk"] == 1,
            "no user mappings, RO text, stack guard page": m2c["KiTestMmLayoutOk"] == 1,
            "150 thread lifetimes: no per-thread leak (<= 4 pages)": m2c["KiTestMmThreadChurnPages"] <= 4,
            "VM: reserve 1 MB, commit 64 KB (zeroed, RW), query": m2c["KiTestVmReserveCommitOk"] == 1,
            "VM: NtProtectVirtualMemory RW -> RO": m2c["KiTestVmProtectOk"] == 1,
            "VM: free rules (not-at-base, decommit, release)": m2c["KiTestVmFreeRulesOk"] == 1,
            "VM: XBE-style image at 0x10000 + conflict": m2c["KiTestVmImageOk"] == 1,
            "VM: MEM_TOP_DOWN": m2c["KiTestVmTopDownOk"] == 1,
            "VM: all pages returned": m2c["KiTestVmPagesRestored"] == 1,
            "MmQueryStatistics": m2c["KiTestVmStatsOk"] == 1,
            "memory suite finished": m2c["KiTestMmDone"] == 1,
        },
        "M3a": {
            "handles: multiples of 4, LIFO reuse, invalid handle": m3a["KiTestObHandlesOk"] == 1,
            "named objects: OPENIF, collision, open by name, root -4, deleted on last close": m3a["KiTestObNamedOk"] == 1,
            "directory + \\??\\Q: symlink + link/dir queries": m3a["KiTestObNamespaceOk"] == 1,
            "name errors: path/name not found, invalid": m3a["KiTestObNameErrorsOk"] == 1,
            "PsCreateSystemThreadEx: TLS, id, exit status": m3a["KiTestPsThreadOk"] == 1,
            "thread notify routine (create + exit)": m3a["KiTestPsNotifyCount"] >= 2,
            "NtQueueApcThread -> STATUS_USER_APC": m3a["KiTestNtApcOk"] == 1,
            "NtWaitForMultipleObjectsEx WaitAny": m3a["KiTestNtWaitMultipleOk"] == 1,
            "NtDuplicateObject": m3a["KiTestObDuplicateOk"] == 1,
            "objects freed (pool balanced)": m3a["KiTestObPoolBalanced"] == 1,
            "object suite finished": m3a["KiTestObDone"] == 1,
        },
        "M3b": {
            "open via \\??\\R: link, driver sees remaining path": m3b["KiTestIoOpenOk"] == 1,
            "synchronous read/write + file pointer + pended sync read": m3b["KiTestIoSyncRwOk"] == 1,
            "query/set information (I/O manager + driver classes)": m3b["KiTestIoQueryOk"] == 1,
            "asynchronous read: STATUS_PENDING, event, IO_STATUS_BLOCK": m3b["KiTestIoAsyncOk"] == 1,
            "APC completion routine": m3b["KiTestIoApcOk"] == 1,
            "completion port: IRP + mini packet + timeout": m3b["KiTestIoPortOk"] == 1,
            "IOCTL by handle and IoSynchronousDeviceIoControlRequest": m3b["KiTestIoIoctlOk"] == 1,
            "relative open through a file handle": m3b["KiTestIoRelativeOk"] == 1,
            "errors: sync failure, names, initializing, exclusive, access": m3b["KiTestIoErrorsOk"] == 1,
            "StartIo serialisation in order": m3b["KiTestIoStartIoOk"] == 1,
            "cleanup/close per file, device refs released": m3b["KiTestIoCloseOk"] == 1,
            "IoDeleteDevice / IoDeleteSymbolicLink": m3b["KiTestIoDeleteOk"] == 1,
            "I/O pool balanced": m3b["KiTestIoPoolBalanced"] == 1,
            "I/O suite finished": m3b["KiTestIoDone"] == 1,
        },
        "M3c": idex_checks(mon, hdd),
        "M3c-2": fatx_checks(mon, hdd),
        "M3c-3": dvd_checks(mon),
        "M4a": title_checks(mon, title_map),
        "M4b-1": {
            "EEPROM read (0xFFFF) + security section authenticated": mon.read("KiTestHalEepromOk") == 1,
            "settings: game region, video standard, unknown index": mon.read("KiTestHalSettingsOk") == 1 and mon.read("KiTestHalRegion") != 0,
            "save setting + read back, checksum kept": mon.read("KiTestHalSaveOk") == 1,
            "SMC tray state with a disc = 0x60": mon.read("KiTestHalTrayState") == 0x60,
            "HAL suite finished": mon.read("KiTestHalDone") == 1,
        },
        "M5a": rtl_checks(mon),
        "M5b": {f"SEH {n}": mon.read(f"KiTestSeh{n}Ok") == 1 for n in ["Divide", "PageFault", "Raise", "Unwind", "Nested",
                "Capture", "Guard", "Repeat"]} | {"SEH suite finished": mon.read("KiTestSehDone") == 1},
        "M5c": {f"Xc {n}": mon.read(f"KiTestXc{n}Ok") == 1 for n in ["Des", "ModExp", "Rsa", "Pkcs1",
               "Vector"]} | {"Xc suite finished": mon.read("KiTestXcDone") == 1},
        "M5d-1": misc_checks(mon),
    }


def is_exfat_disk(q):
    """A GPT disk (protective MBR): the exFAT layout (spec/oxos_internal/05_exfat_storage_spec.md)."""
    s0 = q.read(0, 512)
    return s0[510:512] == b"\x55\xAA" and s0[446 + 4] == 0xEE


def idex_checks(mon, hdd):
    if hdd is None:
        return {"HDD image attached": False}
    q = Qcow2(hdd)
    if is_exfat_disk(q):
        return idex_exfat_checks(mon, q)
    starts = [0, 0x55F400, 0x465400, 0x400, 0x177400, 0x2EE400]
    sigs_ok = all(
        [mon.read_offset("KiTestIdexPartitionSig", 16 * i + 4 * w) for w in range(4)]
        == list(struct.unpack("<4I", q.read(lba * 512, 16)))
        for i, lba in enumerate(starts))
    data = struct.unpack("<65536I", q.read(0x55F400 * 512, 0x40000))
    want = sum(v * (i | 1) for i, v in enumerate(data)) & 0xFFFFFFFF

    def mem(name, n):
        return b"".join(struct.pack("<I", mon.read_offset(name, i)) for i in range(0, n, 4))[:n]

    def ansi(name):  # STRING {Length, MaximumLength, Buffer}
        length = mon.read(name) & 0xFFFF
        buf = mon.read_offset(name, 4)
        raw = b"".join(struct.pack("<I", int(mon.hmp(f"x/1wx {buf + i:#x}").split(":")[1].split()[0], 16)) for i in range(0, length + 3, 4))
        return raw[:length]
    password = hmac.new(mem("XboxHDKey", 16), ansi("HalDiskModelNumber") + ansi("HalDiskSerialNumber"), hashlib.sha1).digest() + bytes(12)
    before, after = mon.read("hardware::ide::DiskSecurityWord") & 0xFFFF, mon.read("KiTestIdexSecurityAfter")
    print(f"  (IDENTIFY word 128: {before:#06x} at boot, {after:#06x} after)")
    return {
        "IDE pass-through: IDENTIFY, buffer rule, failing command completes": mon.read("KiTestIdexPassThroughOk") == 1,
        "drive password = HMAC-SHA1(XboxHDKey, model, serial)": mem("KiTestIdexPassword", 32) == password,
        "locked drive unlocked at boot (word 128: locked bit gone)": not (before & 4)
            or (after & 6) == 2 and mon.read("hardware::ide::DiskSecurityUnlocked") & 0xFF == 1,
        "disk identified: capacity of the image (64-bit size)": mon.read("hardware::ide::DiskLengthInSectors")
            | mon.read_offset("hardware::ide::DiskLengthInSectors", 4) << 32 == q.size // 512,
        "\\Device\\Harddisk0\\PartitionN on demand, names checked": mon.read("KiTestIdexNamesOk") == 1,
        "sector 0 of partitions 0-5 matches the image": sigs_ok,
        "256 KB DMA read (2 chunks) matches the image": mon.read("KiTestIdexBigOk") == 1 and mon.read("KiTestIdexBigSum") == want,
        "write + read back (page-crossing pool buffer)": mon.read("KiTestIdexWriteOk") == 1,
        "IOCTL partition info + drive geometry": mon.read("KiTestIdexIoctlOk") == 1,
        "alignment / bounds errors": mon.read("KiTestIdexErrorsOk") == 1,
        "IDE suite finished": mon.read("KiTestIdexDone") == 1,
        **lba48_kernel_checks(mon, q)}


def idex_exfat_checks(mon, q):
    """The IDE suite on an exFAT disk: Partition0 shows the retail reserved area (kept at sectors 1024-2047) and
    nothing beyond it; the folder partitions have no sectors of their own."""
    reserved = q.read(1024 * 512, 16)
    return {
        "exFAT layout detected (GPT, exFAT partition)": mon.read("storage::DiskHasEXFATLayout") & 0xFF == 1,
        "Partition0 sector 0 = the reserved-area copy at sector 1024": [
            mon.read_offset("KiTestIdexPartitionSig", 4 * w) for w in range(4)] == list(struct.unpack("<4I", reserved)),
        "Partition0 refuses access past the reserved area; folder partitions refuse raw reads": mon.read("KiTestIdexFolderOk") == 1,
        "write + read back (page-crossing pool buffer)": mon.read("KiTestIdexWriteOk") == 1,
        "IOCTL partition info + drive geometry": mon.read("KiTestIdexIoctlOk") == 1,
        "IDE suite finished": mon.read("KiTestIdexDone") == 1,
    }


# 48-bit addressing (spec/oxos_internal/04_lba48.md): the writes the kernel's self-test makes on a disk past the 28-bit limit, as (first LBA, sector count,
# tag); tests/kernel_self_tests/disk.cpp has the same list.
def lba48_writes(sectors):
    return [(0x0FFFFFFE, 1, 1), (0x0FFFFFFF, 1, 2), (0x10000000, 1, 3), (0x10000001, 1, 4), (0x0FFFFF80, 512, 5), (0x0FFFFE00, 256, 6), (0x20000000, 256, 7),
            (sectors - 8, 8, 8)]


def lba48_kernel_checks(mon, q):
    if q.size // 512 < 0x20001000:
        return {}
    return {
        "48-bit drive detected (IDENTIFY words 83/86)": mon.read("hardware::ide::DiskSupportsLba48") & 0xFF == 1,
        "48-bit self-test ran (target sectors were free)": mon.read("KiTestIdexLba48Ran") == 1,
        "48-bit writes read back (around 0x0FFFFFFF, 256-sector counts, end of disk)": mon.read("KiTestIdexLba48Ok") == 1,
    }


def lba48_disk_checks(copy, original):
    """After xemu exits: each pattern sits at exactly LBA * 512 in the image, and nothing landed near the start of
    the disk (a 28-bit command for sector 0x10000000 would wrap to sector 0). Not on an exFAT disk: the self-test leaves it alone (its writes would land in
    the volume), as idex_checks takes it apart."""
    sectors = copy.size // 512
    if sectors < 0x20001000 or is_exfat_disk(original):
        return {}
    writes = lba48_writes(sectors)
    placed = True
    for lba0, count, _ in writes:
        data = copy.read(lba0 * 512, count * 512)
        for n in range(count):
            lba = lba0 + n
            tag = [t for a, c, t in writes if a <= lba < a + c][-1]
            want = struct.pack("<4I", 0x3834424C, lba & 0xFFFFFFFF, lba >> 32, tag) + struct.pack("<124I",
                *(((lba & 0xFFFFFFFF) * 2654435761 & 0xFFFFFFFF) ^ i for i in range(4, 128)))
            placed &= data[n * 512:(n + 1) * 512] == want
    # The first 0x400 sectors (before X:) and the first sectors of each partition are unchanged, apart from the self-test's own write at sectors 0x3F0-0x3F7 and
    # the refurb record in sector 3 (the kernel counts the power cycle there at every boot), which must still not hold a test pattern.
    start = [lba for lba in range(0x400) if lba != 3 and not 0x3F0 <= lba < 0x3F8]
    changed = [lba for lba in start + [0x400, 0x177400, 0x2EE400, 0x465400, 0x55F400]
               if copy.read(lba * 512, 512) != original.read(lba * 512, 512)]
    if copy.read(3 * 512, 4) == b"LB48":
        changed.append(3)
    if changed:
        print(f"  (sectors changed near the start: {[hex(x) for x in changed]})")
    start_same = not changed
    return {
        "each 48-bit pattern at exactly LBA * 512 in the image": placed,
        "start of the disk and partition starts untouched (no 28-bit wrap)": start_same,
    }


def read_string(mon, name, length):
    words = [mon.read_offset(name, i) for i in range(0, length, 4)]
    raw = b"".join(struct.pack("<I", w) for w in words)
    return raw.split(b"\0")[0].decode("latin-1")


def wait_for_suite(mon, done_flag, seconds=60):
    """Waits (bounded) until a self-test suite says it has finished, so its results are read once they are final."""
    for _ in range(int(seconds * 4)):
        if mon.read(done_flag):
            return
        time.sleep(0.25)


def fatx_checks(mon, hdd):
    if hdd is None:
        return {"HDD image attached": False}
    wait_for_suite(mon, "KiTestFATXDone")  # its exFAT part writes a file past 4 GB: about 14 s after power-on
    q = Qcow2(hdd)
    if is_exfat_disk(q):
        v = exfat.EXFAT(q)
        dash = v.read_file("/C/xboxdash.xbe")
        names = "".join(x.name + "|" for x in v.listdir("/E"))
        clusters, serial = min(v.count * v.cs, 2 << 40) // 0x4000, v.serial
    else:
        c, e = FATX(q, "C"), FATX(q, "E")
        dash = c.read_file("xboxdash.xbe")
        names = "".join(n + "|" for n, *_ in e.listdir())
        clusters, serial = e.clusters, e.serial
    s = 0
    for b in dash:
        s = (s * 31 + b) & 0xFFFFFFFF
    return {
        "C:\\xboxdash.xbe read in odd pieces matches the image": mon.read("KiTestFATXReadOk") == 1 and mon.read("KiTestFATXReadLength") == len(dash) and
            mon.read("KiTestFATXReadSum") == s,
        "file information (standard, network open, name, mode)": mon.read("KiTestFATXInfoOk") == 1,
        "E:\\ enumeration matches the image": mon.read("KiTestFATXDirOk") == 1
            and read_string(mon, "KiTestFATXDirNames", 64) == names[:62],
        "create dir + 100 KB file, reopen and verify": mon.read("KiTestFATXWriteOk") == 1,
        "mask query, rename, delete, non-empty dir refused": mon.read("KiTestFATXRenameDeleteOk") == 1,
        "error statuses (not found, collision, dir/non-dir, names)": mon.read("KiTestFATXErrorsOk") == 1,
        "D: as a hard-disk folder reports 2048-byte sectors, the volume its own": mon.read("KiTestFATXTitleFolderOk") == 1,
        "volume information (size, serial, FATX)": mon.read("KiTestFATXVolumeOk") == 1 and mon.read("KiTestFATXTotalClusters") == clusters and
            mon.read("KiTestFATXSerial") == serial,
        "the file system's name (FATX, or exFAT on an exFAT disk)": mon.read("KiTestFATXNameLength") == (5 if is_exfat_disk(q) else 4),
        "free clusters balanced": mon.read("KiTestFATXFreeBalanced") == 1,
        "FATX suite finished": mon.read("KiTestFATXDone") == 1,
        **exfat_format_checks(mon, q)}


def exfat_format_checks(mon, q):
    """exFAT disk: a title-style format of X: empties the folder; E: refuses it (05_exfat_storage_spec.md §5)."""
    if not is_exfat_disk(q):
        return {}
    total, free = mon.read("KiTestEXFATFormatTotal"), mon.read("KiTestEXFATFormatFree")
    spc = mon.read("KiTestEXFATFormatSpc")
    print(f"  (X: after the format: {free} of {total} units of {spc * 512 // 1024} KB free)")
    # A FATX volume of 750 MB with the 64 KB clusters the format chose: 4 KB header, table rounded to 4 KB.
    length, cluster = 0x2EE00000, 0x10000
    fat = ((length // cluster + 1) * 2 + 0xFFF) & ~0xFFF
    clusters = (length - 0x1000 - fat) // cluster
    return {
        "X: formatted through its volume handle: folder emptied, header serial shown": mon.read("KiTestEXFATFormatOk") == 1,
        "X:'s format kept in C:\\OXOS\\cache\\oxos_cache_partitions.cache, and X: mounted with it after it was forgotten (a power-off)":
            mon.read("KiTestEXFATKeptFormatOk") == 1,
        "X: reports a 750 MB FATX volume in the format's cluster size, only its root directory in use": spc == 128 and total == clusters and free == total - 1,
        "E: refuses a format through its volume handle": mon.read("KiTestEXFATRefuseOk") == 1,
        "allocations through E: and Y: in turn succeed (the volume check below finds lost bitmap bits)": mon.read("KiTestEXFATCrossOk") == 1,
        "a FAT chain is followed only as far as the file's length (stale tail ignored, 3 new clusters)": mon.read("KiTestEXFATStaleOk") == 1,
        "an allocation size allocates nothing past the length (create and set-allocation)": mon.read("KiTestEXFATPreallocOk") == 1,
        "the end of a file that a PC never wrote reads as zeros, and the file takes a rename": mon.read("KiTestEXFATPartlyOk") == 1,
        "a file grows past 4 GB, reads back, shrinks and opens again for writing":
            mon.read("KiTestEXFATLargeOk") == 1,
        "exFAT names: 255 characters, Latin-1 too, listed whole, opened in capitals, renamed, deleted; 256 refused (43 on FATX)":
            mon.read("KiTestEXFATLongNameOk") == 1,
        "a file whose entry set kept a stale checksum (a hang between its writes) is listed, read and deleted, and then its folder; another is read":
            mon.read("KiTestEXFATTornOk") == 1,
    }


def dvd_checks(mon):
    wait_for_suite(mon, "KiTestDvdDone")  # it starts after the FATX suite
    big = mkxiso.TREE["media"]["big.bin"]
    names = "".join(n + "|" for n in mkxiso.listing_order(mkxiso.TREE))
    return {
        "\\Device\\CdRom0 + CHECK_VERIFY with a disc": mon.read("KiTestDvdDeviceOk") == 1,
        "SCSI pass-through as the stock kernel's: sense bytes and success on a refused command, Information 0 otherwise, the structure untouched, "
        "a short output buffer refused": mon.read("KiTestDvdPassThroughOk") == 1,
        "a title on the hard disk passes its disc check with an empty tray and without a drive": mon.read("KiTestDvdDiscCheckOk") == 1,
        "a DVD command the drive does not answer: DEVICE RESET and the command again; five in a row: STATUS_DISK_RESET_FAILED, then the drive answers "
        "(spec/stock/29 §4)": mon.read("KiTestDvdResetOk") == 1,
        "a disk chunk the disk is not ready for: SRST, polled, and the chunk read again (spec/stock/29 §4)": mon.read("KiTestDiskResetOk") == 1,
        "XDVDFS: 300 KB file (DMA chunks) matches the image": mon.read("KiTestDvdBigLength") == len(big) and
            mon.read("KiTestDvdBigSum") == mkxiso.checksum(big),
        "XDVDFS: \\??\\CdRom0: link, nested dirs, offsets, EOF": mon.read("KiTestDvdReadOk") == 1,
        "XDVDFS: the root is listed in the order its entries lie on the disc": mon.read("KiTestDvdDirOk") == 1
            and read_string(mon, "KiTestDvdDirNames", 64) == names,
        "XDVDFS: a create or an open for writing is refused as access denied, lookup errors": mon.read("KiTestDvdErrorsOk") == 1,
        "XDVDFS: physical sort key (GDFX name, start sector at FsContext)": mon.read("KiTestDvdSortKeyOk") == 1,
        "XDVDFS: a scatter read fills its pages with the file's data": mon.read("KiTestDvdScatterOk") == 1,
        "XDVDFS: files read as read-only, folders as read-only folders": mon.read("KiTestDvdAttributesOk") == 1,
        "RAW: Partition0 volume reads, sector alignment, no names": mon.read("KiTestDvdRawOk") == 1,
        "DVD suite finished": mon.read("KiTestDvdDone") == 1,
    }


TITLE_PATCHES = False  # set when the disk copy carries the test title's patch file


def write_title_patches(hdd_copy, title, title_map):
    """C:\\OXOS\\oxos_title_patches.ini for the test title (spec/oxos_internal/25 §3), on a FATX test disk."""
    global TITLE_PATCHES
    q = Qcow2(hdd_copy)
    try:
        w = FATXWriter(q, "C")
    except Exception:  # not a FATX disk (exFAT): no patch file
        return
    xbe = open(title, "rb").read()
    base, cert = struct.unpack_from("<I", xbe, 0x104)[0], struct.unpack_from("<I", xbe, 0x118)[0]
    tid, version = struct.unpack_from("<I", xbe, cert - base + 8)[0], struct.unpack_from("<I", xbe, cert - base + 0xAC)[0]
    syms = map_symbols(title_map)
    text = (f"; boot_test.py\r\n[{tid:08X}]\r\nname = test title: patch A\r\n"
            f"patch = {syms['_XkTitlePatchA']:X}: 11 11 11 11 > A0 A0 A0 A0\r\n"
            f"patch = {syms['_XkTitlePatchC']:X}: 00 00 00 00 > C0 ; other original bytes: not written\r\n"
            f"patch = FFF0: 00 > 90 ; below the image: skipped\r\n"
            f"[{tid:08X}/{version + 1}]\r\npatch = {syms['_XkTitlePatchB']:X}: 22 22 22 22 > B0 B0 B0 B0\r\n")
    w.makedirs("OXOS")
    w.write_file("OXOS\\oxos_title_patches.ini", text.encode())
    q.save(hdd_copy + ".new")
    os.replace(hdd_copy + ".new", hdd_copy)
    TITLE_PATCHES = True


REDIRECT = False  # set when the disk copy carries the launch redirect file (--redirect)



# What tests/make_test_disk.py puts on the tests' disk, kept in each settings file a test writes over it: the test titles start from xemu's drive.
TEST_DISK_SETTINGS = "[compatibility]\r\nlaunch_dvd_at_boot = yes\r\n"


def write_settings(w, text):
    """C:\\OXOS\\oxos_settings.ini on the disk W writes replaced with TEXT and TEST_DISK_SETTINGS."""
    w.makedirs("OXOS")
    try:
        w.delete_entry("OXOS\\oxos_settings.ini")
    except FileNotFoundError:
        pass
    w.write_file("OXOS\\oxos_settings.ini", (text + TEST_DISK_SETTINGS).encode())


def write_launch_redirect(hdd_copy):
    """C:\\OXOS\\oxos_settings.ini's [launch_redirect] (spec/oxos_internal/33 §6), on a FATX test disk: the relaunch goes to the
    disc's redirected\\ folder; the third launch's missing image goes to a target that does not exist either, so the
    kernel falls back to the image the page names (§4)."""
    global REDIRECT
    q = Qcow2(hdd_copy)
    w = FATXWriter(q, "C")
    text = ("; boot_test.py --redirect\r\n[dashboard]\r\ndashboard_1 = C:\\xboxdash.xbe\r\n[launch_redirect]\r\n"
            "relaunch_test = D:\\media\\second.xbe >> D:\\redirected\\second.xbe\r\n"
            "missing_target = e:/XkNoSuchDir/missing.xbe>>D:\\nowhere\\missing.xbe\r\n")
    write_settings(w, text)
    q.save(hdd_copy + ".new")
    os.replace(hdd_copy + ".new", hdd_copy)
    REDIRECT = True


# The test extensions (tests/extensions, spec/oxos_internal/34 §9.3) in their oxos_extensions.ini order: eight that load (plain_c in C, the SDK's three
# examples, run_once, whose image the kernel frees before the title starts, and slow_loop, whose first RunLoop after the cold boot takes 600 ms), four the
# kernel must unload or refuse, one switched off, one without the enabled = yes an extension needs to load (a copy of chain, which would load), and one in
# the folder that the list does not name.
EXTENSIONS_INI = ("; boot_test.py --extensions\r\n"
                  "[extension_test]\r\nextension = extension_test.xos\r\nenabled = yes\r\nanswer = 42\r\nboth = from the section\r\nlogging_enabled = no\r\n"
                  "[failload]\r\nextension = failload.xos\r\nenabled = yes\r\n"  # before chain, which takes its place
                  "[chain]\r\nextension = chain.xos\r\nenabled = yes\r\n"
                  "[plain C]\r\nextension = plain_c.xos\r\nenabled = yes\r\ngreeting = hello\r\n"
                  "[example_run_loop]\r\nextension = example_run_loop.xos\r\nenabled = yes\r\nlogging_enabled = yes\r\n"
                  "[example_kernel_hook]\r\nextension = example_kernel_hook.xos\r\nenabled = yes\r\nlogging_enabled = yes\r\n"
                  "[example_title_event]\r\nextension = example_title_event.xos\r\nenabled = yes\r\nlogging_enabled = yes\r\n"
                  "[run_once]\r\nextension = run_once.xos\r\nenabled = yes\r\n"
                  "[run_once_loop]\r\nextension = run_once_loop.xos\r\nenabled = yes\r\n"
                  "[slow_loop]\r\nextension = slow_loop.xos\r\nenabled = yes\r\n"
                  "[badversion]\r\nextension = badversion.xos\r\nenabled = yes\r\n"
                  "[oldversion]\r\nextension = oldversion.xos\r\nenabled = yes\r\n"
                  "[switched off]\r\nextension = disabled.xos\r\nenabled = no\r\n"
                  "[no enabled line]\r\nextension = notenabled.xos\r\n"
                  "[oxos_trainers]\r\nextension = oxos_trainers.xos\r\nenabled = yes\r\nlogging_enabled = yes\r\n"
                  "[legacyversion]\r\nextension = legacyversion.xos\r\nenabled = yes\r\n")
# The extensions' own ini files, next to them (spec/oxos_internal/34 §3.1): settings at the top, data sections after them. extension_test's has 300 sections
# of padding before the one it reads (past the first 16 KB, many 4 KB reads); its "both" is also in its oxos_extensions.ini section, where it must lose.
OWN_INI_FILES = {
    "extension_test": "; boot_test.py --extensions\r\nown = file\r\nboth = own ini wins\r\ntrainer_title = 584B04B8\r\n" +
                      "".join(f"[padding {i}]\r\nline = {'x' * 60}\r\n" for i in range(300)) +
                      "[Halo 2 cheats]\r\nInfinite Ammo = yes\r\nNever Die = no\r\n",
    "example_run_loop": "interval = 1\r\n",
    "example_title_event": "led_title = oxos KERNEL test title\r\n\r\n[OXOS kernel test title]\r\ngreeting = Hello from the data section.\r\n",
}


# The test title's section: two trainers (xktest.etm writes the mark 0xC0DE0001, xktest_two.etm 0xC0DE0002), the first one set, with a keys line the
# extension must not take for a switch. A third, xktest_new.etm (0xC0DE0003), is on the disk but not in the ini: the menu's scan adds it. xktest_gone.etm is
# in the ini but not on the disk (deleted): the scan removes its trainer 3 line, the section of a title it was the only trainer of (with the blank line and
# comment above it), and gives the title it was chosen for its other trainer, off.
TRAINERS_INI = ("; boot_test.py --extensions\r\n[584B04B8]\r\ntitle = OXOS kernel test title\r\ntrainer = xktest.etm\r\ntrainer_enabled = no\r\n"
                "1. Write the mark = yes\r\n1 keys = RIGHT STICK + D-PAD DOWN\r\n2. Unused = no\r\n"
                "trainer 1 = xktest.etm | build any | keys 1: RIGHT STICK + D-PAD DOWN\r\ntrainer 2 = xktest_two.etm | build any\r\n"
                "trainer 3 = xktest_gone.etm | build any\r\n"
                "\r\n; its only trainer deleted\r\n[584B00FF]\r\ntitle = Gone\r\ntrainer = xktest_gone.etm\r\ntrainer_enabled = yes\r\n1. Cheat = yes\r\n"
                "\r\n; its chosen trainer deleted\r\n[584B00FE]\r\ntitle = Chosen again\r\ntrainer = xktest_gone.etm\r\ntrainer_enabled = yes\r\n"
                "1. Cheat = yes\r\ntrainer 1 = xktest_gone.etm | build any\r\ntrainer 2 = xktest_two.etm | build any\r\n")
# The ini as the menu leaves it: the scan's trainer 4 and the deleted trainer's lines gone; the second trainer chosen and switched on with its cheat 1
# (TRAINER_MENU_KEYS).
TRAINERS_INI_AFTER = ("; boot_test.py --extensions\r\n[584B04B8]\r\ntitle = OXOS kernel test title\r\ntrainer = xktest_two.etm\r\ntrainer_enabled = yes\r\n"
                      "1. Write the mark = yes\r\n2. Unused = no\r\n"
                      "trainer 1 = xktest.etm | build any | keys 1: RIGHT STICK + D-PAD DOWN\r\ntrainer 2 = xktest_two.etm | build any\r\n"
                      "trainer 4 = xktest_new.etm | build unknown\r\n"
                      "\r\n; its chosen trainer deleted\r\n[584B00FE]\r\ntitle = Chosen again\r\ntrainer = xktest_two.etm\r\ntrainer_enabled = no\r\n"
                      "1. Write the mark = no\r\n2. Unused = no\r\ntrainer 2 = xktest_two.etm | build any\r\n")
TRAINER_MENU_PATH = "\\Device\\Harddisk0\\Partition2\\OXOS\\extensions\\oxos_trainers.xbe"
# At the menu where the trainer is chosen: right to the second trainer, down to the trainer's switch and on, down to cheat 1 and on, start the title.
TRAINER_MENU_KEYS = (("HATX", 1), ("HATY", 1), ("A", 1), ("HATY", 1), ("A", 1), ("START", 1))


def image_file_name(mon):
    """XeImageFileName: the XBE the kernel loaded last."""
    ptr = mon.read_offset("XeImageFileName", 4)  # ANSI_STRING: Length, MaximumLength, Buffer
    raw = b"".join(struct.pack("<I", int(w, 16)) for w in re.findall(r"0x([0-9a-f]{8})", mon.hmp(f"x/24wx {ptr:#x}").split(":", 1)[1]))
    return raw.split(b"\0")[0].decode("latin-1")


def use_trainer_menu(mon, pad, reboots, keys):
    """Waits for the trainer menu (oxos_trainers.xos starts it in place of the test title) after at least `reboots` quick reboots, then presses `keys` on the
    virtual pad. True when the menu came up."""
    for _ in range(300):
        if mon.read("KiQuickRebootCount") >= reboots and image_file_name(mon) == TRAINER_MENU_PATH:
            break
        time.sleep(0.1)
    else:
        return False
    time.sleep(4)  # the menu draws its logo, then reads the pad
    for control, value in keys:
        pad.set(control, value)
        time.sleep(0.15)
        pad.set(control, 0)
        time.sleep(0.4)
    return True


LARGE_TRAINER_BYTES = 5000  # a test trainer that does not fit the 4 KB state page of oxos_trainers


def make_test_trainer(title_id, mark_address, mark=0xC0DE0001, size=0x100):
    """A trainer (.etm, format 1, spec/oxos_internal/37) of our own for the test title: two cheats, both off in the file; its code writes mark to the test
    title's XkTitleTrainerMark when cheat 1 is on, 0xC0DE0000 when off. Entered with ebp at the trainer, as a dashboard's stub enters it. size: the file's."""
    switches, texts, ids, entry = 0x40, 0x50, 0x68, 0x20
    names = [b"OXOS test trainer", b"boot_test.py", b"Write the mark", b"Unused"]
    code = (b"\x80\xBD" + struct.pack("<I", switches) + b"\x00"            # cmp byte [ebp + switches], 0
            + b"\x74\x0B"                                                  # je off
            + b"\xC7\x05" + struct.pack("<II", mark_address, mark) + b"\xC3"        # mov dword [mark_address], mark; ret
            + b"\xC7\x05" + struct.pack("<II", mark_address, 0xC0DE0000) + b"\xC3") # off: mov dword [mark], 0xC0DE0000; ret
    data = bytearray(size)
    data[entry:entry + len(code)] = code
    data[switches:switches + 2] = b"\x00\x00"
    data[ids:ids + 12] = struct.pack("<III", title_id, 0, 0)
    at = 0x80
    for i, name in enumerate(names):
        struct.pack_into("<I", data, texts + 4 * i, at)
        data[at:at + len(name)] = name
        at += len(name) + 1
    struct.pack_into("<IHIIIIII", data, 0, len(data), 1, 0, switches, texts, ids, entry, 0)
    return bytes(data)


# [toasts]'s look for the extension test (spec/oxos_internal/36 §2.2), and what the kernel must hold after reading it: toasts::ToastLook's place (the
# top right) and its text, background and frame colours.
TOAST_LOOK_SETTINGS = ("; boot_test.py --extensions\r\n[toasts]\r\ntoast_location = TopRight\r\ntext_color = 255,255,255\r\n"
                       "bg_color = 0, 0, 128\r\nborder_color = 255,128,0\r\n")
TOAST_LOOK_WORDS = [2, 0xFFFFFF, 0x000080, 0xFF8000]


def write_extensions(hdd_copy, folder, title_map=None, large_trainer=False):
    """C:\\OXOS\\oxos_extensions.ini and the test extensions in C:\\OXOS\\extensions, on a FATX test disk, with the Universal Trainers test trainer (title_map:
    the test title's map, for its XkTitleTrainerMark). disabled.xos and unlisted.xos are copies of failload.xos: neither may load.
    large_trainer: the trainer the menu chooses does not fit oxos_trainers' state page (LARGE_TRAINER_BYTES)."""
    q = Qcow2(hdd_copy)
    w = FATXWriter(q, "C")
    w.makedirs("OXOS\\extensions")
    w.write_file("OXOS\\oxos_extensions.ini", EXTENSIONS_INI.encode())
    write_settings(w, TOAST_LOOK_SETTINGS)
    # Universal Trainers for the test title (0x584B04B8): its section has the first trainer set, off, and its cheat 1 on (off in the trainer file). The
    # trainer menu (oxos_trainers.xbe) comes up at the cold boot (its scan adds xktest_new.etm), and again at the relaunch when media\second.xbe is another
    # build (--other-build); at the last menu boot_test picks the second trainer and switches it and its cheat 1 on (TRAINER_MENU_KEYS). extension_test.xos
    # reads the mark the trainer writes (its settings trainer_mark, trainer_title).
    mark = map_symbols(title_map)["_XkTitleTrainerMark"] if title_map else 0
    w.makedirs("OXOS\\trainers")
    w.write_file("OXOS\\trainers\\xktest.etm", make_test_trainer(0x584B04B8, mark))
    w.write_file("OXOS\\trainers\\xktest_two.etm", make_test_trainer(0x584B04B8, mark, 0xC0DE0002, LARGE_TRAINER_BYTES if large_trainer else 0x100))
    w.write_file("OXOS\\trainers\\xktest_new.etm", make_test_trainer(0x584B04B8, mark, 0xC0DE0003))
    w.write_file("OXOS\\extensions\\oxos_trainers.ini", TRAINERS_INI.encode())
    w.write_file("OXOS\\extensions\\oxos_trainers.xbe", open(os.path.join(folder, "oxos_trainers.xbe"), "rb").read())
    for name, text in OWN_INI_FILES.items():
        if name == "extension_test":  # the mark's address in the test title, a setting
            text = text.replace("trainer_title = ", f"trainer_mark = {mark:X}\r\ntrainer_title = ")
        w.write_file(f"OXOS\\extensions\\{name}.ini", text.encode())
    for name in ("extension_test", "chain", "plain_c", "example_run_loop", "example_kernel_hook", "example_title_event", "run_once", "run_once_loop",
                 "slow_loop", "failload",
                 "badversion", "oldversion", "legacyversion", "oxos_trainers"):
        w.write_file(f"OXOS\\extensions\\{name}.xos", open(os.path.join(folder, f"{name}.xos"), "rb").read())
    for name in ("disabled", "unlisted"):
        w.write_file(f"OXOS\\extensions\\{name}.xos", open(os.path.join(folder, "failload.xos"), "rb").read())
    w.write_file("OXOS\\extensions\\notenabled.xos", open(os.path.join(folder, "chain.xos"), "rb").read())
    q.save(hdd_copy + ".new")
    os.replace(hdd_copy + ".new", hdd_copy)


def extension_state_pages(mon):
    """The state pages of the loaded extensions, in load order (none when no extension is loaded)."""
    state = mon.read("extensions::LoadedExtensions")
    if not state:
        return []
    count = int(mon.hmp(f"x/1wx {state:#x}").split(":")[1].split()[0], 16)
    # XK_EXTENSIONS_STATE: Count, then XK_EXTENSION[16] of 64 bytes, each starting with its OXOS_CONTEXT (State at +40).
    return [int(mon.hmp(f"x/1wx {state + 4 + 64 * i + 40:#x}").split(":")[1].split()[0], 16) for i in range(count)]


def extension_loaded_titles(mon):
    """The titles both extension_test.xos and plain_c.xos (the first and the last to count them, in one event) have
    seen loaded: their OXOS_EVENT_TITLE_LOADED counts; 0 before they load."""
    pages = extension_state_pages(mon)
    if len(pages) < 3:
        return 0
    def word(address):
        return int(mon.hmp(f"x/1wx {address:#x}").split(":")[1].split()[0], 16)
    return min(word(pages[0] + 4 * 8), word(pages[2] + 4 * 2))


def persisted_pages_for_titles(mon):
    """The persisted pages (present, bit 10: kept across quick reboots, never moved) from 0x61 to 0x3FDF, read from the page database (the PTEs of
    0x80000000-0x83FFFFFF at physical 0x3FF0000, spec/stock/09 §8): titles claim that memory, so the kernel keeps nothing there
    (spec/oxos_internal/34 §8.2). The saved display (the boot splash's, spec/oxos_internal/00 §3, or a title's last picture) is left out, as the kernel's
    own count leaves it out (memory::CountUnmovablePagesForTitle): titles free it at their first frame (spec/stock/33 §8)."""
    first, last = 0x61, 0x3FDF
    out = mon.hmp(f"xp/{last - first + 1}wx {0x3FF0000 + 4 * first:#x}")
    entries = [int(w, 16) for line in out.splitlines() if ":" in line for w in line.split(":")[1].split()]
    saved = mon.read("hardware::video::SavedDataAddress")
    saved_first = ((saved & 0x7FFFFFFF) >> 12) if saved else 0
    saved_end = saved_first
    while saved and first <= saved_end <= last and not entries[saved_end - first] & 0x200:  # up to the page that ends the allocation (bit 9)
        saved_end += 1
    return [first + i for i, e in enumerate(entries) if e & 0x401 == 0x401 and not saved_first <= first + i <= saved_end]


def extension_checks(mon, launches, hdd, other_build=False):
    """What the test extensions recorded in their state pages (tests/extensions/extension_test.cpp, chain.cpp,
    plain_c.c, the SDK's examples example_run_loop, example_kernel_hook and example_title_event, slow_loop.cpp) after `launches` launches: the cold boot's
    title and each quick reboot's
    (spec/oxos_internal/34 §9.3). The emulator is paused at the last launch (title_checks). other_build: the relaunch (media\\second.xbe) is another build
    of the test title, so the trainer menu comes again for it (spec/oxos_internal/37 §7.5b)."""
    def words(address, n):
        out = mon.hmp(f"x/{n}wx {address:#x}")
        return [int(w, 16) for line in out.splitlines() for w in line.split(":")[1].split()][:n]
    pages = extension_state_pages(mon)
    persisted = persisted_pages_for_titles(mon)  # a page kept across quick reboots where titles claim memory: none, as on the stock kernel
    count = len(pages)
    x = words(pages[0], 28) if count >= 1 else [0] * 28
    trap = mon.read("core::TrapHandler")  # none: run_once's is the last one registered
    look = [mon.read_offset("toasts::ToastLook", 4 * i) for i in range(4)]
    c = words(pages[1], 4) if count >= 2 else [0] * 4
    p = words(pages[2], 6) if count >= 3 else [0] * 6
    t = words(pages[5], 1) if count >= 6 else [0]  # example_title_event: its launches
    o = words(pages[6], 6) if count >= 7 else [0] * 6  # run_once
    s = words(pages[7], 4) if count >= 8 else [0] * 4
    trainer = words(pages[8], 2) if count >= 9 else [0] * 2  # oxos_trainers: the trainer that runs, from the page's start (its size, its format)
    # XK_EXTENSION: its context's ImageBase at +32, ImageSize at +36, Descriptor at +60: both 0 once a run-once extension's image is freed
    loaded = mon.read("extensions::LoadedExtensions")
    entries = [words(loaded + 4 + 64 * i, 16) for i in range(count)] if loaded else []
    freed = [i for i, e in enumerate(entries) if not e[9] and not e[15]]
    unmapped = [i for i, e in enumerate(entries) if "nmapped" in mon.hmp(f"gva2gpa {e[8]:#x}")]
    # C:\OXOS\log\extensions.log: one line per RunLoop call over 500 ms, all slow_loop's (the disk is read while the emulator is paused)
    log = FATX(Qcow2(hdd), "C").read_file("OXOS\\log\\extensions.log") or b""
    ini = FATX(Qcow2(hdd), "C").read_file("OXOS\\extensions\\oxos_trainers.ini") or b""  # as the trainer menu wrote it
    lost = len(FATX(Qcow2(hdd), "C").check()[2])  # clusters no entry reaches: what the disk check must have counted (delete_entry leaves them)
    lines = log.decode("latin-1").split("\r\n")
    delays = [re.fullmatch(r"extension slow_loop delayed extension loop by (\d+) ms", line) for line in lines if line.startswith("extension ")]
    hook_lines = [line for line in lines if line.startswith("[example_kernel_hook] ")]
    hook_start = "[example_kernel_hook] Starting extension example_kernel_hook version 1.0.0."
    hook_end = "[example_kernel_hook] Terminating extension example_kernel_hook version 1.0.0."
    hook_counts = [bool(re.fullmatch(r"\[example_kernel_hook\] NtOpenFile called [1-9]\d* times\.", line)) for line in hook_lines[1::3]]
    # Universal Trainers at the relaunch: the same build gets no second menu (the chosen trainer runs again), another build its own menu (spec 37 §7.5b).
    same_build = [line for line in lines if re.fullmatch(r"\[oxos_trainers\] 584B04B8: the title launches the same build again \([0-9A-F]{8}\): no menu "
                                                         r"\(\\Device\\CdRom0\\media\\second\.xbe\)\.", line)]
    menus = (" and again at the relaunch, another build of the title, which chose the second trainer and switched it on in oxos_trainers.ini" if other_build
             else ", which chose the second trainer and switched it on in oxos_trainers.ini; no menu at the relaunch, the same build, where it ran again")
    if not count:
        return {"extensions loaded (extensions::LoadedExtensions)": False}
    print(f"  (slow_loop: {s[1]} Loads, {s[2]} slow calls of {s[3]}; extensions.log: {len(lines) - 1} lines, {[l for l in lines if l.startswith('extension ')]})")
    return {
        "extension_test, chain, plain_c, the three examples, run_once, slow_loop, oxos_trainers and legacyversion loaded; failload unloaded, badversion, "
        "oldversion and run_once_loop refused; disabled, the one without enabled = yes and unlisted not loaded":
            count == 10 and s[0] == 0x574F4C53 and x[0] == 0x54534F58 and c[0] == 0x4E414843 and p[0] == 0x434E4C50,
        f"state page kept across the quick reboots: {launches} Loads, Generation {launches}": x[1] == launches and x[2] == launches and x[3] == 0 and
            c[1] == launches,
        "RunLoop called while the titles ran, never after Terminate": x[5] > 0 and x[6] == 0,
        f"oxos_extension_count/info (spec/oxos_internal/34 §4.5): extension_test loaded with its version and image, failload's Start FALSE, badversion's "
        f"and oldversion's API version (a later major, the 1.0 export ordinals), 'switched off' disabled, unlisted.xos not listed, a short Size, bad indexes, "
        f"the status line (export 442: its own, none on another, 63 characters kept), export 445's version text = oxos_kernel_version() "
        f"(result {x[23]})": x[23] == 1,
        f"C++ in an extension (spec/oxos_internal/34 §8.3): new and delete on the kernel's pool, a virtual call, a frame over a page without stack probes "
        f"(step {x[24]}; 1 = all)": x[24] == 1,
        f"oxos_disk_check (export 417, spec/oxos_internal/61): C: checked without a repair finds its entries, the {lost} clusters this test's disk "
        f"writer lost (it counted {x[26]}) and nothing else wrong; a report too small is refused (step {x[25]}; 1 = all)": x[25] == 1 and x[26] == lost,
        f"oxos_code_allocate and oxos_code_free (exports 418-419, spec/oxos_internal/34 §8.2): code written there runs, freed memory is given out again "
        f"(step {x[27]}; 1 = all)": x[27] == 1,
        f"trap handlers (export 413, spec/oxos_internal/50 §4.1) go with their extension's image: failload's at every launch (chain's refused {c[3]} times), "
        f"run_once's (taken at {o[5]} of {launches} launches; now {trap:#x})": c[3] == 0 and o[5] == launches and trap == 0,
        f"run-once extensions (spec/oxos_internal/34 §4.3a): run_once started and got its loading and loaded events at each of {launches} launches, no hook "
        f"and no other event ({o[1:5]}); the images of run_once and oxos_trainers, and no other's, freed before the title (extensions {freed}, no page there "
        f"{unmapped})":
            o[0] == 0x45434E4F and o[1] == launches and o[2] >= launches and o[3] == launches and o[4] == 0 and freed == unmapped == [6, 8],
        ("Universal Trainers: a trainer of " + (f"{LARGE_TRAINER_BYTES} bytes ran in pages of its own" if other_build else "256 bytes ran in the state page")
         + " (spec/oxos_internal/37 §3a)"): (trainer == [0x100, 1]) != other_build,
        # The cold boot's title may end before the 600 ms are up: the kernel then logs the call still running after its 500 ms wait at the title's end.
        "slow_loop's 600 ms RunLoop at the cold boot; the loop went on calling RunLoop in the later launches": s[1] == launches and s[2] <= 1 and s[3] > 2,
        "C:\\OXOS\\log\\extensions.log: 'extension slow_loop delayed extension loop by N ms' for it, once, 500 < N < 2000": len(delays) == 1 and delays[0] and
            500 < int(delays[0][1]) < 2000,
        "logging_enabled = no in extension_test's section, though it asks for the file and the serial port (oxos_set_log_target), and plain C without the "
        "line: none of their lines in extensions.log; the examples, with logging_enabled = yes, log there":
            not any(l.startswith("[extension_test]") for l in lines) and not any(l.startswith("[plain C]") for l in lines) and any(l.startswith("[example_kernel_hook] ") for l in lines),
        "example_run_loop: '1 s into this title.' from its RunLoop; at each title's end how long it ran": "[example_run_loop] 1 s into this title." in lines and
            sum(bool(re.fullmatch(r"\[example_run_loop\] This title ran \d+ s\.", l)) for l in lines) == launches - 1,
        f"example_kernel_hook: its start line at each of the {launches} launches (oxos_log's default: the file and the serial port); its NtOpenFile count and "
        "end line at each title's end": hook_lines[0::3] == [hook_start] * launches and hook_lines[2::3] == [hook_end] * (launches - 1) and
            len(hook_counts) == launches - 1 and all(hook_counts),
        f"example_title_event: {launches} launches in its state page; the title's name and the one before it": t[0] == launches and
            '[example_title_event] "OXOS Trainers" is starting, the first title since the cold boot.' in lines and  # the menu, before the disc
            any(l.startswith('[example_title_event] ') and 'the title before it was "OXOS kernel test title"' in l for l in lines),
        "example_title_event: the LED orange from its RunLoop, for the title led_title names (any case)":
            '[example_title_event] "OXOS kernel test title": the LED is orange.' in lines,
        "Terminate at each quick reboot": x[4] == launches - 1,
        "memory kept across the title (spec/oxos_internal/34 §8.2): the state pages and their index below 0x61000, where no title claims memory, and no "
        "persisted page from there to the top of the contiguous memory (0x3FDF), as on the stock kernel"
        + (f" (persisted: {[hex(p) for p in persisted]}, state pages: {[hex(p) for p in pages]})" if persisted or
           not all(0x80000000 <= page < 0x80061000 for page in pages) else ""): persisted == [] and
            all(0x80000000 <= page < 0x80061000 for page in pages),
        f"toasts (spec/oxos_internal/36): queued with an id and a wrong one refused at every launch; its own toast shown {x[20]} and hidden {x[21]} times "
        "(once a title has set its video mode), no event for another toast": x[19] == 1 and x[20] >= 1 and x[21] >= 1 and x[22] == 0,
        "toasts: toast_location and the three colours of oxos_settings.ini reached the kernel at the cold boot and stayed across the quick reboots "
        f"(place and colours {[hex(v) for v in look]})": look == TOAST_LOOK_WORDS,
        "events: a load and a loaded title per launch, an exit per quick reboot":
            x[7] >= launches and x[8] == launches and x[9] == launches - 1,
        "hook on NtOpenFile: the title's calls pass extension_test's hook, then chain's; its own (RunLoop) only chain's": x[10] > 0 and c[2] == x[10] + launches,
        "settings from oxos_extensions.ini and oxos_file_read": x[12] == 1 and x[13] == 1,
        "settings from the extension's own extension_test.ini, which win over its oxos_extensions.ini section": x[15] == 1,
        f"data: oxos_ini_section reads one section of a 28 KB extension_test.ini, keys with spaces; a missing section (step {x[16]}; 1 = all)": x[16] == 1,
        f"Universal Trainers (oxos_trainers.xos): the trainer menu first at the cold boot's disc (its scan adding the trainer new on the disk and removing "
        f"the deleted one's lines){menus}; that trainer then ran with its cheat 1 on (mark {x[17]:#x} at the test title's last exit, of {x[18]})":
            x[17] == 0xC0DE0002 and
            x[18] == 2 and "[oxos_trainers] 584B04B8: the trainer menu first (\\Device\\CdRom0\\default.xbe)." in lines and
            ("[oxos_trainers] 584B04B8: the trainer menu first (\\Device\\CdRom0\\media\\second.xbe)." in lines) == other_build and
            len(same_build) == (0 if other_build else 1) and
            lines.count("[oxos_trainers] OXOS kernel test title: trainer xktest_two.etm applied, 1 of 2 cheats on.") == (1 if other_build else 2) and
            ini == TRAINERS_INI_AFTER.encode(),
        "example_title_event: its title's greeting from the data section of its own ini":
            '[example_title_event] "OXOS kernel test title": Hello from the data section.' in lines,
        f"the SDK's file and folder functions: create, write, read, list, rename, delete (step {x[14]}; 1 = all)": x[14] == 1,
        f"plain C extension: {launches} Loads and loaded titles, its setting": p[1] == launches and p[2] == launches and p[5] == 1,
        "the kernel's memcpy, memset, memcmp and 64-bit division for extensions (exports 367-370 and 390-399)": p[3] == 1 and p[4] == 1,
    }


def kept_cache_format_checks(mon, title_map):
    """The second boot of test_exfat's disk, with the release kernel (no self-tests): X:'s format from the first boot (serial 0x12345678, 64 KB clusters,
    written by the FATX suite's title-style format) must come back from C:\\OXOS\\cache\\oxos_cache_partitions.cache after the cold boot, as the test
    title reads it (spec/oxos_internal/05 §5)."""
    if not title_map:
        return {"test title built": False}
    syms = map_symbols(title_map)
    def word(name):
        return int(mon.hmp(f"x/1wx {syms[name]:#x}").split(":")[1].split()[0], 16)
    for _ in range(160):  # the title's results are complete once its magic is there
        if word("_XkTitleResults") == 0x54544B58:
            break
        time.sleep(0.25)
    mon.pause()
    serial, spc = word("_XkTitleCacheSerial"), word("_XkTitleCacheSpc")
    mon.resume()
    return {f"X: after a cold boot keeps the format of the boot before: serial {serial:#x} (0x12345678), {spc} sectors per cluster (128)":
            serial == 0x12345678 and spc == 128}


def title_checks(mon, title_map, relaunch=False, reboots=0, extensions=False, pad=None, other_build=False, snapshot=None):
    # reboots: quick reboots before the title's first run (the ISO launcher's launch). With relaunch the console does not stop at the third launch: the
    # dashboard starts the test disc again, and the cycle repeats. So the checks pause the emulator for each reading: once the title's results are complete, and
    # at the third launch's dashboard, where it stays paused for the checks after this one (RAM, extensions). snapshot: kernel variables (names, a dict
    # filled with their values) read at the first pause, while the title still runs (the kernel's globals start again at each quick reboot).
    if not title_map:
        return {"test title built": False}
    syms = map_symbols(title_map)
    base = syms["_XkTitleResults"]
    for _ in range(40):  # the title starts after the kernel suites
        if mon.read("titles::TitleLaunched"):
            break
        time.sleep(0.25)
    # With the extensions, the trainer menu comes up in place of the disc at the cold boot. The relaunch (media\second.xbe) gets a menu of its own only when
    # it is another build of the title (other_build); the same build gets none. Each menu is one more quick reboot before the second run. pad drives them:
    # the trainer chosen and switched on at the last menu (TRAINER_MENU_KEYS), START (the title as it is set) at the cold boot's when another follows.
    menu = (2 if other_build else 1) if pad else 0
    if not pad:
        menu_shown = False
    elif other_build:
        menu_shown = use_trainer_menu(mon, pad, 0, (("START", 1),)) and use_trainer_menu(mon, pad, 2, TRAINER_MENU_KEYS)
    else:
        menu_shown = use_trainer_menu(mon, pad, 0, TRAINER_MENU_KEYS)
    for i in range(160):  # includes the quick reboot into media\second.xbe
        v = mon.hmp(f"x/1wx {base:#x}")
        if os.environ.get("XK_DEBUG"):
            print(i, time.time(), v.strip(), mon.read("titles::TitleLaunched"), mon.read("KiQuickRebootCount"))
        # The results are complete once the title has finished; with relaunch, in its second run (second.xbe).
        if v.split(":")[1].split()[0] == "0x54544b58" and (not relaunch or mon.read("KiQuickRebootCount") >= 1 + menu):
            break
        time.sleep(0.25)
    mon.pause()
    count = 9 + 16 + 3 + 16 + 1
    out = mon.hmp(f"x/{count}wx {base:#x}")
    try:
        words = [int(w, 16) for line in out.splitlines() for w in line.split(":")[1].split()][:count]
    except (ValueError, IndexError):  # no title mapped there (it never started): every title check fails
        words = []
    words += [0] * (count - len(words))

    def text(ws):
        return b"".join(struct.pack("<I", w) for w in ws).split(b"\0")[0].decode("latin-1")
    name, second = text(words[9:25]), text(words[28:44])
    launched = mon.read("titles::TitleLaunched")
    if snapshot is not None:
        snapshot.update({n: mon.read(n) for n in list(snapshot)})
    # The title patch words, read while paused too: once resumed, the title can end and its memory with it ("Cannot access memory").
    patch_words = {}
    if TITLE_PATCHES and not relaunch:  # after a relaunch the dashboard runs: the title's memory is gone
        for sym in ("_XkTitlePatchA", "_XkTitlePatchB", "_XkTitlePatchC"):
            reply = mon.hmp(f"x/1wx {syms[sym]:#x}")
            patch_words[sym] = None if "Cannot" in reply else int(reply.split(":")[1].split()[0], 16)  # None: no title mapped there
    mon.resume()
    checks = {
        "title launched from \\Device\\CdRom0\\default.xbe": words[1] == 1
            and launched == (3 if relaunch or reboots else 1),
        "XeImageFileName": name == "\\Device\\CdRom0\\default.xbe",
        "kernel thunks resolved: KeTickCount (data) + sleep": words[2] == 1,
        "pool, disc file read, system thread from the title": words[3] == 1 and words[4] == 1 and words[5] == 1,
        "path symbolic link \\??\\T: -> Partition1\\XkTest": words[6] == 1,
        "path links to a missing folder or a file fail as on the stock kernel (spec/stock/26)"
            + ("" if words[44] == 1 else f" (result {words[44]:#x})"): words[44] == 1,
        "XeLoadSection / XeUnloadSection (digest-checked)": words[7] == 1,
        "XcSHA known answer": words[8] == 1,
        "title finished": words[0] == 0x54544B58,
    }
    if relaunch:
        # The third launch: the dashboard, after the kernel's events for it (the extensions count them).
        for _ in range(200):
            if mon.read("KiQuickRebootCount") == 2 + reboots + menu and mon.read("titles::TitleLaunched") == 2 and (not extensions or
                    extension_loaded_titles(mon) >= 3 + reboots + menu):
                break
            time.sleep(0.1)
        mon.pause()
        # What the kernel wrote to the launch page for the dashboard (a dashboard may consume the page itself, as the stock one does).
        page = [mon.read_offset("titles::DashboardLaunchData", 4 * i) for i in range(3)]
        checks["missing image from the launch page: dashboard with LDP {type 1, reason 1, code 1}"] = \
            mon.read("titles::TitleLaunched") == 2 and page == [1, 1, 1]
        del checks["path symbolic link \\??\\T: -> Partition1\\XkTest"]  # keep.bin comes from the FATX self-test
        checks |= {
            "quick reboot (HalReturnToFirmware(2)): kernel re-entered (twice), LaunchDataPage re-adopted":
                mon.read("KiQuickRebootCount") == 2 + reboots + menu and
                mon.read("memory::PersistedPages") >= 1,
            "LaunchDataPage launch of media;second.xbe"
            + (", redirected to redirected\\second.xbe (oxos_settings.ini [launch_redirect])" if REDIRECT else "")
            + ", first run's results carried over": words[25] == 1 and
                second == ("\\Device\\CdRom0\\redirected\\second.xbe" if REDIRECT else "\\Device\\CdRom0\\media\\second.xbe"),
            "persisted launch page contents (type, title id, flags, data)": words[27] == 1,
            "\\??\\D: -> launch directory": words[26] == 1,
        }
        if pad:
            menus = "at the cold boot and of the relaunch (another build)" if other_build else "at the cold boot"
            checks[f"the trainer menu (oxos_trainers.xbe) in place of the disc {menus}; the second run got the launch page as the first run wrote it"] = \
                bool(menu_shown)
    else:
        checks["no relaunch without the flag file"] = words[25] == 0 and mon.read("KiQuickRebootCount") == 0
    if patch_words:
        checks["title patches: written where the original bytes are, not for another version or other bytes"] = (
            patch_words["_XkTitlePatchA"] == 0xA0A0A0A0 and patch_words["_XkTitlePatchB"] == 0x22222222 and patch_words["_XkTitlePatchC"] == 0x33333333)
    return checks


def ram_checks(mon, memory):
    """The RAM the kernel manages, read after the quick reboots: the cold boot's probe has to survive them."""
    pages = memory * 256
    return {
        # 2 = more than 64 MB; 1 (64 MB) and 3 (unclear: xemu at 64 MB) are both used as 64 MB.
        f"{memory} MB probed at the cold boot": (mon.read("memory::RamProbe") == 2) == (memory == 128),
        f"{pages} pages managed after the quick reboots": mon.read("memory::NumberOfPhysicalPages") == pages and
            mon.read("memory::HighestPhysicalPage") == pages - 1,
    }


# --- Disc images (spec/oxos_internal/16_virtual_discs.md): the ISO launcher on the disc mounts an image of the kernel
# test title (with relaunch.txt) from F:\titles on an exFAT disk; the title then runs from the image, relaunches itself (the mount survives the quick reboots)
# and ends in the dashboard.
ISO_KINDS = ("plain", "split", "cci", "splitcci", "large")


def iso_launch_setup(a, work, dvd, hdd_copy):
    xbe = open(a.title, "rb").read()
    tree = dict(mkxiso.TREE, **{"default.xbe": xbe, "relaunch.txt": b"quick reboot"})
    media = dict(tree["media"], **{"second.xbe": xbe})
    if a.iso_kind == "large":  # the file the title reads lies beyond 4 GB in a > 4 GB image
        media["a.txt"] = mkxiso.High(media["a.txt"])
    tree["media"] = media
    img = mkxiso.write_image(os.path.join(work, "inner.iso"), tree)
    os.remove(os.path.join(work, "inner.iso"))
    name = "Test Title"
    if a.iso_kind == "split":
        cut = (len(img) // 2) & ~0x7FF
        files = {f"{name}.1.iso": bytes(img[:cut]), f"{name}.2.iso": bytes(img[cut:])}
        launch = f"F:\\titles\\{name}.1.iso"
    elif a.iso_kind == "cci":
        cci = os.path.join(work, "inner.cci")
        mkcci.write(bytes(img), cci)
        files = {f"{name}.cci": open(cci, "rb").read()}
        launch = f"F:\\titles\\{name}"  # a folder: the launcher picks the image in it
    elif a.iso_kind == "splitcci":  # two CCI files, each for its half of the sectors
        cut = (len(img) // 2) & ~0x7FF
        files = {}
        for i, half in ((1, img[:cut]), (2, img[cut:])):
            cci = os.path.join(work, f"inner.{i}.cci")
            mkcci.write(bytes(half), cci)
            files[f"{name}.{i}.cci"] = open(cci, "rb").read()
        launch = f"F:\\titles\\{name}.1.cci"
    else:
        files = {f"{name}.iso": img}
        launch = f"F:\\titles\\{name}.iso"
    import fatx
    src = Qcow2(a.hdd)
    b = exfat.Builder(256 << 30, 16 << 10)

    def copy(part, letter, first=None, prefix=""):
        for n, attr, cl, sz, _ in part.listdir(first):
            dest = f"/{letter}{prefix}/{n}"
            if attr & 0x10:
                b.add(dest, attrs=attr)
                copy(part, letter, cl, f"{prefix}/{n}")
            else:
                b.add(dest, part.read_chain(cl, sz), attrs=attr)
    for letter in ("C", "E"):
        copy(fatx.FATX(src, letter), letter)
    folder = f"/F/titles/{name}" if a.iso_kind == "cci" else "/F/titles"
    for n, data in files.items():
        b.add(f"{folder}/{n}", data)
    b.write(hdd_copy, src.read(0, 0x400 * 512))
    mkxiso.write_image(dvd, {"default.xbe": open(a.iso_launch, "rb").read(), "iso.txt": launch.encode() + b"\r\n"})


def iso_checks(mon, a):
    # The image's counters while the title runs from it: its last launch (an image on the hard disk) unmounts the image (spec/oxos_internal/16 §5).
    names = ("storage::VirtualDiscLastMountStatus", "storage::VirtualDiscReads", "storage::VirtualDiscErrors")
    seen = dict.fromkeys(names, 0)
    checks = title_checks(mon, a.title_map, relaunch=True, reboots=1, snapshot=seen)
    status, reads, errors = (seen[n] for n in names)
    checks[f"image mounted by the launcher (storage::VirtualDiscLastMountStatus 0: {status:#x}), read without errors "
           f"({reads} reads, {errors} errors)"] = status == 0 and reads > 0 and errors == 0
    checks["the title's launch of an image on the hard disk (not in TDATA) unmounted the disc image (spec/oxos_internal/16 §5)"] = \
        mon.read("storage::VirtualDiscLaunchUnmounts") == 1
    return checks


# --- Checks of the other test phases (read from the running console over QMP, or from the serial log and the disk)
def rtl_checks(mon):
    for _ in range(80):
        if mon.read("KiTestRtlDone"):
            break
        time.sleep(0.25)
    names = ["Sprintf", "Interlocked", "CritSec", "RwLock", "Strings", "Math", "Refurb", "Time", "Dbg", "Boost", "Fpu"]
    out = {f"Rtl {n}": mon.read(f"KiTestRtl{n}Ok") == 1 for n in names}
    out["Rtl suite finished"] = mon.read("KiTestRtlDone") == 1
    if not out["Rtl Refurb"]:
        steps = [mon.read_offset("KiTestRtlRefurbSteps", 4 * i) for i in range(4)]
        print(f"  (Refurb: first read {steps[0]:#x}, signature {steps[1]:#x}, write and read again {steps[2]:#x}, " f"short length {steps[3]:#x})")
    return out


def hw_info_ok(mon):
    flags, revs = mon.read("XboxHardwareInfo"), mon.read_offset("XboxHardwareInfo", 4)
    boot_id = int(mon.hmp("xp/1wx 0xfd000000").split(":")[1].split()[0], 16)
    print(f"  (XboxHardwareInfo: flags {flags:#x}, GPU {revs & 0xFF:#x}, MCPX {revs >> 8 & 0xFF:#x}; " f"NV2A boot ID {boot_id:#x})")
    return revs & 0xFF == boot_id & 0xFF and revs >> 8 & 0xFF != 0


def misc_checks(mon):
    for _ in range(80):
        if mon.read("KiTestMiscDone"):
            break
        time.sleep(0.25)
    print(f"  (performance counter: {mon.read('KiTestMiscPmTicksPerSecond')} per KeTickCount second)")
    print(f"  (PHY: PhyInitialize -> {mon.read('KiTestMiscPhyStatus'):#x}, link state {mon.read('KiTestMiscPhyLink'):#x})")
    return {
        "FATX dismount by name, remount on next open, not-mounted error": mon.read("KiTestMiscDismountOk") == 1,
        "disc dismount + remount": mon.read("KiTestMiscDiscRemountOk") == 1,
        "Fsc cache size limits": mon.read("KiTestMiscFscOk") == 1,
        "PhyInitialize completes (success or E_FAIL), link state read": mon.read("KiTestMiscPhyStatus") in (0, 0x801F0001),
        "CMOS clock-set signature: write, verify, damaged byte detected": mon.read("KiTestMiscCmosOk") == 1,
        "SMC tray events update the tray cache and change count": mon.read("KiTestMiscSmcOk") == 1,
        "the tray state read from the SMC is kept: a second read makes no SMBus transaction": mon.read("KiTestMiscTrayCacheOk") == 1,
        f"the LED flashes while the tray closes until its result, and not on a console without a DVD drive ({mon.read('KiTestMiscLedOk'):#x}, "
        f"7 = all)": mon.read("KiTestMiscLedOk") == 7,
        "performance counter: 3.375 MHz, monotonic, matches the clock": mon.read("KiTestMiscPerfOk") == 1,
        "FATX scatter/gather: NtWriteFileGather + NtReadFileScatter round trip": mon.read("KiTestMiscScatterOk") == 1,
        "ACPI SCI (IRQ 12) delivered and acknowledged (PM timer overflow)": mon.read("hardware::chipset::SciCount") >= 1,
        "XboxHardwareInfo: GpuRevision = NV2A boot ID, McpRevision set": hw_info_ok(mon),
        "TV encoder: every SD and HD mode word programs the Conexant registers (read back)": mon.read("KiTestAvModesTried") == 15 and
            mon.read("KiTestAvModesOk") == 15,
        "TV encoder options: WSS/CGMS, flicker filter, captions, luma filter (Conexant registers)": mon.read("KiTestAvOptionsOk") == 0x1F,
        f"AV pack pulled and put back: outputs off, then on with the DACs of the mode word, also of a word handed over by another kernel "
        f"({mon.read('KiTestAvPackOk'):#x}, 0xf = all)": mon.read("KiTestAvPackOk") == 0xF,
        "misc suite finished": mon.read("KiTestMiscDone") == 1,
    }


def cut_in_a_section(xbe):
    """The XBE cut in the middle of the file data of the last section that is loaded at launch (flag 2, preload): every read before it is whole, the read
    of that section gets half of what it asks for, and no later read is made."""
    base, count, headers = struct.unpack_from("<I", xbe, 0x104)[0], struct.unpack_from("<I", xbe, 0x11C)[0], struct.unpack_from("<I", xbe, 0x120)[0]
    preloaded = []
    for i in range(count):
        flags, _address, _size, raw_at, raw_size = struct.unpack_from("<5I", xbe, headers - base + 0x38 * i)
        if flags & 2 and raw_size:
            preloaded.append((raw_at, raw_size))
    raw_at, raw_size = max(preloaded)
    return xbe[:raw_at + raw_size // 2]


def dash_checks(mon, evox=False, xbl=False, order="", evox_cut=False, allow_broken=False):
    for _ in range(60):
        if mon.read("titles::TitleLaunched"):
            break
        time.sleep(0.25)
    time.sleep(4)
    exc = mon.read("core::LastExceptionVector")
    t0 = mon.read("KeTickCount")
    time.sleep(0.5)
    ticking = mon.read("KeTickCount") > t0
    # Boot-only memory (spec/oxos_internal/18): pages freed, and the page database (the PTEs at 0x83FF0000) no longer maps the splash's code; the tables of
    # xemu's encoder (a Conexant) stay mapped.
    boot_freed = (bin(mon.read("memory::BootPagesFreed")).count("1")
                  + bin(mon.read_offset("memory::BootPagesFreed", 4)).count("1"))
    def mapped(name):
        pfn = (mon.addr(name) & 0x03FFFFFF) >> 12
        return int(mon.hmp(f"x/1wx {0x83FF0000 + 4 * pfn:#x}").split(":")[1].split()[0], 16) & 1
    boot_code_present, tables_present = mapped("boot_splash::StartSplash"), mapped("ConexantTablesStart")
    start = int(mon.hmp("xp/1wx 0xfd600800").split(":")[1].split()[0], 16)
    fb = start & 0x03FFFFFF
    words = []
    for off in range(0, 640 * 4 * 40, 4096):  # first 40 lines of a 640-wide 32 bpp surface
        out = mon.hmp(f"xp/16wx {fb + off:#x}")
        words += [int(w, 16) for w in re.findall(r"0x([0-9a-f]{8})", out.split(":", 1)[1] if ":" in out else "")]
    ptr = mon.read_offset("XeImageFileName", 4)  # ANSI_STRING: Length, MaximumLength, Buffer
    raw = b"".join(struct.pack("<I", int(w, 16)) for w in re.findall(r"0x([0-9a-f]{8})", mon.hmp(f"x/16wx {ptr:#x}").split(":", 1)[1]))
    dash = raw.split(b"\0")[0].decode("latin-1")
    # Which dashboard should start (spec/oxos_internal/19): the first of --dash-order that is on the disk, else C:\xboxdash.xbe.
    # A cut file is refused and the next one listed starts, unless [compatibility] allow_broken_xbe = yes: then it is loaded as it is.
    listed_evox = evox and "evoxdash" in order.lower() and (not evox_cut or allow_broken)
    listed_xbl = xbl and "dashboard\\default.xbe" in order.lower()
    want = "\\Device\\Harddisk0\\Partition2\\" + ("evoxdash.xbe" if listed_evox else "Dashboard\\default.xbe" if listed_xbl else "xboxdash.xbe")
    case = (f"[dashboard] {order}" if order else "no [dashboard]") + (", EvoX on the disk" if evox else "") + (", XBL loader on the disk" if xbl else "")
    case += ", cut short in a section" if evox_cut else ""
    if evox_cut and allow_broken:  # only that the loader took it: what a title with half a section missing then does is its own business
        return {"M4b-2": {f"allow_broken_xbe = yes: the cut file is loaded and started: {dash} ({case})":
                          mon.read("titles::TitleLaunched") == 2 and mon.read("titles::LastLoadStatus") == 0 and dash == want}}
    # The boot screen's diagnostics (kernel/src/boot_splash), read once: the splash has ended.
    bs = {name: mon.read(f"boot_splash::{name}") for name in ("SplashFullMs", "SplashFrames", "SplashSource", "SplashStatus")}
    return {"M4b-2": {
        f"dashboard launched without a disc: {dash} "
        f"({case})": mon.read("titles::TitleLaunched") == 2 and
            mon.read("titles::LastLoadStatus") == 0 and dash == want,
        "no exception, clock running": exc == 0xFFFFFFFF and ticking,
        "AvSetDisplayMode called, CRTC start set": mon.read("hardware::video::SetDisplayModeCalls") >= 1 and fb != 0,
        "framebuffer has drawn pixels": any(w != 0 for w in words),
        f"boot splash faded in before the dashboard ({bs['SplashFrames']} frames, the full picture {bs['SplashFullMs']} ms after the screen came on)":
            bs["SplashFrames"] >= 3 and 0 < bs["SplashFullMs"] < 1000,
        "splash scene (flash, copied to RAM by the 2BL) drawn": bs["SplashSource"] == 2
            and bs["SplashStatus"] == 0,
        f"boot-only pages freed before the dashboard ({boot_freed} pages; the splash code's page free, the encoder "
        f"tables' kept)": boot_freed >= 5 and not boot_code_present and tables_present,
    }, "M5e": launch_reason_checks(mon)}


# Where --kfd and --loader put the image on C:.
HANDOVER_IMAGE = "C:\\OXOS\\bios\\handover_test.bin"


def handover_checks(mon, loader, kfd, boot_manager, dash_order=""):
    """Kernel From Disk (spec/oxos_internal/54) or the OXOS Loader (spec/oxos_internal/55), or both: the loader starts its kernel, which takes the place of
    the kernel in flash and boots the disk image as one would. The last kernel (the map is its own) was handed the console, then the dashboard ran: xemu's
    after Kernel From Disk alone. After the loader never the Xbox dashboard (here the loader itself as C:\\xboxdash.xbe) as the fallback: with no [dashboard]
    the OXOS Boot Manager when it is on the disk, else XODK Dash, each the first title (no quick reboot before it); a [dashboard] listing the loader passes
    it over as if nothing were listed (a loader is no dashboard: started, it would load its OXOS again); one listing only a missing dashboard gives the No
    Dashboard Found screen (code 13). The kernel that starts the loader may be OXOS itself: the loader hands over all the same."""
    booted_from, want_flags = (3, 0x80000001) if kfd else (4, 0x80000006)
    if loader and kfd:
        want_flags = 0x80000005  # X and B checked, and the loader's start passed on
    def physical(name):  # read where the kernel's image lies in RAM (virtual - 0x80000000): until the hand-over another kernel's mappings are in place
        out = mon.hmp(f"xp/1wx {mon.addr(name) - 0x80000000:#x}")
        return int(out.split(":")[1].split()[0], 16)
    handed = False
    for _ in range(480):  # the stock BIOS's boot, the loader, the hand-over: well within 2 minutes
        handed = physical("titles::BootedFrom") == booted_from and physical("titles::KernelFromDiskFlags") & 0x80000000
        if handed:
            break
        time.sleep(0.25)
    time.sleep(1)  # the kernel past its start-up's first steps, its own page tables in place
    flags = mon.read("titles::KernelFromDiskFlags")
    # The splash's counters at the first title's start, before a quick reboot clears them (the loader's start of XODK Dash, or a listed dashboard that quits
    # at once, can come within one poll): the last values read while KiQuickRebootCount was still 0. quick_reboot.S counts before it jumps and the counters
    # are cleared after it, so values read before the count is seen to move are the first kernel's.
    frames = full_ms = 0
    for _ in range(240):
        launched = mon.read("titles::TitleLaunched")
        sample = mon.read("boot_splash::SplashFrames"), mon.read("boot_splash::SplashFullMs")
        if mon.read("KiQuickRebootCount"):
            break
        frames, full_ms = sample
        if launched:
            break
        time.sleep(0.1)
    want = "\\Device\\Harddisk0\\Partition2\\" + (("OXOS\\apps\\oxos_boot_manager.xbe" if boot_manager else "OXOS\\apps\\xodk_dash.xbe") if loader
                                                    else "xboxdash.xbe")
    listed_loader = loader and "xboxdash" in dash_order.lower()  # the loader itself, as C:\xboxdash.xbe: passed over
    no_dashboard = loader and dash_order and not listed_loader    # only missing dashboards listed
    dash = ""
    for _ in range(240):
        dash = image_file_name(mon) if mon.read("titles::TitleLaunched") else ""
        if dash == want or (no_dashboard and mon.read("user_interface::FatalErrorCode") == 13):
            break
        time.sleep(0.25)
    version = read_string(mon, "extensions::KernelVersionText", 24)
    reboots = mon.read("KiQuickRebootCount")
    error = mon.read("user_interface::FatalErrorCode")
    # The splash (spec/oxos_internal/54 §7, 55 §4): both hand over the picture on screen, the flashed kernel's or the loader's, and the kernel continues from
    # it without a fade (one frame: its own picture, with the X and B hint, over the handed one).
    continued = frames == 1 and full_ms < 100
    who = ("the OXOS Loader's kernel, as the kernel in flash" if kfd else "the OXOS Loader under the kernel in flash") if loader else "the OXOS in flash"
    giver = "loader's kernel" if loader and kfd else "loader" if loader else "flashed kernel"
    return {
        f"the image's kernel was handed the console by {who} (record flags {flags:#x})": bool(handed) and flags == want_flags,
        f"its version says it came from the disk ({version})": "+kfd" in version,
        f"its splash continued from the {giver}'s picture without a fade ({frames} frames, the full picture {full_ms} ms "
        "after the screen came on)": continued,
        **({f"[dashboard] lists only a missing dashboard: the No Dashboard Found screen (code {error}), not the Xbox dashboard": error == 13 and not dash}
           if no_dashboard else
           {f"the loader listed as a dashboard is passed over: {dash or 'nothing'} ran first ({reboots} quick reboots before it)": dash == want
            and reboots == 0} if listed_loader else
           {f"then {dash or 'nothing'} ran" + (f" first, the Xbox dashboard skipped ({reboots} quick reboots before it)" if loader else ""): dash == want
            and (reboots == 0 or not loader)}),
        "no exception": mon.read("core::LastExceptionVector") == 0xFFFFFFFF,
    }


def boot_record_checks(hdd_copy, loader, kfd, image):
    """C:\\OXOS\\cache\\oxos_boot_info.ini after the run (spec/oxos_internal/54 §5, 55 §5): written by the OXOS in flash, or by the loader's kernel in its
    place ([flash] with loader = yes)."""
    raw = FATX(Qcow2(hdd_copy), "C").read_file("OXOS\\cache\\oxos_boot_info.ini")
    text = raw.decode("latin-1") if raw else ""
    sections, current = {}, None
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("[") and line.endswith("]"):
            current = sections.setdefault(line[1:-1], {})
        elif current is not None and "=" in line and not line.startswith(";"):
            key, value = (part.strip() for part in line.split("=", 1))
            current[key] = value
    booted, flash = sections.get("booted", {}), sections.get("flash", {})
    return {
        f"[booted]: from = {booted.get('from')}, file = {booted.get('file')}, version = {booted.get('version')}":
            booted.get("from") == ("disk" if kfd else "loader") and (booted.get("file", "").lower() == image.lower() if kfd else "file" not in booted)
            and "+kfd" in booted.get("version", ""),
        f"[flash]: version = {flash.get('version')}, loader = {flash.get('loader')}": bool(flash.get("version"))
            and flash.get("loader") == ("yes" if loader else None),
    }


def fatal_checks(mon):
    for _ in range(240):  # the disk wait times out first
        if mon.read("user_interface::FatalErrorCode"):
            break
        time.sleep(0.25)
    time.sleep(2)
    code, fb = mon.read("user_interface::FatalErrorCode"), mon.read("user_interface::FatalErrorFrameBuffer")
    lit = text = 0
    for y in range(72, 182, 8):  # the two digit cells (x 250-390)
        out = mon.hmp(f"xp/36wx {fb + (y * 640 + 250) * 4:#x}") if fb else ""
        lit += len(re.findall(r"0xffffffff", out))
    for y in range(204, 228, 2):  # the help's title, white text, centred (x 48-592)
        out = mon.hmp(f"xp/544wx {fb + (y * 640 + 48) * 4:#x}") if fb else ""
        text += len(re.findall(r"0x00ffffff", out))
    print(f"  (fatal error {code}, framebuffer {fb:#x}, {lit} lit digit samples, {text} title samples)")
    return {"M5f": {
        "no hard disk: disk fatal error (7/8/9)": code in (7, 8, 9),
        "error code drawn on screen": fb != 0 and lit > 20 and int(mon.hmp("xp/1wx 0xfd600800").split(":")[1].split()[0], 16) & 0x03FFFFFF == fb,
        "the error's title drawn under it": text > 20,
    }}, code


def blank_disk_fatal_checks(mon, reason, seconds, pad=None):
    """A blank (reason 1) or foreign (2) disk: the kernel counts down, formats it, finds no dashboard on it and stops
    with error 13, whose screen says to press X for the File Manager (spec/oxos_internal/30 §4, 32 §1). With pad,
    X is then pressed and the File Manager must start."""
    shown = 0
    for _ in range(4 * (seconds + 30)):
        if not shown and mon.read("user_interface::FatalErrorFrameBuffer") == 0 and mon.read("storage::DiskCountdownSeconds"):
            shown = int(mon.hmp("xp/1wx 0xfd600800").split(":")[1].split()[0], 16)  # the countdown on screen
        if mon.read("user_interface::FatalErrorCode") or mon.read("webserver::Serving"):
            break
        time.sleep(0.25)
    code, serving = mon.read("user_interface::FatalErrorCode"), mon.read("webserver::Serving")
    got = (mon.read("storage::DiskCountdownSeconds"), mon.read("storage::DiskCountdownReason"))
    print(f"  (fatal error {code}, upload server {serving}, countdown {got[0]} s, reason {got[1]})")
    checks = {f"countdown of {seconds} s, reason {reason}": got == (seconds, reason),
              "formatted, then no dashboard and X not pressed: error 13, no File Manager": code == 13 and serving == 0 and
              mon.read("gamepad::XButtonPressed") == 0}
    if pad and code == 13:
        time.sleep(3)  # the error screen sets up the controllers
        pad.set("X", 1)  # the pad's X is X in xemu's mapping
        for _ in range(80):
            if mon.read("webserver::Serving"):
                break
            time.sleep(0.25)
        pad.set("X", 0)
        checks[f"X on the error screen: the File Manager ({mon.read('gamepad::ControllersFound')} pads)"] = \
            mon.read("webserver::Serving") == 1 and mon.read("user_interface::FatalErrorCode") == 0
    if seconds:
        checks["the countdown screen was shown"] = shown != 0
    return {"blank disk": checks}


def upload_checks(mon, port, xbe, fs="exFAT"):
    """The File Manager (spec/oxos_internal/31, 32), opened by X held on a virtual pad during the splash, on a
    freshly formatted disk with no dashboard: the pad seen, the page, the drives,
    an upload read back through a listing, deleting a file and an empty folder, creating a folder, and a launch.
    fs="FATX" (--hdd instead of --blank-hdd): a FATX disk; its C: is not empty."""
    import http.client, json
    from urllib.parse import quote
    def request(method, path, body=None, timeout=30):
        c = http.client.HTTPConnection("127.0.0.1", port, timeout=timeout)
        c.request(method, path, body=body)
        r = c.getresponse()
        data = r.read()
        c.close()
        return r.status, data
    page = None
    for _ in range(240):  # the boot, the format, DHCP
        try:
            status, page = request("GET", "/", timeout=5)
            if status == 200:
                break
        except OSError:
            pass
        time.sleep(0.5)
    pads = mon.read("gamepad::ControllersFound")
    checks = {f"X seen during the splash ({pads} pads)": mon.read("gamepad::XButtonPressed") == 1, "the page is served": bool(page) and
              b"OXOS File Manager" in page}
    if not checks["the page is served"]:
        return {"upload server": checks}
    status, drives = request("GET", "/api/list?path=%2F")
    names = [e["name"] for e in json.loads(drives)] if status == 200 else []
    expected = {"C", "E", "F"} if fs == "exFAT" else {"C", "E"}  # an 8 GB FATX disk has no F:
    checks[f"the drives are listed ({', '.join(names)})"] = expected <= set(names)
    if "F" in names:  # a larger disk: F: takes a file and lists it back
        status, _ = request("PUT", "/api/file?path=%2FF%2Fon%20F.bin", b"F" * 5000)
        _, listing = request("GET", "/api/list?path=%2FF")
        listed = any(e["name"] == "on F.bin" and e["size"] == 5000 for e in json.loads(listing))
        checks[f"a file written to F: and listed ({status})"] = status == 201 and listed
    status, disk = request("GET", "/api/disk")
    disk = json.loads(disk) if status == 200 else {}
    checks[f"the disk is reported ({disk})"] = disk.get("fs") == fs and disk.get("bytes", 0) >= 8 << 30
    checks["the page asks for it (header, Drives: or Folders:)"] = b"/api/disk" in page and b"'Folders:'" in page
    blob = bytes((i * 7 + 3) & 0xFF for i in range(300000))
    status, _ = request("PUT", "/api/file?path=%2FE%2Fupload%20test%2Fdata.bin", blob)
    checks["a 300 KB upload into a new folder (201)"] = status == 201
    status, listing = request("GET", "/api/list?path=%2FE%2Fupload%20test")
    entries = json.loads(listing) if status == 200 else []
    checks["it is listed with its size"] = any(e["name"] == "data.bin" and e["size"] == len(blob) for e in entries)
    if fs == "exFAT":
        status, empty = request("GET", "/api/list?path=%2FY")  # a fresh disk: Y: is an empty folder
        checks[f"an empty folder lists as [] ({status} {empty[:40]!r})"] = status == 200 and json.loads(empty) == []
        # C: holds only what the kernel makes at every boot: C:\OXOS, with its log, extensions and cache folders (spec/oxos_internal/34 §3, 35)
        status, c = request("GET", "/api/list?path=%2FC")
        checks[f"C: on a fresh disk holds only the OXOS folder made at boot ({status} {c[:60]!r})"] = \
            status == 200 and [(e["name"], e["dir"]) for e in json.loads(c)] == [("OXOS", True)]
        status, o = request("GET", "/api/list?path=%2FC%2FOXOS")
        checks[f"C:\\OXOS holds the cache, extensions and log folders made at boot ({status} {o[:80]!r})"] = \
            status == 200 and sorted((e["name"], e["dir"]) for e in json.loads(o)) == [("cache", True), ("extensions", True), ("log", True)]
    status, _ = request("GET", "/api/list?path=%2FE%2F..")
    checks["'..' in a path is refused (400)"] = status == 400
    status, _ = request("PUT", "/api/file?path=%2FE%2Fdelete%20test%2Fx.bin", b"x" * 1000)
    status_full, _ = request("DELETE", "/api/file?path=%2FE%2Fdelete%20test")
    checks[f"a folder with a file in it is not deleted (409: {status_full})"] = status == 201 and status_full == 409
    status, _ = request("DELETE", "/api/file?path=%2FE%2Fdelete%20test%2Fx.bin")
    _, listing = request("GET", "/api/list?path=%2FE%2Fdelete%20test")
    checks[f"a file deleted ({status}, then {listing[:20]!r})"] = status == 200 and json.loads(listing) == []
    status, _ = request("DELETE", "/api/file?path=%2FE%2Fdelete%20test")
    _, listing = request("GET", "/api/list?path=%2FE")
    gone = not any(e["name"] == "delete test" for e in json.loads(listing))
    checks[f"the empty folder deleted ({status})"] = status == 200 and gone
    # A folder deleted with everything in it (recursive=yes): files over several directory reads, folders in folders, an empty one; the folder beside it stays.
    tree = [f"a file with a longer name {i}.bin" for i in range(60)] + ["one/two/three/x.bin", "one/two/y.bin", "one/z.bin", "four/x.bin"]
    sent = [request("PUT", "/api/file?path=" + quote(f"/E/tree/{name}"), b"x" * 100)[0] for name in tree]
    sent += [request("PUT", "/api/folder?path=" + quote("/E/tree/empty"))[0], request("PUT", "/api/file?path=" + quote("/E/tree beside/x.bin"), b"x")[0]]
    refused, _ = request("DELETE", "/api/file?path=%2FE%2Ftree")
    wrong, _ = request("DELETE", "/api/file?path=%2FE%2Ftree&recursive=no")
    _, listing = request("GET", "/api/list?path=%2FE%2Ftree")
    kept = len(json.loads(listing)) == 63
    checks[f"a full folder stays without recursive=yes (409: {refused}, {wrong})"] = set(sent) == {201} and refused == wrong == 409 and kept
    status, text = request("DELETE", "/api/file?path=%2FE%2Ftree&recursive=yes")
    _, listing = request("GET", "/api/list?path=%2FE")
    names = [e["name"] for e in json.loads(listing)]
    _, beside = request("GET", "/api/list?path=%2FE%2Ftree%20beside")
    checks[f"with it the folder goes with everything in it ({status} {text!r}), the one beside it stays"] = \
        status == 200 and "tree" not in names and [e["name"] for e in json.loads(beside)] == ["x.bin"]
    status, _ = request("DELETE", "/api/file?path=%2FE&recursive=yes")
    checks[f"a drive is not deleted with it either (403: {status})"] = status == 403
    status, text = request("DELETE", "/api/file?path=%2FE")
    said = b"Cannot delete /E (a top-level folder)" if fs == "exFAT" else b"Cannot delete E:\\ (a drive)"
    checks[f"a drive is not deleted (403: {status} {text!r})"] = status == 403 and text == said
    status, _ = request("PUT", "/api/folder?path=%2FE%2Fnew%20folder")
    again, _ = request("PUT", "/api/folder?path=%2FE%2Fnew%20folder")
    _, listing = request("GET", "/api/list?path=%2FE")
    made = any(e["name"] == "new folder" and e["dir"] for e in json.loads(listing))
    checks[f"a folder created (201: {status}), not twice (409: {again})"] = status == 201 and again == 409 and made
    request("PUT", "/api/file?path=%2FE%2Fnew%20folder%2Fa.txt", b"a")
    request("PUT", "/api/file?path=%2FE%2Fnew%20folder%2Fb.txt", b"b")
    status, _ = request("POST", "/api/rename?path=%2FE%2Fnew%20folder%2Fa.txt&name=c.txt")
    taken, _ = request("POST", "/api/rename?path=%2FE%2Fnew%20folder%2Fb.txt&name=c.txt")
    _, listing = request("GET", "/api/list?path=%2FE%2Fnew%20folder")
    names = sorted(e["name"] for e in json.loads(listing))
    checks[f"a file renamed ({status}), not onto a name in use (409: {taken}): {names}"] = \
        status == 200 and taken == 409 and names == ["b.txt", "c.txt"]
    status, _ = request("POST", "/api/rename?path=%2FE%2Fnew%20folder&name=renamed%20folder")
    _, listing = request("GET", "/api/list?path=%2FE%2Frenamed%20folder")
    moved = sorted(e["name"] for e in json.loads(listing)) == ["b.txt", "c.txt"]
    checks[f"a folder renamed, its files with it ({status})"] = status == 200 and moved
    status, _ = request("POST", "/api/rename?path=%2FE&name=Q")
    checks[f"a drive is not renamed (403: {status})"] = status == 403
    if xbe:
        data = open(xbe, "rb").read()
        status, _ = request("PUT", "/api/file?path=%2FE%2Fapp%2Fdefault.xbe", data)
        checks[f"an XBE uploaded ({len(data) >> 10} KB)"] = status == 201
        status, _ = request("POST", "/api/launch?path=%2FE%2Fapp%2Fdefault.xbe")
        checks["its launch is accepted"] = status == 200
        def running():
            ptr = mon.read_offset("XeImageFileName", 4)
            raw = b"".join(struct.pack("<I", int(w, 16)) for w in re.findall(r"0x([0-9a-f]{8})", mon.hmp(f"x/16wx {ptr:#x}").split(":", 1)[1]))
            return raw.split(b"\0")[0].decode("latin-1")
        launched, wanted = "", "\\Device\\Harddisk0\\Partition1\\app\\default.xbe"
        for _ in range(60):
            time.sleep(0.5)
            launched = running()
            if launched.endswith("default.xbe"):
                break
        checks[f"the console runs it: {launched}"] = launched == wanted
        # The name is set before the loader checks the file. A rejected XBE leaves the File Manager up (its screen shows "launch failed"); a running title has
        # stopped it, so the page no longer answers.
        time.sleep(10)
        try:
            answer, _ = request("GET", "/", timeout=5)
        except OSError as e:
            answer = type(e).__name__
        checks[f"the File Manager has stopped 10 s later ({answer})"] = answer != 200
    return {"upload server": checks}


def fsck_checks(path, volume, what):
    """The host's fsck.exfat -n on the volume of the disk at path (tests/exfat.py fsck_exfat): one check named what, which fails on anything it finds; no
    check, and a [SKIP] line, when fsck.exfat or qemu-img is not installed."""
    result = exfat.fsck_exfat(path, volume.lba, os.path.dirname(path))
    if result is None:
        print("  [SKIP] fsck.exfat: not installed (or qemu-img), or the volume is too large for the host to copy it out (16 TiB)")
        return {}
    if result[0]:
        print("  (fsck.exfat: " + "; ".join(result[1].splitlines()[-6:]) + ")")
    return {what: result[0] == 0}


def format_request_checks(mon, port):
    """Format Disk (spec/oxos_internal/31 §3): a disk with junk in its first sector is neither blank nor foreign, so the boot leaves it alone and takes it
    for FATX with partitions that are not there; the File Manager's format request makes it exFAT, the console reboots, and the page comes back (X is still
    held) on the new disk, which takes an upload."""
    import http.client, json
    def request(method, path, body=None, timeout=30):
        c = http.client.HTTPConnection("127.0.0.1", port, timeout=timeout)
        c.request(method, path, body=body)
        r = c.getresponse()
        data = r.read()
        c.close()
        return r.status, data
    def wait_for_page(tries):
        for _ in range(tries):  # the boot, DHCP
            try:
                status, page = request("GET", "/", timeout=5)
                if status == 200:
                    return page
            except OSError:
                pass
            time.sleep(0.5)
        return None
    page = wait_for_page(240)
    checks = {"the page is served": bool(page) and b"OXOS File Manager" in page}
    if not checks["the page is served"]:
        return {"format request": checks}
    checks["the page has the Format Disk button"] = b"Format Disk" in page and b"/api/format?confirm=" in page
    status, disk = request("GET", "/api/disk")
    disk = json.loads(disk) if status == 200 else {}
    checks[f"the junk disk is taken for FATX ({disk})"] = disk.get("fs") == "FATX"
    status, _ = request("PUT", "/api/file?path=%2FE%2Fbefore.bin", b"b" * 1000)
    checks[f"an upload to it fails ({status})"] = status != 201
    size = disk.get("bytes", 0)
    status, _ = request("POST", "/api/format")
    checks[f"no confirm=: refused (400: {status})"] = status == 400
    status, _ = request("POST", "/api/format?confirm=yes")
    checks[f"confirm=yes: refused (400: {status})"] = status == 400
    status, _ = request("POST", f"/api/format?confirm={size + 512}")
    checks[f"another disk's size: refused (400: {status})"] = status == 400
    status, _ = request("GET", f"/api/format?confirm={size}")
    checks[f"GET: refused (405: {status})"] = status == 405
    checks["the page has the REBOOT button"] = b"REBOOT" in page and b"/api/reboot" in page
    status, _ = request("GET", "/api/reboot")
    checks[f"a GET reboot: refused (405: {status})"] = status == 405
    status, text = request("POST", "/api/reboot")
    checks[f"REBOOT (200: {status} {text[:30]!r})"] = status == 200
    time.sleep(5)  # the reboot: the old page stops answering before the new boot serves it again
    page = wait_for_page(240)
    checks["the page is served again after REBOOT, the disk still taken for FATX"] = bool(page) and request("GET", "/api/disk")[1].find(b'"FATX"') > 0
    if not page:
        return {"format request": checks}
    status, text = request("POST", f"/api/format?confirm={size}", timeout=120)
    checks[f"the format request succeeds (200: {status} {text[:60]!r})"] = status == 200
    time.sleep(5)  # the reboot: the old page stops answering before the new boot serves it again
    page = wait_for_page(240)
    checks["the page is served again after the reboot"] = bool(page)
    if not page:
        return {"format request": checks}
    status, disk = request("GET", "/api/disk")
    disk = json.loads(disk) if status == 200 else {}
    checks[f"the disk is exFAT now ({disk})"] = disk.get("fs") == "exFAT" and disk.get("bytes", 0) >= 8 << 30
    blob = bytes((i * 7 + 3) & 0xFF for i in range(300000))
    status, _ = request("PUT", "/api/file?path=%2FE%2Fupload%20test%2Fdata.bin", blob)
    checks[f"a 300 KB upload into a new folder (201: {status})"] = status == 201
    return {"format request": checks}


def blank_disk_checks(path, gigabytes):
    """The disk the kernel formatted (and, in an upload run, wrote files to): GPT, one exFAT partition from sector 2048, the folders, a clean volume."""
    q = Qcow2(path)
    s0 = q.read(0, 512)
    checks = {"protective MBR (GPT)": s0[510:512] == b"\x55\xAA" and s0[446 + 4] == 0xEE}
    try:
        v = exfat.EXFAT(q)
    except ValueError as e:
        return {**checks, f"exFAT volume ({e})": False}
    names = sorted(x.name for x in v.listdir("/") or [])
    in_c = [x.name for x in v.listdir("/C") or []]
    problems, _, _ = v.check()
    checks.update({
        "the partition starts at sector 2048": v.lba == 2048,
        "folders C E F X Y Z, none of OXOS's at the root": names == ["C", "E", "F", "X", "Y", "Z"],
        f"C:\\OXOS is /C/OXOS ({in_c})": "OXOS" in in_c,
        f"volume fills the disk ({v.vol_len * 512 >> 20} MiB of {gigabytes} GiB)": v.vol_len * 512 >= (gigabytes << 30) - (4 << 20),
        f"exFAT volume consistent: checksums, chains, bitmap ({'; '.join(problems[:4]) or 'no problems'})": not problems,
        **fsck_checks(path, v, "fsck.exfat -n finds nothing on the volume"),
    })
    return checks


def udf_checks(mon):
    for _ in range(160):
        if mon.read("KiTestDvdDone"):
            break
        time.sleep(0.25)
    vob, ifo = mkudf.TREE["VIDEO_TS"]["VTS_01_1.VOB"], mkudf.TREE["VIDEO_TS"]["VIDEO_TS.IFO"]
    names = "".join(mkudf.plain(n) + "|" for n in mkudf.TREE)
    print(f"  (names {read_string(mon, 'KiTestUdfDirNames', 64)!r})")
    return {"M8": {
        "UDF mounted on \\Device\\CdRom0 (volume attributes, offset read)": mon.read("KiTestUdfVolumeOk") == 1,
        "UDF: 300 KB file in two long_ad extents": mon.read("KiTestUdfVobLength") == len(vob) and mon.read("KiTestUdfVobSum") == mkxiso.checksum(vob),
        "UDF: short_ad file, case-insensitive path": mon.read("KiTestUdfIfoSum") == mkxiso.checksum(ifo),
        "UDF: data embedded in the File Entry": mon.read("KiTestUdfSmallOk") == 1,
        "UDF: 16-bit OSTA CS0 file name": mon.read("KiTestUdfWideOk") == 1,
        "UDF: root enumeration in on-disc order": mon.read("KiTestUdfDirOk") == 1
            and read_string(mon, "KiTestUdfDirNames", 64) == names,
        "UDF: read-only media and lookup errors": mon.read("KiTestUdfErrorsOk") == 1,
        "UDF: a file opened relative to its folder's handle, four times over": mon.read("KiTestUdfRelativeOk") == 1,
    }}


def serial_checks(path, quick_reboots=0):
    """Debug serial port (spec/oxos_internal/03_debug_serial.md): the boot banner, the start-up steps and the title load reach the SuperIO. quick_reboots:
    how many the run made, each of which leaves the drives as the cold boot set them up (spec/stock/29 §3)."""
    text = open(path, "rb").read().decode("latin1") if os.path.exists(path) else ""
    print(f"  (serial log: {len(text)} bytes, {text.count(chr(10))} lines)")
    checks = {
        "boot banner (cold boot)": "OXOS kernel (" in text and "): cold boot" in text,
        "start-up steps in order": all(f"boot: {s}" in text for s in ("processor", "memory manager", "IDE", "title launcher")) and
            text.index("boot: processor") < text.index("boot: title launcher"),
        "lines end in CR LF": "\r\n" in text and "\n" not in text.replace("\r\n", ""),
        "title load reported": "load \\Device\\CdRom0\\default.xbe: 0" in text,
    }
    if quick_reboots:
        found, kept = text.count("dvd: drive found"), text.count("dvd: drive kept from the cold boot")
        print(f"  (DVD drive: brought up {found} time(s), kept {kept} time(s), over {quick_reboots} quick reboot(s))")
        checks["the DVD drive is brought up at the cold boot only; a quick reboot sends it no command"] = found == 1 and kept == quick_reboots
        probes = text.count("av: AV pack")
        print(f"  (AV pack and video encoder: read {probes} time(s))")
        checks["the AV pack and the video encoder are read at the cold boot only"] = probes == 1
    return checks


def launch_reason_checks(mon):
    reason, ldp = mon.read("titles::LaunchReason"), mon.read("LaunchDataPage")
    page = [int(mon.hmp(f"x/1wx {ldp + off:#x}").split(":")[1].split()[0], 16) for off in (0, 0x400, 0x408)] \
        if ldp else None
    print(f"  (cold-boot launch reason {reason:#x}, LaunchDataPage {ldp:#x} {page})")
    return {
        "no disc + launch reason: dashboard gets LDP {type 1, reason 3, code = reason} (or none if 0)": page == [1, 3, reason] if reason else ldp == 0,
        "the launch page sits below the kernel (spec/stock/05 §5)": ldp == 0 or ldp < 0x80010000,
    }


def large_file_ok(v):
    """E:\\XkLarge.bin as the self-test left it (EXFATLargeFileTest): 0x100000800 bytes, the first 4 KB of its
    pattern below the 4 GB mark, the 2 KB written after it was opened again from there on."""
    e = v.lookup("/E/XkLarge.bin")
    if e is None or e.size != 0x100000800 or e.valid != e.size:
        return False
    clusters = v.clusters(e.first, e.size, e.nofat)

    def read_at(offset, n):
        first, last = offset // v.cs, (offset + n - 1) // v.cs
        data = b"".join(v.disk.read(v.coff(clusters[i]), v.cs) for i in range(first, last + 1))
        return data[offset % v.cs:offset % v.cs + n]
    below = bytes((i * 13 + 5) & 0xFF for i in range(0x1000))
    again = bytes((i * 3 + 1) & 0xFF for i in range(0x800))
    return read_at(0xFFFFF000, 0x1000) == below and read_at(0x100000000, 0x800) == again


def rotated_log_ok(log_part):
    """C:\\OXOS\\log\\selftest*.log, as the FATX self-test suite writes it (spec/oxos_internal/35): 50 numbered lines rotated at 4 KB, 20 a part, so
    selftest_2.log holds lines 0-19, selftest_1.log 20-39 and selftest.log 40-49. log_part(name) reads one part (None when missing)."""
    def line_numbers(name):
        text = (log_part(name) or b"").decode("latin-1")
        return [int(line.split()[2]) for line in text.split("\r\n") if line.startswith("rotation line ")]
    parts = [line_numbers(name) for name in ("selftest_2.log", "selftest_1.log", "selftest.log")]
    if parts != [list(range(0, 20)), list(range(20, 40)), list(range(40, 50))]:
        print(f"  (C:\\OXOS\\log\\selftest*.log, oldest first: {[(len(p), p[:1], p[-1:]) for p in parts]})")
    return parts == [list(range(0, 20)), list(range(20, 40)), list(range(40, 50))] and log_part("selftest_3.log") is None


def source_defect_checks(source, work):
    """test_exfat's source disk, as tests/exfat.py built it (kernel/Makefile): fsck.exfat must find its deliberate defects and nothing else, which also shows
    that the checker sees such defects: E:\\XkStale.stale's chain running on past its length, and the stale checksums of the entry sets in E:\\XkTorn and
    E:\\XkTornKept, each of which it reports as the checksum and then each further entry of the set as unknown. No check when fsck.exfat is not installed."""
    result = exfat.fsck_exfat(source, exfat.EXFAT(Qcow2(source)).lba, work)
    if result is None:
        return {}
    errors = exfat.fsck_errors(result[1])
    stale = [message for path, message in errors if path == "/E/XkStale.stale"]
    expected = len(stale) == 1 and stale[0].startswith("more clusters are allocated")
    found = len(stale)
    for folder in ("/E/XkTorn", "/E/XkTornKept"):
        torn = [message for path, message in errors if path == folder]
        expected = (expected and len(torn) > 1 and torn[0] == "the checksum of a file is wrong"
                    and all(message.startswith("unknown entry type") for message in torn[1:]))
        found += len(torn)
    expected = expected and found == len(errors)
    if not expected:
        print("  (fsck.exfat on the source disk: " + "; ".join(result[1].splitlines()[-8:]) + ")")
    return {"the source disk: fsck.exfat -n finds its deliberate defects (XkStale.stale's chain, the checksums in XkTorn and XkTornKept) and nothing else":
            expected}


def partly_written_ok(v):
    """E:\\XkPartly.partly, which tests/exfat.py built with 100 of its 3 000 bytes written and the self-test renamed: its entry set must still say so (and not
    that all of it was written, which would show a PC the old content of the clusters behind)."""
    entries = [e for e in v.listdir("/E") or [] if e.name == "XkPartlyB.partly"]
    return (len(entries) == 1 and (entries[0].valid, entries[0].size) == (exfat.PARTLY_WRITTEN, 3000)
            and v.read_file("/E/XkPartlyB.partly") == b"u" * exfat.PARTLY_WRITTEN + bytes(3000 - exfat.PARTLY_WRITTEN))


def disk_checks(hdd_copy, source=None):
    """After xemu exits: what the kernel wrote must read back with an independent FATX (or exFAT) reader, and an exFAT volume must be clean for the host's
    fsck.exfat too. source: test_exfat's source disk, whose deliberate defects the checker must find (the self-tests then take them off the disk: the stale
    chain by growing the file, the torn set by deleting it)."""
    q = Qcow2(hdd_copy)
    if is_exfat_disk(q):
        v = exfat.EXFAT(q)
        problems, _, _ = v.check()
        if problems:
            print("  (exFAT checker: " + "; ".join(problems[:6]) + ")")
        listing = v.listdir("/E/XkTest")
        return {
            **(source_defect_checks(source, os.path.dirname(hdd_copy)) if source else {}),
            "E:\\XkTest\\keep.bin readable by the host exFAT reader": v.read_file("/E/XkTest/keep.bin") == b"open xbox kernel fatx test",
            "deleted/renamed entries gone, directory consistent": listing is not None and sorted(x.name for x in listing) == ["keep.bin"],
            "exFAT volume consistent (checksums, chains, bitmap)": not problems,
            "X: folder empty after the format": v.listdir("/X") == [],
            "E:\\XkStale.stale grown past its stale chain reads back": v.read_file("/E/XkStale.stale")
                == bytes((i * 7 + i // 251) & 0xFF for i in range(3 * 16384 + 100)),
            "E:\\XkPre.bin (allocation size 256 KB, 100 bytes written) reads back": v.read_file("/E/XkPre.bin") == b"p" * 100,
            "E:\\XkPartlyB.partly, renamed by the kernel, still has 100 of its 3 000 bytes written": partly_written_ok(v),
            "E:\\XkTornKept\\kept.torn, read by the kernel, has the checksum of its entry set put right":
                v.read_file("/E/XkTornKept/kept.torn") == b"torn entry set test" and not any("XkTornKept" in problem for problem in problems),
            "E:\\XkLarge.bin (over 4 GB) has its size and reads back across the 4 GB mark": large_file_ok(v),
            "C:\\OXOS\\log: a log rotated at its size limit into selftest_2.log, selftest_1.log, selftest.log": rotated_log_ok(lambda name: v.read_file(f"/C/OXOS/log/{name}")),
            **fsck_checks(hdd_copy, v, "fsck.exfat -n finds nothing on the volume the run leaves"),
        }
    e = FATX(q, "E")
    names = sorted(n for n, *_ in e.listdir(e.lookup("XkTest")[2])) if e.lookup("XkTest") else None
    return {
        "E:\\XkTest\\keep.bin readable by an independent FATX reader": e.read_file("XkTest\\keep.bin") == b"open xbox kernel fatx test",
        "deleted/renamed entries gone, directory consistent": names == ["keep.bin"],
        "C:\\OXOS\\log: a log rotated at its size limit into selftest_2.log, selftest_1.log, selftest.log": rotated_log_ok(lambda name: FATX(q,
            "C").read_file(f"OXOS\\log\\{name}")),
    }


# --- Video encoders (make test_encoders)
ENCODERS = {"conexant": (0x8A, 0, 0), "focus": (0xD4, 0x20, 1), "xcalibur": (0xE0, 0x400, 2)}


def xcalibur_expected(mode):
    """The Xcalibur registers a mode set leaves, from spec/stock/20 alone: the row the maps select (§6.1; region not
    Japan), its entries for variant (mode bit 29) << 1 (§2, §6.2). Registers the later steps change (0, 1, 4, 7, 9,
    the indirect port 0x0C-0x0E, 0x58, the flicker filter 0x60-0x66) are left out."""
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools"))
    import gen_av_tables as g
    rows = {g.row_of(b["title"]): b for b in g.section(g.blocks(g.XC_SPEC), "6.2")}
    maps, in_maps = [], False
    for line in open(os.path.join(g.SPEC, g.XC_SPEC), encoding="utf-8"):
        in_maps = (in_maps or line.startswith("### 6.1 ")) and not line.startswith("### 6.2 ")
        m = re.match(r"^\| (0x[0-9A-F]{2}) \| (.*)\|$", line)
        if in_maps and m:
            maps.append([int(c, 16) if c.strip() else 0 for c in m.group(2).split("|")])
    row, hd = mode & 0x7F, (mode >> 30) == 2
    if hd and row == 1 and (mode >> 8) & 0xFF == 7:
        row = 4
    x = maps[row][2] if hd else maps[row][0]
    variant, regs = ((mode >> 29) & 1) << 1, {}
    for w in rows[x]["writes"]:
        if w[0] == "w":
            regs[w[1]] = w[2]
        elif w[1] == "always" or w[1] == f"only when v == {variant}" or w[1] == f"only when (v & 1) == {variant & 1}":
            regs.update(dict(w[2]))
    skip = {0x00, 0x01, 0x04, 0x07, 0x09, 0x0C, 0x0D, 0x0E, 0x58} | set(range(0x60, 0x67))
    return x, {r: v for r, v in regs.items() if r not in skip}


def encoder_checks(mon, name, self_test=False):
    """The video encoder xemu presents (-machine video-encoder=NAME) is found by the bus probe and reported in
    XboxHardwareInfo.Flags as the reference would (spec/stock/17 §1.2); a mode set programs it from its register maps
    (spec/stock/18-20)."""
    address, flag, kind = ENCODERS[name]
    for _ in range(40):
        if mon.read("hardware::video::EncoderAddress") & 0xFF:
            break
        time.sleep(0.25)
    found = mon.read("hardware::video::EncoderAddress") & 0xFF
    flags = mon.read("XboxHardwareInfo")
    print(f"  encoder {name}: found {found:#x}, XboxHardwareInfo.Flags {flags:#x}")
    checks = {
        f"{name}: the probe finds the encoder at {address:#x}": found == address,
        f"{name}: XboxHardwareInfo.Flags encoder bits = {flag:#x}": flags & 0x420 == flag,
    }
    # The dashboard sets an SD mode: Conexant and Focus registers read back as the tables have them; on the Xcalibur every write completes and the values
    # written are the ones spec/stock/20 gives for that mode.
    for _ in range(60):
        if mon.read("hardware::video::EncoderProgrammed"):
            break
        time.sleep(0.25)
    mode, bad = mon.read("hardware::video::EncoderProgrammed"), mon.read("hardware::video::EncoderMismatches")
    print(f"  {name}: mode {mode:#010x} programmed, {bad} registers read back differently or writes failed")
    checks[f"{name}: the dashboard's mode set programs the encoder"] = mode != 0 and bad == 0
    if name == "xcalibur" and mode and not self_test:
        row, want = xcalibur_expected(mode)
        got = {r: mon.read_offset("hardware::video::XcShadow", r * 4) for r in want}
        diff = {f"{r:#04x}": (f"{got[r]:#010x}", f"{v:#010x}") for r, v in want.items() if got[r] != v}
        print(f"  Xcalibur row {row:#04x}: {len(want) - len(diff)} of {len(want)} registers as spec/stock/20 gives them"
              + (f"; differ: {diff}" if diff else ""))
        checks["xcalibur: the registers written are spec/stock/20's for the mode"] = not diff
    if self_test:
        # Self-test build: the misc suite sets every supported mode word on this encoder and checks it.
        for _ in range(240):
            if mon.read("KiTestMiscDone"):
                break
            time.sleep(0.25)
        tried, good = mon.read("KiTestAvModesTried"), mon.read("KiTestAvModesOk")
        want = 15
        print(f"  self-test: {good} of {tried} mode words programmed and checked")
        checks[f"{name}: all {want} supported mode words program the encoder (self-test)"] = tried == want and good == want
        opts = mon.read("KiTestAvOptionsOk")
        print(f"  self-test: encoder options {opts:#x} (0x1f = WSS/CGMS, flicker, captions on/off, caption data, luma)")
        checks[f"{name}: encoder options program the encoder (self-test)"] = opts == 0x1F
        pack = mon.read("KiTestAvPackOk")
        checks[f"{name}: an AV pack pulled and put back switches the outputs off, then on with the mode word's DACs ({pack:#x}, 0xf = all)"] = pack == 0xF
    if name == "xcalibur":
        # xemu models the Xcalibur as byte registers, so a 4-byte block read returns its register 0 as the byte count and the kernel rejects it, as it would a
        # short reply on hardware (spec/stock/20 §1); the block writes themselves complete on the bus.
        last = mon.read("hardware::chipset::SMBusLastBlock")
        print(f"  last block transfer {last:#x}")
        checks["xcalibur: a 4-byte block SMBus transfer completes on the bus"] = (last >> 8) & 0x10 != 0
    return checks


# --- Command line
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bios", required=True)
    ap.add_argument("--mcpx-rom", help="MCPX boot ROM dump; without it xemu starts at the open image's reset code")
    ap.add_argument("--map", required=True)
    ap.add_argument("--xemu", default=shutil.which("xemu") or os.path.expanduser("~/.local/bin/xemu"))
    ap.add_argument("--boot-wait", type=float, default=8.0)
    ap.add_argument("--no-disc", action="store_true")
    ap.add_argument("--udf", action="store_true", help="attach a UDF test disc (tests/mkudf.py) and check UDF")
    ap.add_argument("--fatal", action="store_true", help="boot without a hard disk: check the fatal-error report")
    ap.add_argument("--blank-hdd", type=int, metavar="GB", help="attach a blank disk of GB gigabytes: check that the "
                    "kernel formats it as exFAT (spec/oxos_internal/30), then stops with 13 (no dashboard yet)")
    ap.add_argument("--blank-marker", type=int, metavar="SECONDS",
                    help="--blank-hdd: with the blank-disk marker a " "partition delete leaves, asking for SECONDS of countdown")
    ap.add_argument("--countdown", type=int, default=5,
                    help="--blank-hdd: the countdown expected without a marker " "(5 in development builds, 30 in release builds)")
    ap.add_argument("--upload", type=int, metavar="PORT", help="--blank-hdd (exFAT) or --hdd (FATX): xemu's NAT network with host port PORT "
                    "forwarded to the console's 80, and X held on a virtual pad during the boot; check the File "
                    "Manager (spec/oxos_internal/31, 32): its page, a listing, an upload read back, and launching "
                    "--upload-xbe")
    ap.add_argument("--upload-xbe", help="--upload: the XBE to upload and launch")
    ap.add_argument("--x-at-error", action="store_true", help="--blank-hdd: press X on a virtual pad once "
                    "error 13 is on screen, and check that the File Manager starts (spec/oxos_internal/32 §1)")
    ap.add_argument("--foreign", action="store_true", help="--blank-hdd: a PC disk instead (MBR, one NTFS partition)")
    ap.add_argument("--junk", action="store_true", help="--blank-hdd --upload: junk in sector 0 (neither blank nor foreign: taken for FATX); check the "
                    "File Manager's Format Disk instead (spec/oxos_internal/31 §3)")
    ap.add_argument("--dash", action="store_true", help="check the dashboard phase instead of the self-tests")
    ap.add_argument("--title", help="the kernel test title's XBE (tests/kernel_test_title), placed on the disc as default.xbe")
    ap.add_argument("--title-map")
    ap.add_argument("--relaunch", action="store_true", help="check the title's quick-reboot relaunch instead")
    ap.add_argument("--kept-cache-format", action="store_true",
                    help="a second boot of test_exfat's kept disk: X:'s format from the first boot, as the title reads it after a cold boot")
    ap.add_argument("--extensions", metavar="DIR", help="with --relaunch: the test extensions built in DIR "
                    "(tests/extensions) and an oxos_extensions.ini on the test disk (spec/oxos_internal/34 §9.3)")
    ap.add_argument("--other-build", action="store_true", help="with --relaunch: the disc's media\\second.xbe is another build of the test title (its "
                    "XBE timestamp changed); with --extensions the trainer menu comes again at the relaunch")
    ap.add_argument("--redirect", action="store_true", help="--relaunch through C:\\OXOS\\oxos_settings.ini [launch_redirect]: "
                    "the relaunch must start the disc's redirected\\second.xbe (spec/oxos_internal/33 §6)")
    ap.add_argument("--hdd", help="qcow2 HDD image; a temporary copy is attached (the original is never written)")
    ap.add_argument("--kfd", metavar="IMAGE", help="Kernel From Disk (spec/oxos_internal/54): --bios is the OXOS in flash, IMAGE another OXOS image put "
                    "on --hdd and turned on in oxos_settings.ini; --map is IMAGE's")
    ap.add_argument("--loader", metavar="XBE", help="the OXOS Loader (spec/oxos_internal/55, its OXOS image built in) as C:\\xboxdash.xbe of --hdd under "
                    "--bios, a BIOS that starts unsigned XBEs (with --mcpx-rom); --loader-dash XODK Dash; with --kfd its kernel boots that image in turn. "
                    "--map is the last kernel's")
    ap.add_argument("--loader-dash", metavar="XBE")
    ap.add_argument("--loader-boot-manager", metavar="XBE", help="--loader: the OXOS Boot Manager put on C: too")
    ap.add_argument("--keep-hdd", metavar="PATH", help="keep the disk copy after the run (as PATH), to inspect it")
    ap.add_argument("--serial", action="store_true", help="attach xemu's SuperIO and check the debug serial log")
    ap.add_argument("--iso-launch", metavar="LAUNCHER_XBE", help="boot an ISO launcher (XODK's isonator_launcher.xbe) with an image of --title on an exFAT disk")
    ap.add_argument("--iso-kind", choices=ISO_KINDS, default="plain", help="the image's form (--iso-launch)")
    ap.add_argument("--xbl", action="store_true",
                    help="--dash: move C:\\xboxdash.xbe to C:\\Dashboard\\default.xbe on " "the disk copy and check that the kernel starts it from there")
    ap.add_argument("--dash-order", metavar="PATH,PATH",
                    help="--dash: write C:\\OXOS\\oxos_settings.ini with these dashboards as [dashboard] dashboard_1, dashboard_2, ... on the disk copy")
    ap.add_argument("--evox", action="store_true",
                    help="--dash: put C:\\evoxdash.xbe on the disk copy and check that " "the kernel starts it instead of C:\\xboxdash.xbe")
    ap.add_argument("--allow-broken", action="store_true",
                    help="--evox-cut with --dash-order: [compatibility] allow_broken_xbe = yes in the settings file: the cut file is loaded and started")
    ap.add_argument("--evox-cut", action="store_true",
                    help="--dash --evox: C:\\evoxdash.xbe ends in the middle of a section's data (an upload that was interrupted): the kernel must refuse "
                         "it and start the next dashboard listed")
    ap.add_argument("--encoder", choices=sorted(ENCODERS),
                    help="present this video encoder (xemu -machine " "video-encoder=...) and check that the kernel finds and reports it")
    ap.add_argument("--memory", type=int, choices=(64, 128), default=64, help="the console's RAM in MB; --relaunch "
                    "also checks that the kernel still manages all of it after the quick reboots (spec/stock/09 §10)")
    a = ap.parse_args()

    work = tempfile.mkdtemp(prefix="xk-boot-")
    sock = os.path.join(work, "qmp.sock")
    cfg = os.path.join(work, "xemu.toml")
    hdd_copy = os.path.join(work, "hdd.qcow2")
    dvd = os.path.join(work, "test.iso")
    if a.iso_launch:
        iso_launch_setup(a, work, dvd, hdd_copy)
    elif not a.no_disc:
        if a.udf:
            mkudf.build(dvd)
        else:
            mkxiso.build(dvd, open(a.title, "rb").read() if a.title else None, a.relaunch, a.redirect, a.other_build)
    if a.blank_hdd:
        subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", hdd_copy, f"{a.blank_hdd}G"], check=True)
        if a.blank_marker is not None or a.foreign or a.junk:
            q = Qcow2(hdd_copy)
            if a.junk:  # no partition table, no file system's signature: what a used or refurbished disk can hold
                q.write(0, bytes((i * 37 + 11) & 0xFF or 1 for i in range(512)))
            elif a.blank_marker is not None:  # sector 1023 (kernel/src/storage/disk_format.h)
                q.write(1023 * 512, b"OXOS BLANK DISK\0" + struct.pack("<I", a.blank_marker))
            else:  # an MBR with one NTFS partition at sector 2048
                mbr = bytearray(512)
                mbr[446 + 4] = 0x07
                struct.pack_into("<II", mbr, 446 + 8, 2048, 0x100000)
                mbr[510:512] = b"\x55\xAA"
                q.write(0, bytes(mbr))
                q.write(2048 * 512, b"\xEB\x52\x90NTFS    " + bytes(501))
            q.save(hdd_copy + ".new")
            os.replace(hdd_copy + ".new", hdd_copy)
    if a.hdd and not a.iso_launch:
        shutil.copyfile(a.hdd, hdd_copy)
        if a.title and a.title_map and not a.dash:
            write_title_patches(hdd_copy, a.title, a.title_map)
        if a.redirect:
            write_launch_redirect(hdd_copy)
        if a.extensions:
            write_extensions(hdd_copy, a.extensions, a.title_map, a.other_build)
        if a.xbl:  # C:\xboxdash.xbe moved to C:\Dashboard\default.xbe, the XBL Dashboard's loader (spec/oxos_internal/19)
            q = Qcow2(hdd_copy)
            dash = FATX(q, "C").read_file("xboxdash.xbe")
            c = FATXWriter(q, "C")
            c.mkdir("Dashboard")
            c.write_file("Dashboard\\default.xbe", dash)
            c.delete_entry("xboxdash.xbe")
            q.save(hdd_copy + ".new")
            os.replace(hdd_copy + ".new", hdd_copy)
        if a.evox:  # an EvoX-style install: C:\evoxdash.xbe (here a copy of C:\xboxdash.xbe)
            q = Qcow2(hdd_copy)
            evox_dash = FATX(q, "C").read_file("xboxdash.xbe")
            FATXWriter(q, "C").write_file("evoxdash.xbe", cut_in_a_section(evox_dash) if a.evox_cut else evox_dash)
            q.save(hdd_copy + ".new")
            os.replace(hdd_copy + ".new", hdd_copy)
        if a.dash_order and not (a.kfd or a.loader):  # C:\OXOS\oxos_settings.ini's [dashboard]: dashboard_1, dashboard_2, ... (spec/oxos_internal/19)
            q = Qcow2(hdd_copy)
            w = FATXWriter(q, "C")
            lines = "".join(f"dashboard_{i} = {p}\r\n" for i, p in enumerate(a.dash_order.split(","), 1))
            w.makedirs("OXOS")
            compatibility = "[compatibility]\r\nallow_broken_xbe = yes\r\n" if a.allow_broken else ""
            write_settings(w, "; boot_test.py --dash-order\r\n[dashboard]\r\n" + lines + compatibility)
            q.save(hdd_copy + ".new")
            os.replace(hdd_copy + ".new", hdd_copy)
        if a.kfd or a.loader:  # the image (and the loader, XODK Dash) on C:, and [kernel_from_disk] naming the image
            q = Qcow2(hdd_copy)
            w = FATXWriter(q, "C")
            w.makedirs("OXOS\\bios")
            if a.kfd:
                w.write_file(HANDOVER_IMAGE[3:], open(a.kfd, "rb").read())
            if a.loader:
                w.delete_entry("xboxdash.xbe")
                w.write_file("xboxdash.xbe", open(a.loader, "rb").read())
                w.makedirs("OXOS\\apps")
                w.write_file("OXOS\\apps\\xodk_dash.xbe", open(a.loader_dash, "rb").read())
                if a.loader_boot_manager:
                    w.write_file("OXOS\\apps\\oxos_boot_manager.xbe", open(a.loader_boot_manager, "rb").read())
            settings = ("; boot_test.py\r\n[kernel_from_disk]\r\nkernel_from_disk_enabled = " + ("yes" if a.kfd else "no")
                        + f"\r\nkernel_from_disk_file = {HANDOVER_IMAGE}\r\n")
            if a.dash_order:
                settings += "[dashboard]\r\n" + "".join(f"dashboard_{i} = {p}\r\n" for i, p in enumerate(a.dash_order.split(","), 1))
            write_settings(w, settings)
            q.save(hdd_copy + ".new")
            os.replace(hdd_copy + ".new", hdd_copy)
    open(cfg, "w").write(
        f"[general]\nshow_welcome = false\nskip_boot_anim = false\n\n{XEMU_UNATTENDED_DISPLAY}[sys]\nmem_limit = '{a.memory}'\n\n[sys.files]\n"
        f"bootrom_path = '{os.path.abspath(a.mcpx_rom) if a.mcpx_rom else ''}'\n"
        f"flashrom_path = '{os.path.abspath(a.bios)}'\n"
        f"eeprom_path = '{os.path.join(work, 'eeprom.bin')}'\n"
        + (f"hdd_path = '{hdd_copy}'\n" if a.hdd or a.blank_hdd else "")
        + ("" if a.no_disc else f"dvd_path = '{dvd}'\n")
        + (f"\n[net]\nenable = true\nbackend = 'nat'\n[net.nat]\n"
           f"forward_ports = [{{host = {a.upload}, guest = 80, protocol = 'tcp'}}]\n" if a.upload else "")
        + (XEMU_PORT1_BINDING if a.upload or a.x_at_error or a.extensions else XEMU_NO_PAD_BINDING))
    log = open(os.path.join(work, "xemu.log"), "w")
    serial_log = os.path.join(work, "serial.log")
    serial_args = ["-device", "lpc47m157", "-serial", f"file:{serial_log}"] if a.serial else []
    if a.encoder:
        serial_args += ["-machine", f"video-encoder={a.encoder}"]
    pad = None
    if a.upload or a.x_at_error or a.extensions:  # the pad exists before xemu starts, so xemu binds it to a controller port
        pad = VirtualPad()
    if a.upload:  # X held from power-on
        pad.set("X", 1)
    proc = subprocess.Popen([a.xemu, "-config_path", cfg, "-qmp", f"unix:{sock},server,nowait"] + serial_args, stdout=log, stderr=subprocess.STDOUT,
                            env=xemu_env())
    ok = False
    try:
        for _ in range(100):
            if os.path.exists(sock):
                break
            time.sleep(0.1)
        time.sleep(a.boot_wait)
        mon = Monitor(sock, map_symbols(a.map))
        if a.encoder:
            results = {"encoder": encoder_checks(mon, a.encoder, any(k.startswith("?KiTestAvModesOk@") or k == "KiTestAvModesOk" for k in mon.syms))}
        elif a.udf:
            results = udf_checks(mon)
        elif a.fatal:
            results, fatal_code = fatal_checks(mon)
        elif a.upload and a.junk:
            results = format_request_checks(mon, a.upload)
        elif a.upload:
            results = upload_checks(mon, a.upload, a.upload_xbe, "exFAT" if a.blank_hdd else "FATX")
        elif a.blank_hdd:
            results = blank_disk_fatal_checks(mon, 2 if a.foreign else 1, a.blank_marker if a.blank_marker is not None else a.countdown,
                                              pad if a.x_at_error else None)
        elif a.kfd or a.loader:
            results = {("loader + kernel from disk" if a.kfd else "loader") if a.loader else "kernel from disk": handover_checks(mon, bool(a.loader),
                                                                                                                                  bool(a.kfd),
                                                                                                                                  bool(a.loader_boot_manager),
                                                                                                                                  a.dash_order or "")}
        elif a.dash:
            results = dash_checks(mon, a.evox, a.xbl, a.dash_order or "", a.evox_cut, a.allow_broken)
        elif a.kept_cache_format:
            results = {"exFAT cache partitions": kept_cache_format_checks(mon, a.title_map)}
        elif a.relaunch:
            results = {"M5d-2": title_checks(mon, a.title_map, True, extensions=bool(a.extensions), pad=pad if a.extensions else None,
                                             other_build=a.other_build),
                       "RAM": ram_checks(mon, a.memory)}
            if a.extensions:
                # with the trainer menu's launches: at the cold boot, and at the relaunch when it is another build
                results["extensions"] = extension_checks(mon, 5 if a.other_build else 4, hdd_copy, a.other_build)
        elif a.iso_launch:
            results = {f"disc image ({a.iso_kind})": iso_checks(mon, a)}
        else:
            results = run_checks(mon, a.hdd, a.title_map)
        if a.serial:
            results["serial"] = serial_checks(serial_log, mon.read("KiQuickRebootCount") if a.relaunch else 0)
            if a.extensions:  # the SDK's examples write what their sources show, on the serial port too
                text = open(serial_log, "rb").read().decode("latin1") if os.path.exists(serial_log) else ""
                results["serial"]["the examples' lines on the serial port: example_kernel_hook's start, example_title_event's title"] = (
                    any(line.startswith("[example_kernel_hook] Starting extension ") for line in text.splitlines())
                    and any(line.startswith('[example_title_event] "OXOS kernel test title" is starting') for line in text.splitlines()))
        ok = True
        for group, checks in results.items():
            for name, passed in checks.items():
                print(f"  [{'PASS' if passed else 'FAIL'}] {group}: {name}")
                ok &= passed
    finally:
        if pad:
            pad.close()
        proc.terminate()
        try:
            proc.wait(5)
        except subprocess.TimeoutExpired:
            proc.kill()
        log.close()
    if a.fatal:  # xemu writes the EEPROM image back to its file
        e = open(os.path.join(work, "eeprom.bin"), "rb").read() if os.path.exists(os.path.join(work, "eeprom.bin")) else b""
        history = struct.unpack_from("<H", e, 0xFC)[0] if len(e) >= 256 else 0
        passed = fatal_code > 4 and bool(history & (1 << (fatal_code - 5)))
        print(f"  [{'PASS' if passed else 'FAIL'}] M5f: EEPROM error history bit {fatal_code - 5} (word {history:#06x})")
        ok &= passed
    if (a.kfd or a.loader) and os.path.exists(hdd_copy):  # xemu has written the disk back
        for name, passed in boot_record_checks(hdd_copy, bool(a.loader), bool(a.kfd), HANDOVER_IMAGE).items():
            print(f"  [{'PASS' if passed else 'FAIL'}] boot record: {name}")
            ok &= passed
    if ok and a.hdd and not a.dash and not a.relaunch and not a.udf and not a.encoder and not a.iso_launch \
            and not a.upload and not a.kfd and not a.loader:  # the self-test's files; an upload run has none
        source = None if a.kept_cache_format else a.hdd  # the second boot starts from the disk the first one left
        for name, passed in {**disk_checks(hdd_copy, source), **lba48_disk_checks(Qcow2(hdd_copy), Qcow2(a.hdd))}.items():
            print(f"  [{'PASS' if passed else 'FAIL'}] disk: {name}")
            ok &= passed
    if a.blank_hdd:  # xemu has written the disk back
        extra = {}
        if a.upload:  # the upload, read back from the disk
            try:
                v = exfat.EXFAT(Qcow2(hdd_copy))
                got = v.read_file("/E/upload test/data.bin")
                extra["the upload on the disk, byte for byte"] = got == bytes((i * 7 + 3) & 0xFF for i in range(300000))
            except Exception as e:
                extra[f"the upload on the disk ({e})"] = False
        for name, passed in {**blank_disk_checks(hdd_copy, a.blank_hdd), **extra}.items():
            print(f"  [{'PASS' if passed else 'FAIL'}] blank disk: {name}")
            ok &= passed
    if os.path.exists(hdd_copy) and a.keep_hdd:
        shutil.move(hdd_copy, a.keep_hdd)
    elif os.path.exists(hdd_copy):
        os.remove(hdd_copy)  # 1 GB; logs are kept on failure, the disk copy is not
    print("RESULT:", "PASS" if ok else f"FAIL (logs in {work})")
    if ok:
        shutil.rmtree(work, ignore_errors=True)
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
