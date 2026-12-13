#!/usr/bin/env python3
"""Power cuts during file operations (spec/oxos_internal/07_exfat_driver.md §2.0d, spec/stock/04b): boots a serial-log kernel in xemu with the test extension
power_cut (tests/extensions/power_cut.cpp), which overwrites, cuts down, renames, moves, replaces, creates and deletes files in E:\\power_cut in a tight loop
while the dashboard runs, stops xemu at a random moment with SIGKILL (no shutdown: what a power cut is to the console), and checks the disk the cut left. A
round is one boot of a fresh copy of the disk; the rounds run on an exFAT disk (xemu's dashboard disk copied onto one by tests/exfat.py), then on the FATX
dashboard disk.

What a round finds is one of:
  clean      the volume is consistent, and every file is what the steps before the cut made it;
  leak only  clusters are marked used that no file uses, and nothing else: they cost space until a check frees them, which a cut may do;
  two names  the rename, move or replace the cut interrupted left its file under the old name and the new one, both naming the same clusters, and
             nothing else: the driver writes the new entry before it clears the old one, so that the file is never without a name, and a replaced name
             never names nothing (spec/oxos_internal/07 §2.0d);
  damage     anything else: a file or folder gone that existed before the interrupted step, a file that is neither what it was before that step nor what
             the step makes it, an entry whose clusters are free, a cluster two files use, an entry set with a bad checksum, whatever else a checker reports.
The checkers: tests/exfat.py's EXFAT.check() and the host's fsck.exfat -n on the exFAT volume, tests/fatx.py's FATX.check() on each FATX partition; then the
files of E:\\power_cut against the extension's log on the serial port, which has a line for each step as it begins.

The disks are raw images, not qcow2: xemu keeps a qcow2 image's tables in memory until the guest flushes the disk or xemu shuts down, so a killed xemu
loses clusters the kernel wrote seconds before the cut while it keeps later writes, which no disk does. In a raw image every write the emulated disk
completed is in the file.

The result line counts the rounds of each kind. Without --strict damage is reported, not failed, and the exit status is 0 unless the test could not run
(xemu did not reach the extension's loop, a step failed without a cut, a disk was not clean before its first boot); with --strict, which
make -C kernel test_power_cut passes, any damage fails.

usage: power_cut_test.py --bios SERIAL_BIOS --extension power_cut.xos [--hdd FATX_DISK.qcow2] [--rounds N] [--only exfat|fatx] [--max-delay SECONDS]
       [--seed N] [--strict] [--keep DIR] [--xemu PATH]
"""
import argparse, os, random, re, shutil, signal, struct, subprocess, sys, tempfile, time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(ROOT, "tests"))
from qcow2 import Qcow2, RawImage  # noqa: E402
from fatx import FATX, FATXWriter  # noqa: E402
import exfat  # noqa: E402
from controller_test import XEMU_UNATTENDED_DISPLAY, xemu_env  # noqa: E402
from virtual_gamepad import XEMU_NO_PAD_BINDING  # noqa: E402

BOOT_LIMIT = 120  # seconds a boot may take to reach the extension's first step (it takes about 5)
END_LIMIT = 60  # seconds an orderly round may take from the extension's first step to xemu ending by itself (the steps asked for take a few)
ORDERLY_STEPS = 400  # steps the extension runs in an orderly round before it ends the boot itself
EXTENSIONS_INI = b"[power_cut]\r\nextension = power_cut.xos\r\nenabled = yes\r\nlogging_enabled = yes\r\n"
FATX_PARTITIONS = "CEXYZ"
# The extension's log (power_cut.cpp): a line for each step it has, then a line as it begins a step, the Nth it runs, and one when a step fails.
PLAN_LINE = re.compile(r"\[power_cut\] step (\d+) (\w+) (\S+)(?: (\S+))?\s*$")
STEP_LINE = re.compile(r"\[power_cut\] (\d+) (\d+)\s*$")
FAILED_LINE = re.compile(r"\[power_cut\] (\d+ failed \S+)\s*$")
FIRST_STEP = b"[power_cut] 1 "
# The words every write of the extension takes its bytes from, each a value of its place (power_cut.cpp, FillData): 256 KB, more than its longest file.
DATA_WORDS = struct.pack("<65536I", *((i * 0x9E3779B1) & 0xFFFFFFFF for i in range(65536)))


class CouldNotRun(Exception):
    """The test itself failed, whatever the file system does: the message says how."""


# --- The disks

