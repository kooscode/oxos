#!/usr/bin/env python3
"""Crash dump test (spec/oxos_internal/53 §13): boots in xemu on its FATX dashboard disk with oxos_gdb (save_crash_dump = yes) and the test extension
crash_now (tests/extensions/crash_now.cpp), and checks on the serial port (a SERIAL=1 kernel) and on the disk each boot leaves:
  1. a bug check: the reserved file made at the start, the screen's status lines, the dump COMPLETE with the bug check, the title, the threads and images,
     crash_now's marked page at its physical address and the kernel's image at 0x10000; tools/oxos_crash_dump.py makes a core whose backtrace gdb reads;
  2. the next boot: the dump kept as oxos_crash_dump_YYYY-MM-DD_HH-MM-SS.crash, its crash's date and time, and a new reserved file
     (oxos_next_crash_dump.reserved, never named as a dump);
  3. an exception (a write to address 0): bug check 0x1E, the exception's frame as the crashing context (its eip in crash_now, cr2 0); oxos_crash_dump.py
     report with the build's debug symbols names the write's source line and the kernel function that called it;
  4. a page fault at DISPATCH_LEVEL (a write to address 0): bug check 0x0A with the address, the IRQL, the write bit and the instruction, as on the
     stock kernel, never an exception a handler could catch;
  5. the next boot after 3 with crash_dumps_kept = 1: that dump kept under its own date, the older one deleted.

usage: crash_dump_test.py --bios SERIAL_BIOS --gdb oxos_gdb.xos --crash crash_now.xos --kernel-elf oxoskrnl.elf [--symbols FOLDER ...] [--xemu PATH]
"""
import argparse, datetime, os, re, shutil, struct, subprocess, sys, tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(ROOT, "tests"))
from qcow2 import Qcow2  # noqa: E402
from fatx import FATX  # noqa: E402

SCREENSHOT = os.path.join(ROOT, "tools", "xemu_screenshot.py")
DUMP_TOOL = os.path.join(ROOT, "tools", "oxos_crash_dump.py")
CRASH_FOLDER = r"OXOS\crash"
RESERVED = "oxos_next_crash_dump.reserved"
KEPT = re.compile(r"oxos_crash_dump_(\d{4})-(\d\d)-(\d\d)_(\d\d)-(\d\d)-(\d\d)[b-z]?\.crash$")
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


def boot(args, work, name, files, steps, hdd=None):
    """Boots once from hdd (xemu's dashboard disk by default) and keeps the disk as name.qcow2: the serial log's lines and the disk's path."""
    serial = os.path.join(work, f"{name}.serial")
    disk = os.path.join(work, f"{name}.qcow2")
    command = [sys.executable, "-I", SCREENSHOT, args.bios, os.path.join(work, name), "--serial", serial, "--steps", steps, "--save-hdd", disk]
    if hdd:
        command += ["--hdd", hdd]
    for local, on_disk in files:
        command += ["--put", f"{local}={on_disk}"]
    if args.xemu:
        command += ["--xemu", args.xemu]
    subprocess.run(command, check=True, stdout=subprocess.DEVNULL, timeout=600)
    text = open(serial, "rb").read().decode("latin-1") if os.path.exists(serial) else ""
    return [line.strip() for line in text.splitlines()], disk


def crash_files(disk):
    """The crash folder's files on the disk: name -> bytes."""
    fs = FATX(Qcow2(disk), "C")
    folder = fs.lookup(CRASH_FOLDER)
    names = [e[0] for e in fs.listdir(folder[2])] if folder else []
    return {n: fs.read_file(CRASH_FOLDER + "\\" + n) for n in names}


