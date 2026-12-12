#!/usr/bin/env python3
"""Format from a running title (spec/oxos_internal/30 §3): boots a serial-log kernel in xemu on its FATX dashboard disk with the test extension format_now
(tests/extensions/format_now.cpp), which calls the kernel's oxos_disk_format while the dashboard runs, and checks the serial log and the disk each run leaves:
  1. the format: the call returns success and the disk holds a GPT with one exFAT volume, its folders, no problem a checker finds (tests/exfat.py, and the
     host's fsck.exfat when it is installed);
  2. the same with the kernel modules' cache file deleted first: the kernel cannot load its formatter (spec/oxos_internal/43 §3), the call fails, and the disk
     is the FATX disk it was.

usage: format_from_title_test.py --bios SERIAL_BIOS --format-now format_now.xos [--xemu PATH]
"""
import argparse, os, shutil, subprocess, sys, tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(ROOT, "tests"))
from qcow2 import Qcow2  # noqa: E402
from fatx import FATX  # noqa: E402
from exfat import EXFAT, SECTOR  # noqa: E402

SCREENSHOT = os.path.join(ROOT, "tools", "xemu_screenshot.py")
failures = 0


def check(ok, what, detail=""):
    global failures
    print(f"  [{'PASS' if ok else 'FAIL'}] {what}" + (f" ({detail})" if detail and not ok else ""), flush=True)
    failures += not ok


def write(work, name, text):
    path = os.path.join(work, name)
    with open(path, "w", newline="\r\n") as f:
        f.write(text)
    return path


def boot(args, work, name, files, steps):
    """Boots once from xemu's dashboard disk and keeps the disk as name.qcow2: the serial log's lines and the disk's path."""
    serial = os.path.join(work, f"{name}.serial")
    disk = os.path.join(work, f"{name}.qcow2")
    command = [sys.executable, "-I", SCREENSHOT, args.bios, os.path.join(work, name), "--serial", serial, "--steps", steps, "--save-hdd", disk]
    for local, on_disk in files:
        command += ["--put", f"{local}={on_disk}"]
    if args.xemu:
        command += ["--xemu", args.xemu]
    subprocess.run(command, check=True, stdout=subprocess.DEVNULL, timeout=600)
    text = open(serial, "rb").read().decode("latin-1") if os.path.exists(serial) else ""
    return [line.strip() for line in text.splitlines()], disk


def returned(lines):
    """The status format_now logged for its oxos_disk_format call, or None."""
    for line in lines:
        if "format_now: oxos_disk_format returned" in line:
            return int(line.split("returned")[1].split()[0], 16)
    return None


def fsck_exfat(disk, volume_lba, work):
    """The host's fsck.exfat -n on the volume inside a qcow2 disk: (exit code, output), or None when fsck.exfat or qemu-img is missing."""
    fsck = shutil.which("fsck.exfat") or ("/usr/sbin/fsck.exfat" if os.path.exists("/usr/sbin/fsck.exfat") else None)
    if not fsck or not shutil.which("qemu-img"):
        return None
    raw, volume = os.path.join(work, "disk.raw"), os.path.join(work, "volume.raw")
    subprocess.run(["qemu-img", "convert", "-O", "raw", disk, raw], check=True, timeout=600)
    subprocess.run(["dd", f"if={raw}", f"of={volume}", "bs=1M", f"skip={volume_lba * SECTOR // (1 << 20)}", "conv=sparse", "status=none"], check=True,
                   timeout=600)
    os.remove(raw)
    done = subprocess.run([fsck, "-n", volume], capture_output=True, text=True, timeout=600)
    os.remove(volume)
    return done.returncode, (done.stdout + done.stderr).strip()


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--bios", required=True, help="a SERIAL=1 kernel's bios.bin")
    ap.add_argument("--format-now", required=True, help="format_now.xos")
    ap.add_argument("--xemu")
    args = ap.parse_args()
    work = tempfile.mkdtemp(prefix="xk-format-")
    extensions = write(work, "oxos_extensions.ini", "[format_now]\nextension = format_now.xos\nenabled = yes\nlogging_enabled = yes\n")
    settings = lambda delete: write(work, f"format_now_{delete}.ini", f"format_after_ms = 5000\ndelete_cache = {delete}\n")
    trigger = write(work, "format_now", "format now\n")
    base = [(extensions, r"C:\OXOS\oxos_extensions.ini"), (args.format_now, r"C:\OXOS\extensions\format_now.xos"), (trigger, r"C:\OXOS\format_now")]
    steps = "wait:75"  # the boot, 5 s, the format

    print("1. oxos_disk_format from a running title")
    lines, disk = boot(args, work, "format", base + [(settings("no"), r"C:\OXOS\extensions\format_now.ini")], steps)
    status = returned(lines)
    check(status == 0, "the call returns success", "no status logged" if status is None else f"{status:#x}")
    check(any("disk: formatted as exFAT: 0" in l for l in lines), "the kernel formatted the disk as exFAT")
    try:
        volume = EXFAT(Qcow2(disk))
        problems, files, _free = volume.check()
        check(not problems, "the new volume: boot regions, FAT, bitmap and entry sets check out", "; ".join(problems[:4]))
        folders = sorted(f for f in files if f.count("/") == 2 and f.endswith("/"))
        check(folders == ["/C/", "/E/", "/F/", "/X/", "/Y/", "/Z/"] and "/C/OXOS/" in files, "its folders: C E F X Y Z and C\\OXOS",
              ", ".join(sorted(files)[:12]))
        result = fsck_exfat(disk, volume.lba, work)
        if result is None:
            print("  [SKIP] fsck.exfat (or qemu-img) is not installed")
        else:
            check(result[0] == 0, "fsck.exfat -n finds nothing", result[1][-300:])
    except ValueError as error:
        check(False, "the disk holds an exFAT volume", str(error))

    print("2. the same without the kernel modules' cache")
    lines, disk = boot(args, work, "no_cache", base + [(settings("yes"), r"C:\OXOS\extensions\format_now.ini")], steps)
    check(any("format_now: the kernel modules' cache deleted: 0" in l for l in lines), "the cache file was deleted first")
    status = returned(lines)
    check(status is not None and status >= 0xC0000000, "the call fails", "no status logged" if status is None else f"{status:#x}")
    try:
        EXFAT(Qcow2(disk))
        formatted = True
    except ValueError:
        formatted = False
    try:
        dashboard = FATX(Qcow2(disk), "C").lookup("xboxdash.xbe")
    except Exception as error:  # not a FATX disk any more
        dashboard = None
        print(f"  (C: is not readable as FATX: {error})")
    check(not formatted and dashboard is not None, "the disk is the FATX disk it was (no exFAT volume, C:\\xboxdash.xbe is there)")

    print("RESULT: " + ("PASS" if not failures else f"FAIL ({failures} checks; files in {work})"))
    if not failures:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