def to_raw(image, raw):
    subprocess.run(["qemu-img", "convert", "-O", "raw", image, raw], check=True, timeout=600)
    os.remove(image)


def copy_disk(source, target):
    """A copy that stays sparse: an 8 GB disk holding a few megabytes copies in a moment."""
    subprocess.run(["cp", "--sparse=always", source, target], check=True, timeout=600)


def make_fatx_disk(args, work):
    """xemu's dashboard disk with the extension on C:, as a raw image."""
    image = os.path.join(work, "fatx.qcow2")
    disk = Qcow2(args.hdd)
    c = FATXWriter(disk, "C")
    c.makedirs("OXOS\\extensions")
    c.write_file("OXOS\\oxos_extensions.ini", EXTENSIONS_INI)
    c.write_file("OXOS\\extensions\\power_cut.xos", open(args.extension, "rb").read())
    disk.save(image)
    to_raw(image, os.path.join(work, "fatx.raw"))
    return os.path.join(work, "fatx.raw")


def make_exfat_disk(args, work, settings=b"", name="exfat"):
    """An exFAT disk of the dashboard disk's size and cluster size (16 KB) with its C: and E: and the extension, laid out as OXOS formats one, as a raw
    image. settings: more lines for the extension's section of oxos_extensions.ini."""
    image, ini = os.path.join(work, name + ".qcow2"), os.path.join(work, "oxos_extensions.ini")
    with open(ini, "wb") as f:
        f.write(EXTENSIONS_INI + settings)
    exfat.from_fatx(args.hdd, image, Qcow2(args.hdd).size, 16 << 10,
                    [("/C/OXOS/oxos_extensions.ini", ini), ("/C/OXOS/extensions/power_cut.xos", args.extension)])
    to_raw(image, os.path.join(work, name + ".raw"))
    return os.path.join(work, name + ".raw")


# --- The checkers: each returns findings, ("leak" or "damage", text)

def exfat_findings(disk, work, before=None):
    """The exFAT volume by tests/exfat.py's reader and by the host's fsck.exfat (left out when it is not installed). before: not used (FATX's baseline)."""
    try:
        volume = exfat.EXFAT(RawImage(disk))
        problems = list(volume.check()[0])
    except Exception as error:  # a volume the reader cannot walk at all
        return [("damage", f"the exFAT volume cannot be read: {type(error).__name__}: {error}")]
    findings = [("damage", problem) for problem in problems if not problem.startswith("bitmap: ")]
    if volume.unowned:
        findings.append(("leak", f"{len(volume.unowned)} clusters the bitmap marks used that no file uses ({volume.unowned[:8]})"))
    if volume.unmarked:
        owners = ", ".join(sorted({volume.owner[cluster] for cluster in volume.unmarked}))
        findings.append(("damage", f"{len(volume.unmarked)} clusters in use are free in the bitmap ({volume.unmarked[:8]}): used by {owners}"))
    result = exfat.fsck_exfat(disk, volume.lba, work)
    if result is not None:
        errors = exfat.fsck_errors(result[1])
        for path, message in errors:
            # A chain that goes on past the file's length: clusters nothing uses (the reader counts them above when the bitmap marks them).
            findings.append(("leak" if message.startswith("more clusters are allocated") else "damage", f"fsck.exfat: {path}: {message}"))
        if result[0] and not errors:
            findings.append(("damage", f"fsck.exfat: exit status {result[0]}: {result[1].splitlines()[-1] if result[1] else 'no output'}"))
    return findings


def fatx_leaks(disk):
    """Each FATX partition's clusters that its FAT marks used and no file uses: what the disk holds before its first boot is no finding later."""
    image = RawImage(disk)
    return {letter: set(FATX(image, letter).check()[2]) for letter in FATX_PARTITIONS}


def fatx_findings(disk, work, before):
    """Each FATX partition by tests/fatx.py's check. before: fatx_leaks() of the disk before its first boot."""
    findings, image = [], RawImage(disk)
    for letter in FATX_PARTITIONS:
        try:
            problems, _, leaked = FATX(image, letter).check()
        except Exception as error:  # no FATX volume there any more
            findings.append(("damage", f"{letter}: cannot be read as FATX: {type(error).__name__}: {error}"))
            continue
        findings += [("damage", f"{letter}: {problem}") for problem in problems]
        new = sorted(set(leaked) - before[letter])
        if new:
            findings.append(("leak", f"{letter}: {len(new)} clusters the FAT marks used that no file uses ({new[:8]})"))
    return findings