def header(data):
    """The fields the test checks (spec 53 §7)."""
    h = {"magic": data[:8], "state": struct.unpack_from("<I", data, 0x0C)[0], "memory": struct.unpack_from("<I", data, 0x14)[0]}
    h["code"], *h["parameters"] = struct.unpack_from("<5I", data, 0x40)
    h["title"] = data[0x60:0xA0].split(b"\0")[0].decode("latin-1")
    h["cr2"] = struct.unpack_from("<I", data, 0xA4)[0]
    low, high = struct.unpack_from("<2I", data, 0x54)
    h["time"] = datetime.datetime(1601, 1, 1) + datetime.timedelta(microseconds=(high << 32 | low) // 10)  # the console's clock at the crash
    h["threads"], h["images"], h["kind"] = struct.unpack_from("<3I", data, 0xB8)
    h["eip"] = struct.unpack_from("<I", data, 0xC4 + 8 * 4)[0]
    h["image_list"] = {}
    for i in range(min(h["images"], 36)):
        name, base, size = struct.unpack_from("<16sII", data, 0x1600 + 24 * i)
        h["image_list"][name.split(b"\0")[0].decode("latin-1")] = (base, size)
    return h


def mark_address(lines):
    for line in lines:
        if "crash_now: mark at physical" in line:
            return int(line.split("physical")[1].split(";")[0], 16)
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--bios", required=True)
    ap.add_argument("--gdb", required=True, help="oxos_gdb.xos")
    ap.add_argument("--crash", required=True, help="crash_now.xos")
    ap.add_argument("--kernel-elf", required=True, help="the SERIAL bios's oxoskrnl.elf (gdb's symbols)")
    ap.add_argument("--symbols", action="append", default=[], help="for oxos_crash_dump.py report: the kernel's build folder, the extensions' (repeatable)")
    ap.add_argument("--xemu")
    args = ap.parse_args()
    work = tempfile.mkdtemp(prefix="xk-crash-")
    extensions = write(work, "oxos_extensions.ini", "[oxos_gdb]\nextension = oxos_gdb.xos\nenabled = yes\nlogging_enabled = yes\n"
                                                    "[crash_now]\nextension = crash_now.xos\nenabled = yes\nlogging_enabled = yes\n")
    gdb_ini = lambda kept: write(work, f"oxos_gdb_{kept}.ini", f"transport = serial\nwait_for_gdb = no\nsave_crash_dump = yes\ncrash_dumps_kept = {kept}\n")
    crash_ini = lambda kind: write(work, f"crash_now_{kind}.ini", f"crash_after_ms = 10000\ncrash_kind = {kind}\n")
    trigger = write(work, "crash_now", "crash now\n")
    base = [(extensions, r"C:\OXOS\oxos_extensions.ini"), (args.gdb, r"C:\OXOS\extensions\oxos_gdb.xos"),
            (args.crash, r"C:\OXOS\extensions\crash_now.xos")]
    steps_crash = "wait:80,shot"  # boot, 10 s, the dump (xemu writes it at once)
    steps_start = "wait:45"

    print("1. a bug check with save_crash_dump = yes")
    lines, disk1 = boot(args, work, "bugcheck", base + [(gdb_ini(5), r"C:\OXOS\extensions\oxos_gdb.ini"),
                                                        (crash_ini("bugcheck"), r"C:\OXOS\extensions\crash_now.ini"),
                                                        (trigger, r"C:\OXOS\crash\crash_now")], steps_crash)
    check(any("Crash dumps on: 64 MB reserved" in l for l in lines), "the reserved file made at oxos_gdb's start (64 MB)")
    check(any("*** bug check 0xc0dedead" in l for l in lines), "crash_now's bug check")
    check(any("bug check status: DO NOT POWER OFF / Saving Crash Dump : 00%" in l for l in lines),
          "the screen: DO NOT POWER OFF / Saving Crash Dump : 00%")
    check(any("bug check status: SAFE TO POWER OFF / Crash dump saved - please submit GitHub Issue" in l for l in lines),
          "the screen: SAFE TO POWER OFF / Crash dump saved - please submit GitHub Issue")
    files = crash_files(disk1)
    dump = files.get(RESERVED) or b""
    h = header(dump) if len(dump) > 0x4000 else None
    check(h is not None and h["magic"] == b"OXOSCRSH" and h["state"] == 3, f"the dump in {RESERVED}: OXOSCRSH, state COMPLETE", h and f"state {h['state']}")
    if h:
        check(len(dump) == 0x4000 + h["memory"] and h["memory"] == 64 << 20, "the file: 16 KB header + 64 MB of memory", f"{len(dump)} bytes")
        check(h["code"] == 0xC0DEDEAD and h["parameters"] == [1, 2, 3, 4], "the bug check and its parameters", f"{h['code']:#x} {h['parameters']}")
        check(h["title"].endswith("xboxdash.xbe"), "the title's path", h["title"])
        check(h["threads"] >= 3 and "oxos_gdb" in h["image_list"] and "crash_now" in h["image_list"] and "oxoskrnl" in h["image_list"],
              "threads and images (oxoskrnl, oxos_gdb, crash_now)", f"{h['threads']} threads, {list(h['image_list'])}")
        mark = mark_address(lines)
        memory = dump[0x4000:]
        ok = mark is not None and all(struct.unpack_from("<I", memory, mark + 4 * i)[0] == 0x4B52414D ^ i for i in range(1024))
        check(ok, "crash_now's marked page at its physical address", mark and f"{mark:#x}")
        check(memory[0x10000:0x10002] == b"MZ", "the kernel's image at physical 0x10000")
        path = os.path.join(work, "bugcheck.crash")
        open(path, "wb").write(dump)
        core = os.path.join(work, "bugcheck.core")
        made = subprocess.run([sys.executable, "-I", DUMP_TOOL, "core", path, "-o", core], capture_output=True, text=True, timeout=300)
        check(made.returncode == 0 and os.path.exists(core), "tools/oxos_crash_dump.py core", made.stderr[-200:])
        if shutil.which("gdb-multiarch") and os.path.exists(core):
            gdb = subprocess.run(["gdb-multiarch", "-batch", "-ex", "set osabi GNU/Linux", args.kernel_elf, "-ex", f"core-file {core}", "-ex", "bt 6"],
                                 capture_output=True, text=True, timeout=300)
            check("KeBugCheckEx" in gdb.stdout, "gdb reads the core: KeBugCheckEx in the crashing thread's backtrace", gdb.stdout[-300:])

    print("2. the next boot: the dump kept")
    lines, disk2 = boot(args, work, "kept", [], steps_start, hdd=disk1)
    files = crash_files(disk2)
    dated = [n for n in files if KEPT.match(n)]
    kept = files.get(dated[0]) if len(dated) == 1 else b""
    ok = kept[:8] == b"OXOSCRSH" and header(kept)["state"] == 3 and header(kept)["code"] == 0xC0DEDEAD
    stamp = header(kept)["time"].strftime("%Y-%m-%d_%H-%M-%S") if ok else ""
    check(ok and dated[0] == f"oxos_crash_dump_{stamp}.crash" and any(f"Crash dump saved as {dated[0]}" in l for l in lines),
          "the bug check's dump kept as oxos_crash_dump_<its crash's date and time>.crash", f"{sorted(files)}, crash time {stamp}")
    reserved = files.get(RESERVED) or b""
    check(len(reserved) == 0x4000 + (64 << 20) and reserved[:8] == b"OXOSCRSH" and header(reserved)["state"] == 1, "a new reserved file, state RESERVED")

    print("3. an exception")
    lines, disk3 = boot(args, work, "exception", [(crash_ini("exception"), r"C:\OXOS\extensions\crash_now.ini"), (trigger, r"C:\OXOS\crash\crash_now")],
                        steps_crash, hdd=disk2)
    dump = crash_files(disk3).get(RESERVED) or b""
    h = header(dump) if len(dump) > 0x4000 else None
    check(h is not None and h["state"] == 3 and h["code"] == 0x1E, "the dump: bug check 0x1E", h and f"{h['code']:#x}, state {h['state']}")
    if h:
        base_, size = h["image_list"].get("crash_now", (0, 0))
        check(h["kind"] == 1 and base_ <= h["eip"] < base_ + size, "the crashing context: the exception's frame, its eip in crash_now",
              f"kind {h['kind']}, eip {h['eip']:#x}")
        check(h["cr2"] == 0, "cr2: the address 0", f"{h['cr2']:#x}")
        if shutil.which("gdb-multiarch") and args.symbols:
            path = os.path.join(work, "exception.crash")
            open(path, "wb").write(dump)
            command = [sys.executable, "-I", DUMP_TOOL, "report", path, "--source", ROOT]
            for folder in args.symbols:
                command += ["--symbols", folder]
            made = subprocess.run(command, capture_output=True, text=True, timeout=600)
            text = made.stdout
            frames = [l for l in text.splitlines() if l.startswith("#")]
            ok = "access violation" in text and "a write to 0x00000000" in text and any("crash_now.cpp:" in l for l in frames) and \
                any("RunLoopThread" in l and "extension_runtime.cpp:" in l for l in frames)
            check(ok, "report: the write in crash_now.cpp, called by the kernel's RunLoopThread (extension_runtime.cpp), with the source lines",
                  (made.stderr or text)[-400:])

    print("4. a page fault at DISPATCH_LEVEL")
    lines, disk_raised = boot(args, work, "dispatch", [(crash_ini("dispatch"), r"C:\OXOS\extensions\crash_now.ini"),
                                                       (trigger, r"C:\OXOS\crash\crash_now")], steps_crash, hdd=disk3)
    raised = crash_files(disk_raised).get(RESERVED) or b""
    h = header(raised) if len(raised) > 0x4000 else None
    base_, size = h["image_list"].get("crash_now", (0, 0)) if h else (0, 0)
    check(h is not None and h["code"] == 0x0A and h["parameters"][:3] == [0, 2, 1] and base_ <= h["parameters"][3] < base_ + size,
          "the dump: bug check 0x0A (IRQL_NOT_LESS_OR_EQUAL) with the address 0, IRQL 2, a write and the instruction in crash_now, as on the stock kernel",
          h and f"{h['code']:#x} {[hex(p) for p in h['parameters']]}")

    print("5. the next boot with crash_dumps_kept = 1")
    lines, disk4 = boot(args, work, "rotate", [(gdb_ini(1), r"C:\OXOS\extensions\oxos_gdb.ini")], steps_start, hdd=disk3)
    files = crash_files(disk4)
    dated = [n for n in files if KEPT.match(n)]
    ok = sorted(files) == sorted(dated + [RESERVED]) and len(dated) == 1 and header(files[dated[0]])["code"] == 0x1E
    check(ok, "the exception's dump kept, the older one deleted, a new reserved file", str(sorted(files)))

    print(f"RESULT: {'PASS' if not failures else 'FAIL'} (logs in {work})")
    if not failures:
        shutil.rmtree(work, ignore_errors=True)
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
