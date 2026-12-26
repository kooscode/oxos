#!/usr/bin/env python3
"""The disk check from a power-on (spec/oxos_internal/61): an exFAT disk as a power cut during a write leaves it (its dirty flag set, a cluster marked
used that nothing owns) with the disk check's app on C:, booted in xemu with a serial-log kernel and a virtual controller.

Six rounds, each on a fresh copy of a disk:
  A        the kernel starts the app before the dashboard; A at its notice that a check is required; the check mends the disk; A again; the dashboard
           starts. The disk then has no lost cluster, and nothing else wrong.
  B, then  B at the notice does nothing: a required check cannot be declined. With no further press the check starts by itself, mends the disk, and
  nothing  the app ends by itself: a console with no controller gets through its power-on.
  reason   the same, on a console whose EEPROM holds no language (a first-boot reason, as a clock lost with the power is): the check still comes
           first, and the dashboard after it.
  cut      a disk that also holds a file whose chain ends after its first cluster: the app names it and asks; A has it cut at the break, and the disk
           is whole afterwards, the file one cluster long.
  leave    the same disk; B at the question leaves the file as it is: nothing is freed, the file keeps its length, and the disk's flag is cleared all
           the same: the check was made, and the next power-on does not ask again.
  skip     the first disk with [compatibility] skip_disk_check = yes in C:\OXOS\oxos_settings.ini: the app does not start, the dashboard does, and the
           disk is left as it was (the lost cluster and the flag).
The app says what it does on the debug log (the serial port of a SERIAL=1 kernel), which is what the test follows.

usage: disk_check_test.py --bios SERIAL_BIOS --app oxos_disk_check.xbe [--hdd FATX_DISK.qcow2] [--keep DIR] [--xemu PATH]
"""
import argparse, os, shutil, signal, struct, subprocess, sys, tempfile, time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(ROOT, "tests"))
from qcow2 import Qcow2, RawImage  # noqa: E402
import exfat  # noqa: E402
from controller_test import xemu_env  # noqa: E402
from power_cut_test import copy_disk, to_raw, is_marked_dirty  # noqa: E402
from virtual_gamepad import XEMU_PORT1_BINDING, VirtualPad  # noqa: E402

WAIT = 120  # seconds each step of a round may take (a boot to the app's notice takes about 15; the app goes on by itself after 10)
STARTED = b"disk check: the exFAT disk was in use when the power went; app 0"  # the kernel's line as it loads the app
REQUIRED, CHECKING, DECLINED = b"disk check app: required", b"disk check app: checking", b"disk check app: declined"
REPAIRED = b"disk check app: disk repaired"
DAMAGED, TRUNCATING, LEAVING, LEFT = (b"disk check app: 1 damaged files", b"disk check app: truncating \\E\\oxos_broken.frag",
                                      b"disk check app: leaving \\E\\oxos_broken.frag", b"disk check app: not repaired")
ENDED = b"disk check app: ended"
SKIPPED = b"; disk check skipped"  # the end of the kernel settings module's line for skip_disk_check = yes
DASHBOARD = b"xboxdash.xbe: 0"  # the kernel's line as the dashboard loads (\Device\Harddisk0\Partition2\xboxdash.xbe)
CLUSTER = 16 << 10  # the test disk's cluster size
BROKEN = "/E/oxos_broken.frag"  # the file whose chain the test breaks (.frag: tests/exfat.py gives it a FAT chain over every other cluster)