class EXFATFiles:
    """E:'s files on the exFAT disk, by the paths the extension logs ("\\power_cut\\a\\short")."""

    def __init__(self, disk):
        self.volume = exfat.EXFAT(RawImage(disk))

    def read(self, path):
        """The file's bytes; None when there is no such file."""
        entry = self.volume.lookup("/E" + path.replace("\\", "/"))
        return None if entry is None or entry == "root" or entry.is_dir else self.volume.read_file("/E" + path.replace("\\", "/"))

    def names(self, folder):
        """The names in a folder; None when there is no such folder."""
        entries = self.volume.listdir("/E" + folder.replace("\\", "/"))
        return None if entries is None else [entry.name for entry in entries]


class FATXFiles:
    """E:'s files on the FATX disk, as EXFATFiles."""

    def __init__(self, disk):
        self.volume = FATX(RawImage(disk), "E")

    def read(self, path):
        entry = self.volume.lookup(path)
        return None if entry is None or entry[1] & 0x10 else self.volume.read_chain(entry[2], entry[3]).ljust(entry[3], b"\0")

    def names(self, folder):
        entry = self.volume.lookup(folder)
        return None if entry is None or not entry[1] & 0x10 else [name for name, *_ in self.volume.listdir(entry[2])]


# --- The extension's log, and what it says the disk must hold

def read_log(serial):
    """The steps the extension began, in order, each (its number, kind, path, length or second path), and the line of the first step that failed (None when
    none did). A last line the cut left unfinished is no line: the extension begins a step's work only after its whole line."""
    plan, steps, failed = {}, [], None
    text = open(serial, "rb").read().decode("latin-1") if os.path.exists(serial) else ""
    for line in text.split("\n")[:-1]:
        found = PLAN_LINE.search(line)
        if found:
            more = found.group(4)
            plan[int(found.group(1))] = (found.group(2), found.group(3), int(more) if more and more.isdigit() else more)
            continue
        found = STEP_LINE.search(line)
        if found:
            if int(found.group(2)) not in plan:
                raise CouldNotRun(f"the extension's log names a step it did not describe: {line.strip()} (serial log: {serial})")
            steps.append((int(found.group(1)),) + plan[int(found.group(2))])
            continue
        found = FAILED_LINE.search(line)
        failed = failed or (found.group(1) if found else None)
    return steps, failed


def file_data(step, length):
    """What the step numbered step wrote into a file of length bytes (power_cut.cpp, WriteData): DATA_WORDS with the step's number as the first word."""
    return (struct.pack("<I", step) + DATA_WORDS[4:])[:length]


def apply_step(files, folders, step):
    """One finished step: files maps each path to (the step that wrote it, its length)."""
    number, kind, path, more = step
    if kind == "mkdir":
        folders.append(path)
    elif kind in ("write", "supersede", "create"):
        files[path] = (number, more)
    elif kind == "truncate":
        files[path] = (files[path][0], more)
    elif kind in ("rename", "move", "replace"):
        files[more] = files.pop(path)
    elif kind == "delete":
        del files[path]
    else:
        raise CouldNotRun(f"the extension logged a kind of step this test does not know: {kind}")


def describe(data, wanted):
    """How a file's bytes differ from the ones wanted, for a finding's text."""
    if len(data) != len(wanted):
        return f"{len(data)} bytes, not {len(wanted)}"
    return f"its {len(data)} bytes differ from byte {next(i for i in range(len(data)) if data[i] != wanted[i])} on"


def file_findings(volume, steps):
    """The files of E:\\power_cut against the log. Every step but the last one begun has finished: what those made must be there, whole. The last one is the
    step the cut interrupted (or it had just finished): its file must be what it was before the step or what the step makes it, or, while it is written,
    in between: empty, or of the new length. Returns the damage, as texts."""
    files, folders, damage = {}, [], []
    for step in steps[:-1]:
        apply_step(files, folders, step)
    number, kind, path, more = steps[-1] if steps else (0, None, None, None)
    touched = {name for name in (path, more) if isinstance(name, str)}
    for folder in folders:
        if volume.names(folder) is None:
            damage.append(f"lost: the folder {folder} is gone")
    for name, (step, length) in files.items():
        if name in touched:
            continue
        data, wanted = volume.read(name), file_data(step, length)
        if data is None:
            damage.append(f"lost: {name} ({length} bytes, from step {step}) is gone, and the interrupted step did not touch it")
        elif data != wanted:
            damage.append(f"{name} (from step {step}): {describe(data, wanted)}, and the interrupted step did not touch it")
    expected = {folder: set() for folder in folders}  # the names each folder may hold: the finished steps', and the interrupted step's
    for name in list(files) + folders + list(touched):
        expected.setdefault(name.rsplit("\\", 1)[0], set()).add(name.rsplit("\\", 1)[1].lower())
    for folder in folders:
        for name in volume.names(folder) or []:
            if name.lower() not in expected[folder]:
                damage.append(f"{folder}\\{name}: an entry no step made")
    old = file_data(*files[path]) if path in files else None
    now = volume.read(path) if path else None
    if kind in ("write", "supersede", "create"):
        if now is None and old is not None:
            damage.append(f"lost: {path} ({len(old)} bytes) is gone, cut while step {number} replaced it")
        elif now is not None and now != old and len(now) not in (0, more):
            was = describe(now, old) if old is not None else f"{len(now)} bytes"
            damage.append(f"{path}: {was}, and it is neither empty nor of the {more} bytes step {number} writes")
    elif kind == "truncate":
        if now is None:
            damage.append(f"lost: {path} ({len(old)} bytes) is gone, cut while step {number} cut it down to {more}")
        elif now not in (old, old[:more]):
            damage.append(f"{path}: {describe(now, old)} (nor is it its first {more}), cut while step {number} cut it down")
    elif kind in ("rename", "move", "replace"):
        new = volume.read(more)
        replaced = file_data(*files[more]) if more in files else None
        if replaced is not None and new is None:
            damage.append(f"lost: {more} ({len(replaced)} bytes) is gone, cut while step {number} replaced it")
        elif replaced is not None and new not in (replaced, old):
            damage.append(f"{more}: {describe(new, replaced)}, and it is not the file step {number} renamed over it either")
        if now is None and new is None:
            damage.append(f"lost: neither {path} nor {more} exists ({len(old)} bytes), cut during the {kind} of step {number}")
        elif old not in (now, new):
            sizes = " and ".join(f"{name}: {len(data)} bytes" for name, data in ((path, now), (more, new)) if data is not None)
            damage.append(f"lost: the file's {len(old)} bytes are under neither name ({sizes}), cut during the {kind} of step {number}")
    elif kind == "delete" and now is not None and now != old:
        damage.append(f"{path}: {describe(now, old)}, cut while step {number} deleted it")
    return damage


# --- A round: one boot, cut short

def run_xemu(args, work, disk, serial, delay, orderly=False):
    """Boots disk and kills xemu delay seconds after the extension's first step: whether that step came within BOOT_LIMIT. orderly: no cut; the
    extension ends the boot itself (a reset, which ends xemu started with -no-reboot, or a power-off), and the answer is None when xemu has not ended
    by itself within END_LIMIT."""
    config = os.path.join(work, "xemu.toml")
    with open(config, "w") as f:
        f.write(f"[general]\nshow_welcome = false\nskip_boot_anim = false\n\n{XEMU_UNATTENDED_DISPLAY}[sys]\nmem_limit = '64'\n\n[sys.files]\n"
                f"bootrom_path = ''\nflashrom_path = '{os.path.abspath(args.bios)}'\neeprom_path = '{os.path.join(work, 'eeprom.bin')}'\n"
                f"hdd_path = '{disk}'\n" + XEMU_NO_PAD_BINDING)
    if os.path.exists(serial):
        os.remove(serial)
    with open(os.path.join(work, "xemu.log"), "w") as log:
        xemu = subprocess.Popen([args.xemu, "-config_path", config, "-device", "lpc47m157", "-serial", f"file:{serial}"] +
                                (["-no-reboot"] if orderly else []), stdout=log, stderr=subprocess.STDOUT, env=xemu_env())
        started = False
        try:
            deadline = time.monotonic() + BOOT_LIMIT
            while not started and time.monotonic() < deadline and xemu.poll() is None:
                time.sleep(0.01)
                started = os.path.exists(serial) and FIRST_STEP in open(serial, "rb").read()
            if started and orderly:
                deadline = time.monotonic() + END_LIMIT
                while xemu.poll() is None and time.monotonic() < deadline:
                    time.sleep(0.05)
                if xemu.poll() is None:
                    started = None
            elif started:
                time.sleep(delay)
        finally:
            if xemu.poll() is None:
                os.kill(xemu.pid, signal.SIGKILL)  # the power cut: xemu gets no chance to finish or flush anything
            xemu.wait(timeout=30)
    return started