def make_disk(args, work, broken=False, settings=None):
    """An exFAT disk laid out as OXOS formats one, with xemu's dashboard and the app on C:, then: a free cluster marked used in the allocation bitmap and
    the volume's dirty flag set, as a power cut between a file's bitmap write and its entry leaves them. With broken, a file of three clusters on E:
    as well, whose chain is then ended after its first. settings: the text of C:\OXOS\oxos_settings.ini (default none). Returns the raw image and the
    cluster marked."""
    name = "broken" if broken else "settings" if settings else "exfat"
    image = os.path.join(work, name + ".qcow2")
    files = [("/C/OXOS/apps/oxos_disk_check.xbe", args.app)]
    if settings:
        path = os.path.join(work, "oxos_settings.ini")
        with open(path, "w", newline="") as f:
            f.write(settings)
        files.append(("/C/OXOS/oxos_settings.ini", path))
    if broken:
        data = os.path.join(work, "broken.bin")
        with open(data, "wb") as f:
            f.write(bytes(range(256)) * (3 * CLUSTER // 256))
        files.append((BROKEN, data))
    exfat.from_fatx(args.hdd, image, Qcow2(args.hdd).size, CLUSTER, files)
    raw = os.path.join(work, name + ".raw")
    to_raw(image, raw)
    volume = exfat.EXFAT(RawImage(raw))
    problems, _files, _free = volume.check()
    if problems or is_marked_dirty(raw):
        sys.exit(f"  [FAIL] the disk is not whole before the test: {problems}\nRESULT: FAIL")
    lost = next(c for c in range(2, volume.count + 2) if not volume.bitmap[(c - 2) // 8] >> ((c - 2) % 8) & 1)
    with open(raw, "r+b") as f:
        at = volume.coff(volume.bitmap_cl[0]) + (lost - 2) // 8
        f.seek(at)
        byte = f.read(1)[0]
        f.seek(at)
        f.write(bytes([byte | 1 << ((lost - 2) % 8)]))
        f.seek(volume.lba * 512 + 106)
        flags = f.read(1)[0]
        f.seek(volume.lba * 512 + 106)
        f.write(bytes([flags | 2]))
        if broken:
            entry = volume.lookup(BROKEN)
            assert not entry.nofat and entry.size == 3 * CLUSTER, "the broken file is not a chained file of three clusters"
            f.seek(volume.lba * 512 + volume.fat_off * volume.sector + 4 * entry.first)
            f.write(b"\xff\xff\xff\xff")
    return raw, lost


def file_size(disk, path):
    """The length the file's entry gives."""
    return exfat.EXFAT(RawImage(disk)).lookup(path).size


def lost_clusters(disk):
    """The clusters the disk marks used that nothing owns, and what else its checker finds wrong."""
    volume = exfat.EXFAT(RawImage(disk))
    problems, _files, _free = volume.check()
    return volume.unowned, [p for p in problems if not p.startswith("bitmap:")]


def eeprom_without_language(work):
    """A copy of the rounds' EEPROM (xemu made it at the first round) with no language in its user settings (0x90), the section's sum made right again
    (spec stock/12): the kernel then has a first-boot reason, as a console whose clock was lost with the power has. Returns its path."""
    data = bytearray(open(os.path.join(work, "eeprom.bin"), "rb").read())
    struct.pack_into("<I", data, 0x90, 0)
    struct.pack_into("<I", data, 0x60, 0)
    total = 0
    for i in range(0x60, 0xC0, 4):
        total += struct.unpack_from("<I", data, i)[0]
        total = (total & 0xFFFFFFFF) + (total >> 32)
    struct.pack_into("<I", data, 0x60, ~total & 0xFFFFFFFF)
    path = os.path.join(work, "eeprom_no_language.bin")
    with open(path, "wb") as f:
        f.write(data)
    return path


def run_round(args, work, base, steps, eeprom=None):
    """Boots a copy of base and follows steps: each a line of the serial log to wait for and the button to press once it is there (None for none). Stops
    xemu once the last has come and the kernel has gone on. Returns the disk and the serial log's lines seen, or the step that did not come. eeprom: the
    EEPROM to boot with (default the rounds' own, which xemu makes at the first)."""
    disk, serial, config = (os.path.join(work, n) for n in ("disk.raw", "serial.log", "xemu.toml"))
    copy_disk(base, disk)
    if os.path.exists(serial):
        os.remove(serial)
    with open(config, "w") as f:
        f.write(f"[general]\nshow_welcome = false\nskip_boot_anim = true\n\n[sys]\nmem_limit = '64'\n\n[sys.files]\nbootrom_path = ''\n"
                f"flashrom_path = '{os.path.abspath(args.bios)}'\neeprom_path = '{eeprom or os.path.join(work, 'eeprom.bin')}'\nhdd_path = '{disk}'\n"
                + XEMU_PORT1_BINDING)
    pad = VirtualPad()  # before xemu starts, so xemu binds it to controller port 1

    def log():
        return open(serial, "rb").read() if os.path.exists(serial) else b""

    def wait_for(text, xemu):
        deadline = time.monotonic() + WAIT
        while time.monotonic() < deadline and xemu.poll() is None:
            if text in log():
                return True
            time.sleep(0.2)
        return False

    def press(name):
        time.sleep(1.0)  # the screen is up and reads the controller
        pad.set(name, 1)
        time.sleep(0.3)
        pad.set(name, 0)

    missing = None
    with open(os.path.join(work, "xemu.log"), "w") as out:
        xemu = subprocess.Popen([args.xemu, "-config_path", config, "-device", "lpc47m157", "-serial", f"file:{serial}"], stdout=out,
                                stderr=subprocess.STDOUT, env=xemu_env())
        try:
            for step, button in steps:
                if not wait_for(step, xemu):
                    missing = step.decode()
                    break
                if button:
                    press(button)
            if not missing:
                time.sleep(8)  # the quick reboot, and the dashboard's start
        finally:
            if xemu.poll() is None:
                os.kill(xemu.pid, signal.SIGKILL)
            xemu.wait(timeout=30)
            pad.close()  # the next round's xemu must not find this round's controller still there
    return disk, log(), missing


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--bios", required=True, help="a SERIAL=1 kernel's image")
    ap.add_argument("--app", required=True, help="oxos_disk_check.xbe (build/apps/oxos_disk_check/xbox/default.xbe)")
    ap.add_argument("--hdd", default=os.path.join(ROOT, "build", "test_disk", "xemu_dashboard_dvd.qcow2"), help="xemu's FATX dashboard disk")
    ap.add_argument("--keep", help="keep the disks and logs in this folder")
    ap.add_argument("--xemu", default=shutil.which("xemu") or "xemu")
    args = ap.parse_args()
    work = args.keep or tempfile.mkdtemp(prefix="xk-diskcheck-")
    os.makedirs(work, exist_ok=True)
    results = {}

    def report(name, ok, detail=""):
        results[name] = ok
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}" + (f" ({detail})" if detail and not ok else ""), flush=True)

    base, lost = make_disk(args, work)
    before, _ = lost_clusters(base)
    report("the test's disk: one cluster marked used that nothing owns, and the dirty flag set", before == [lost] and is_marked_dirty(base), f"{before}")

    disk, log, missing = run_round(args, work, base, [(STARTED, None), (REQUIRED, "A"), (CHECKING, None), (REPAIRED, "A"), (ENDED, None)])
    report("power-on with the flag set: the kernel starts the disk check app before the dashboard, and the app says a check is required",
           missing not in (STARTED.decode(), REQUIRED.decode()), f"not seen: {missing}")
    report("A: the app checks, says the disk is repaired, and after A ends with its quick reboot", missing is None, f"not seen: {missing}")
    after, other = lost_clusters(disk)
    report("the disk afterwards: no lost cluster, nothing else wrong", after == [] and not other, f"lost {after}, {other}")
    report("the kernel starts the app once: the quick reboot goes on to the dashboard", log.count(STARTED) == 1 and log.count(REQUIRED) == 1,
           f"{log.count(STARTED)} starts, {log.count(REQUIRED)} notices")

    disk, log, missing = run_round(args, work, base, [(STARTED, None), (REQUIRED, "B"), (CHECKING, None), (REPAIRED, None), (ENDED, None)])
    report("B does not decline a required check, and with no further press the app checks and ends by itself", missing is None and DECLINED not in log,
           f"not seen: {missing}; declined: {DECLINED in log}")
    after, other = lost_clusters(disk)
    report("the disk afterwards: no lost cluster, nothing else wrong, the flag clear", after == [] and not other and not is_marked_dirty(disk),
           f"lost {after}, {other}, dirty {is_marked_dirty(disk)}")

    # A first-boot reason (no language in the EEPROM): the check still comes first, then the dashboard.
    disk, log, missing = run_round(args, work, base, [(STARTED, None), (REQUIRED, "A"), (CHECKING, None), (REPAIRED, "A"), (ENDED, None)],
                                   eeprom_without_language(work))
    report("a first-boot reason (no language): the kernel still starts the app first, the app checks and mends the disk", missing is None,
           f"not seen: {missing}")
    after, other = lost_clusters(disk)
    report("the disk afterwards: no lost cluster, nothing else wrong, the flag clear; the dashboard started after the app",
           after == [] and not other and not is_marked_dirty(disk) and DASHBOARD in log[log.rfind(ENDED):],
           f"lost {after}, {other}, dirty {is_marked_dirty(disk)}, dashboard {DASHBOARD in log[log.rfind(ENDED):]}")

    # A file whose chain is broken: cut on A, left on B.
    base, lost = make_disk(args, work, broken=True)
    before, other = lost_clusters(base)
    report("the second disk: a file of three clusters whose chain ends after one", bool(other) and file_size(base, BROKEN) == 3 * CLUSTER, f"{other}")
    disk, log, missing = run_round(args, work, base, [(STARTED, None), (REQUIRED, "A"), (DAMAGED, "A"), (TRUNCATING, None), (REPAIRED, "A"),
                                                      (ENDED, None)])
    report("the app names the damaged file and asks; A has it cut, and the disk is reported repaired", missing is None, f"not seen: {missing}")
    after, other = lost_clusters(disk)
    report("the disk afterwards: the file one cluster long, nothing lost, nothing else wrong, the flag clear",
           file_size(disk, BROKEN) == CLUSTER and after == [] and not other and not is_marked_dirty(disk),
           f"length {file_size(disk, BROKEN)}, lost {after}, {other}, dirty {is_marked_dirty(disk)}")
    disk, log, missing = run_round(args, work, base, [(STARTED, None), (REQUIRED, "A"), (DAMAGED, "B"), (LEAVING, None), (LEFT, "A"), (ENDED, None)])
    report("B at the question leaves the file as it is, and the app says so", missing is None and TRUNCATING not in log, f"not seen: {missing}")
    after, other = lost_clusters(disk)
    report("the disk afterwards: the file as it was, nothing freed, and the flag clear: the next power-on does not ask again",
           file_size(disk, BROKEN) == 3 * CLUSTER and lost in after and bool(other) and not is_marked_dirty(disk),
           f"length {file_size(disk, BROKEN)}, lost {after}, {other}, dirty {is_marked_dirty(disk)}")

    # skip_disk_check = yes: no app, the dashboard, the disk as it was.
    base, lost = make_disk(args, work, settings="[compatibility]\r\nskip_disk_check = yes\r\n")
    disk, log, missing = run_round(args, work, base, [(DASHBOARD, None)])
    report("skip_disk_check = yes: the kernel reads it, does not start the app, and starts the dashboard",
           missing is None and SKIPPED in log and STARTED not in log and REQUIRED not in log,
           f"not seen: {missing}; setting read: {SKIPPED in log}; app started: {STARTED in log}")
    after, other = lost_clusters(disk)
    report("the disk afterwards: as it was, the lost cluster still there and the flag still set", after == [lost] and is_marked_dirty(disk),
           f"lost {after}, {other}, dirty {is_marked_dirty(disk)}")

    ok = all(results.values())
    print(f"RESULT: {'PASS' if ok else 'FAIL'} ({sum(results.values())}/{len(results)} checks; logs in {work})")
    if ok and not args.keep:
        shutil.rmtree(work, ignore_errors=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