def run_round(args, work, base, delay, orderly=False):
    """One round on a fresh copy of base: the disk the cut left and the steps the log has. A boot that does not reach the extension's loop (xemu froze,
    tests/README.md) is tried once more. orderly: the round ends with the power button instead of a cut."""
    disk, serial = os.path.join(work, "disk.raw"), os.path.join(work, "serial.log")
    for _ in range(2):
        copy_disk(base, disk)
        started = run_xemu(args, work, disk, serial, delay, orderly)
        if started is None:
            raise CouldNotRun(f"xemu did not end within {END_LIMIT} s although the extension was to end the boot itself (serial log: {serial})")
        if started:
            steps, failed = read_log(serial)
            if failed:
                raise CouldNotRun(f"a step failed without a power cut: step {failed} (serial log: {serial})")
            return disk, steps
    raise CouldNotRun(f"xemu did not reach the extension's first step within {BOOT_LIMIT} s, twice (serial log: {serial}, xemu's: {work}/xemu.log)")


def is_marked_dirty(disk):
    """Whether the exFAT volume on disk has its dirty flag set (VolumeDirty: bit 1 of VolumeFlags, at byte 106 of its first sector)."""
    image = RawImage(disk)
    return bool(image.read(exfat.EXFAT(image).lba * 512 + 106, 1)[0] & 2)


def two_names(findings, step):
    """The findings with those re-labelled that only say the interrupted rename or move left its file under both of its names: a cluster used by the
    two paths of that step, and fsck's word for the same thing. Everything else stays what it was."""
    if not step or step[1] not in ("rename", "move", "replace"):
        return findings
    paths = {"/E" + str(part).replace("\\", "/") for part in step[2:4]}
    relabelled = []
    for kind, text in findings:
        shared = re.fullmatch(r"(?:E: )?cluster \d+ used by (\S+) and (\S+)", text)
        other = re.fullmatch(r"fsck\.exfat: (\S+): cluster is already allocated for the other file\. truncated to 0 bytes", text)
        same = (shared and {normal(shared.group(1)), normal(shared.group(2))} == paths) or (other and normal(other.group(1)) in paths)
        relabelled.append(("two names" if kind == "damage" and same else kind, text))
    return relabelled


def normal(path):
    """A checker's path (/E/folder/name, \\folder\\name or folder\\name on E:) as /E/folder/name."""
    path = path.replace("\\", "/")
    return path if path.startswith("/E/") else "/E/" + path.lstrip("/")


def run_rounds(args, work, name, base, rng):
    """All rounds on one kind of disk: the number of clean, leak-only and damaged rounds."""
    structure, reader = (exfat_findings, EXFATFiles) if name == "exFAT" else (fatx_findings, FATXFiles)
    before = fatx_leaks(base) if name == "FATX" else None
    print(f"{name}: {args.rounds} rounds", flush=True)
    first = structure(base, work, before)
    if first:
        raise CouldNotRun(f"the {name} disk is not clean before its first boot: {first[0][1]}")
    kinds = ("clean", "leak only", "two names", "damage")
    counts, by_step = dict.fromkeys(kinds, 0), {}
    for number in range(1, args.rounds + 1):
        delay = rng.uniform(0, args.max_delay)
        disk, steps = run_round(args, work, base, delay)
        findings = structure(disk, work, before)
        try:
            findings += [("damage", text) for text in file_findings(reader(disk), steps)]
        except CouldNotRun:
            raise
        except Exception as error:  # a folder that cannot be read at all
            findings.append(("damage", f"E:\\power_cut cannot be read: {type(error).__name__}: {error}"))
        findings = two_names(findings, steps[-1] if steps else None)
        if name == "exFAT" and steps and not is_marked_dirty(disk):
            # The extension had changed the volume and the power went: the flag that tells a PC so must be on the disk (spec/oxos_internal/07 §2.0g).
            findings.append(("damage", "the volume's dirty flag is clear after a power cut"))
        found = {kind for kind, _ in findings}
        result = "damage" if "damage" in found else "two names" if "two names" in found else "leak only" if findings else "clean"
        counts[result] += 1
        step = f"{steps[-1][0]} ({' '.join(str(part) for part in steps[-1][1:] if part is not None)})" if steps else "0 (none had begun)"
        by_step.setdefault(steps[-1][1] if steps else "no step", dict.fromkeys(kinds, 0))[result] += 1
        print(f"  round {number:2}: cut {delay:.3f} s after the first step began, in step {step}: {result.upper()}", flush=True)
        for kind, text in findings:
            print(f"      {kind}: {text}")
        if args.keep and result == "damage":
            kept = os.path.join(args.keep, f"{name.lower()}_round_{number:02}")
            copy_disk(disk, kept + ".raw")
            shutil.copyfile(os.path.join(work, "serial.log"), kept + ".serial.log")
            print(f"      kept: {kept}.raw, {kept}.serial.log")
    for kind, results in sorted(by_step.items()):
        print(f"  cut in a {kind}: " + ", ".join(f"{n} {result}" for result, n in results.items() if n))
    if name == "exFAT":
        # Two more boots that the extension ends itself after ORDERLY_STEPS steps, with a reset and with a power-off: the kernel finishes what the file
        # system is doing, marks the volume clean and flushes the disk first (spec/oxos_internal/58, 07 §2.0g). What a cut may leave, these may not.
        for how, word in ((1, "reset"), (2, "power-off")):
            orderly = make_exfat_disk(args, work, f"end_after = {ORDERLY_STEPS}\r\nend_with = {how}\r\n".encode(), "exfat_orderly")
            disk, steps = run_round(args, work, orderly, 0, orderly=True)
            findings = structure(disk, work, before) + [("damage", text) for text in file_findings(reader(disk), steps)]
            if is_marked_dirty(disk):
                findings.append(("damage", f"the volume's dirty flag is still set after an orderly {word}"))
            for kind, text in findings:
                print(f"      {kind}: {text}")
            counts["damage"] += len(findings)
            print(f"  [{'FAIL' if findings else 'PASS'}] {name}: a {word} the kernel makes after {len(steps)} steps leaves the volume consistent, with "
                  f"nothing leaked, and not marked dirty", flush=True)
    summary = ", ".join(f"{n} {result}" for result, n in counts.items())
    failed = args.strict and counts["damage"]
    print(f"  [{'FAIL' if failed else 'PASS'}] {name}: {args.rounds} power cuts: {summary}" + (" (--strict: damage fails)" if failed else ""), flush=True)
    return counts


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--bios", required=True, help="a SERIAL=1 kernel's bios.bin")
    ap.add_argument("--extension", required=True, help="power_cut.xos")
    ap.add_argument("--hdd", default=os.path.join(ROOT, "third_party/xemu_dashboard/xemu_dashboard.qcow2"), help="the FATX disk to start from (never written)")
    ap.add_argument("--rounds", type=int, default=20, help="power cuts on each kind of disk (default 20)")
    ap.add_argument("--only", choices=("exfat", "fatx"), help="one kind of disk only")
    ap.add_argument("--max-delay", type=float, default=6.0, help="the cut comes up to this many seconds after the extension's first step (default 6: the "
                    "first 2 s the dashboard is still starting and the loop is slow)")
    ap.add_argument("--seed", type=int, help="the seed of the random delays (default: a new one each run, printed)")
    ap.add_argument("--strict", action="store_true", help="fail when a round finds damage (for a driver that is meant to survive power cuts)")
    ap.add_argument("--keep", metavar="DIR", help="keep the disk and the serial log of every round that found damage in DIR")
    ap.add_argument("--xemu", default=shutil.which("xemu") or os.path.expanduser("~/.local/bin/xemu"))
    args = ap.parse_args()
    seed = args.seed if args.seed is not None else random.SystemRandom().randrange(1 << 32)
    rng = random.Random(seed)
    print(f"power cuts: {args.rounds} rounds on each disk, the cut up to {args.max_delay:g} s after the first step, --seed {seed}")
    if not exfat.fsck_tool() and args.only != "fatx":
        print("  [SKIP] fsck.exfat is not installed: the exFAT volume is checked by tests/exfat.py alone")
    if args.keep:
        os.makedirs(args.keep, exist_ok=True)
    work = tempfile.mkdtemp(prefix="xk-power-cut-")
    results = {}
    try:
        for name, make in (("exFAT", make_exfat_disk), ("FATX", make_fatx_disk)):
            if not args.only or args.only == name.lower():
                results[name] = run_rounds(args, work, name, make(args, work), rng)
    except CouldNotRun as error:
        print(f"  [FAIL] the test could not run: {error}")
        print(f"RESULT: FAIL (files in {work})")
        return 1
    summary = "; ".join(f"{name}: " + ", ".join(f"{n} {result}" for result, n in counts.items()) for name, counts in results.items())
    failed = args.strict and any(counts["damage"] for counts in results.values())
    print(f"RESULT: {'FAIL' if failed else 'PASS'} ({summary})")
    shutil.rmtree(work, ignore_errors=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
