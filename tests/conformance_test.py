#!/usr/bin/env python3
"""Conformance test: boot a BIOS in xemu with the conformance title (tests/conformance_title) on a disc and read what each of its checks recorded: the
results of the kernel calls titles make. Run on a stock kernel with --record, the results become the reference; run on OXOS, they are compared with it.

The title keeps its results in a block with the signature "XKCONFRM"; this script finds it in a RAM dump (QMP pmemsave) and reads it until every check has
run. A check is marked as running before it starts: when the block stops changing (the check hangs, or the kernel halts: its bug check record, whose
address the block holds, says which) or the title starts over (the console restarted), that check did not finish, and the title is booted again with it
left out (D:\\skip_checks.txt on the disc), until a boot completes.

  --record FILE      write the results as the reference: JSON, one entry per check id with its state and its named result words
  --reference FILE   compare with that reference (the default mode): per check SAME or DIFFERENT with both sides' words. The run fails on a difference
                     that --expected does not list, on a listed check that no longer differs, on a check that did not finish, on a check the --skip list
                     leaves out without --expected naming it, and on a check the reference does not have (record it again). A check that did not finish
                     when the reference was recorded has nothing to compare with and passes.
  --expected FILE    the checks allowed to differ: lines `check.id: why`
  --skip FILE        checks this side leaves out: lines `check.id: why`
  --only ID,ID       run only these checks (nothing else is compared)
  --status-list FILE the list of statuses RtlNtStatusToDosError has an error for, which the title writes to the hard disk: with --record it is fetched
                     from the disk into FILE; otherwise this run's list is compared with FILE (--save-status-list OUT keeps this run's)

usage: conformance_test.py --bios BIOS --xbe default.xbe (--record FILE | --reference FILE) [--expected FILE] [--skip FILE] [--only IDS]
                           [--status-list FILE] [--save-status-list OUT] [--mcpx-rom MCPX] [--hdd HDD] [--xemu PATH]
"""
import argparse, json, os, re, shutil, struct, subprocess, sys, tempfile, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkxiso  # noqa: E402
from controller_test import XEMU_UNATTENDED_DISPLAY, qmp, xemu_env  # noqa: E402  (qmp exits when xemu does not answer: it froze)
from virtual_gamepad import XEMU_NO_PAD_BINDING  # noqa: E402
from fatx import FATX  # noqa: E402
from qcow2 import Qcow2  # noqa: E402

MAGIC = b"XKCONFRM\x01\x00\x00\x00"
HEADER = struct.Struct("<8s7I")  # Magic, Version, Self, Done, CheckCount, Running, ResultSize, BugCheckData
ID_BYTES, NAMES_BYTES, MAX_WORDS = 48, 640, 32
RESULT = struct.Struct(f"<{ID_BYTES}s{NAMES_BYTES}s2I{MAX_WORDS}I")  # Id, Words, State, WordCount, Word[]
MAX_CHECKS = 128
DONE = 2  # a check's State once it has run (0 not yet, 1 running, 3 skipped)
DID_NOT_FINISH = "did not finish"

# Seconds: for the title to start, without any change in its results before the running check counts as stuck, and for one boot in all.
START_LIMIT, STALL_LIMIT, BOOT_LIMIT = 90, 120, 900
# Boots of one run: each check that does not finish costs one.
MAX_BOOTS = 16

# The status list on the test disk (E:\, the data partition), and what RtlNtStatusToDosError answers when it has no error for a status.
STATUS_LIST_ON_DISK = "oxos_conformance_status_to_error.txt"
DEFAULT_ERROR = 317
# Statuses in a row that follow one rule are written as one line from this many on.
RUN_LENGTH = 16

# Names for the statuses seen in results, for the reader.
STATUS_NAMES = {
    0x00000080: "ABANDONED", 0x000000C0: "USER_APC", 0x00000101: "ALERTED", 0x00000102: "TIMEOUT", 0x00000103: "PENDING",
    0x40000000: "OBJECT_NAME_EXISTS", 0x40000024: "NO_YIELD_PERFORMED", 0x40000025: "TIMER_RESUME_IGNORED",
    0x80000001: "GUARD_PAGE_VIOLATION", 0x80000005: "BUFFER_OVERFLOW", 0x80000006: "NO_MORE_FILES", 0x8000001A: "NO_MORE_ENTRIES",
    0xC0000001: "UNSUCCESSFUL", 0xC0000002: "NOT_IMPLEMENTED", 0xC0000003: "INVALID_INFO_CLASS", 0xC0000004: "INFO_LENGTH_MISMATCH",
    0xC0000005: "ACCESS_VIOLATION", 0xC0000008: "INVALID_HANDLE", 0xC000000D: "INVALID_PARAMETER", 0xC000000E: "NO_SUCH_DEVICE",
    0xC000000F: "NO_SUCH_FILE", 0xC0000010: "INVALID_DEVICE_REQUEST", 0xC0000011: "END_OF_FILE", 0xC0000013: "NO_MEDIA_IN_DEVICE",
    0xC0000014: "UNRECOGNIZED_MEDIA", 0xC0000017: "NO_MEMORY", 0xC0000018: "CONFLICTING_ADDRESSES", 0xC0000019: "NOT_MAPPED_VIEW",
    0xC000001A: "UNABLE_TO_FREE_VM", 0xC0000021: "ALREADY_COMMITTED", 0xC0000022: "ACCESS_DENIED", 0xC0000023: "BUFFER_TOO_SMALL",
    0xC0000024: "OBJECT_TYPE_MISMATCH", 0xC000002D: "NOT_COMMITTED", 0xC0000030: "INVALID_PARAMETER_MIX", 0xC0000032: "DISK_CORRUPT_ERROR",
    0xC0000033: "OBJECT_NAME_INVALID", 0xC0000034: "OBJECT_NAME_NOT_FOUND", 0xC0000035: "OBJECT_NAME_COLLISION",
    0xC0000039: "OBJECT_PATH_INVALID", 0xC000003A: "OBJECT_PATH_NOT_FOUND", 0xC000003B: "OBJECT_PATH_SYNTAX_BAD",
    0xC0000043: "SHARING_VIOLATION", 0xC0000045: "INVALID_PAGE_PROTECTION", 0xC0000046: "MUTANT_NOT_OWNED",
    0xC0000047: "SEMAPHORE_LIMIT_EXCEEDED", 0xC000004A: "SUSPEND_COUNT_EXCEEDED", 0xC000004B: "THREAD_IS_TERMINATING",
    0xC0000056: "DELETE_PENDING", 0xC000007F: "DISK_FULL", 0xC000009A: "INSUFFICIENT_RESOURCES", 0xC000009F: "FREE_VM_NOT_AT_BASE",
    0xC00000A0: "MEMORY_NOT_ALLOCATED", 0xC00000A2: "MEDIA_WRITE_PROTECTED", 0xC00000BA: "FILE_IS_A_DIRECTORY", 0xC00000BB: "NOT_SUPPORTED",
    0xC00000D4: "NOT_SAME_DEVICE", 0xC00000E5: "INTERNAL_ERROR", 0xC00000EF: "INVALID_PARAMETER_1", 0xC00000F0: "INVALID_PARAMETER_2",
    0xC00000F1: "INVALID_PARAMETER_3", 0xC00000F2: "INVALID_PARAMETER_4", 0xC00000F3: "INVALID_PARAMETER_5", 0xC00000F4: "INVALID_PARAMETER_6",
    0xC0000101: "DIRECTORY_NOT_EMPTY", 0xC0000103: "NOT_A_DIRECTORY", 0xC0000106: "NAME_TOO_LONG", 0xC0000121: "CANNOT_DELETE",
    0xC000014F: "UNRECOGNIZED_VOLUME", 0xC0000185: "IO_DEVICE_ERROR", 0xC0000186: "DEVICE_PROTOCOL_ERROR", 0xC00000B5: "IO_TIMEOUT",
    0xC0000120: "CANCELLED", 0xC0000012: "WRONG_VOLUME", 0xC000000C: "TIMER_NOT_CANCELED", 0xC0000097: "TOO_MANY_PAGING_FILES",
    0xC0000044: "QUOTA_EXCEEDED", 0xC0000054: "FILE_LOCK_CONFLICT", 0xC00000A1: "WORKING_SET_QUOTA", 0xC0000016: "MORE_PROCESSING_REQUIRED",
    0xC000000B: "INVALID_CID", 0xC0000015: "NONEXISTENT_SECTOR", 0xC000003E: "DATA_ERROR", 0xC00000C0: "DEVICE_DOES_NOT_EXIST",
}


# --- One boot of the title

class Frozen(Exception):
    """xemu did not answer."""


class NotStarted(Exception):
    """The title's result block did not appear; the text says where the processor is."""


def ask(sock, command, **arguments):
    """One QMP command; Frozen when xemu does not answer in time (controller_test's qmp ends the script then)."""
    try:
        return qmp(sock, command, **arguments)
    except SystemExit:
        raise Frozen() from None


def locate(sock, work):
    """The result block's virtual address, once the title runs (the title image is in the low 64 MB), or None."""
    ram = os.path.join(work, "ram.bin")
    ask(sock, "pmemsave", val=0, size=0x4000000, filename=ram)
    if not os.path.exists(ram):
        return None
    data = open(ram, "rb").read()
    os.remove(ram)
    at = data.find(MAGIC)
    while at >= 0:  # copies of the title image (file cache) still hold Self = 0
        address = struct.unpack_from("<I", data, at + 12)[0]
        if address:
            return address
        at = data.find(MAGIC, at + 1)
    return None


def read_block(sock, work, address):
    """The result block as (done, running index, checks, address of the kernel's bug check record), checks a list of dicts in the title's order; None
    when it is not there (the title is starting over)."""
    dump = os.path.join(work, "block.bin")
    ask(sock, "memsave", val=address, size=HEADER.size + MAX_CHECKS * RESULT.size, filename=dump)
    if not os.path.exists(dump):
        return None
    data = open(dump, "rb").read()
    os.remove(dump)
    if len(data) < HEADER.size:
        return None
    magic, version, own, done, count, running, result_size, bug_check = HEADER.unpack_from(data)
    if magic + struct.pack("<I", version) != MAGIC or own != address or result_size != RESULT.size or count > MAX_CHECKS:
        return None
    checks = []
    for i in range(count):
        fields = RESULT.unpack_from(data, HEADER.size + i * RESULT.size)
        names = [n for n in fields[1].split(b"\0")[0].decode("latin-1").split(",") if n]
        checks.append({"id": fields[0].split(b"\0")[0].decode("latin-1"), "names": names, "state": fields[2], "count": fields[3],
                       "words": list(fields[4:4 + min(fields[3], MAX_WORDS)])})
    return bool(done), running, checks, bug_check


def read_bug_check(sock, work, address):
    """Why the kernel halted, from its bug check record (the code and four parameters), or that it has none."""
    dump = os.path.join(work, "bugcheck.bin")
    ask(sock, "memsave", val=address, size=20, filename=dump)
    words = struct.unpack("<5I", open(dump, "rb").read()) if os.path.exists(dump) and os.path.getsize(dump) == 20 else (0,) * 5
    if not any(words):
        return "no bug check: the call does not return"
    return f"bug check 0x{words[0]:08X} (" + ", ".join(f"0x{w:08X}" for w in words[1:]) + ")"


def boot(a, xbe, skip_text):
    """Boots the title once. Returns (checks, stuck, why, hdd, work): checks as read_block gives them, stuck the id of the check that did not finish (None
    when the boot completed) and why, hdd the disk as the console left it. Frozen when xemu stops answering, NotStarted when the title's results never
    appear."""
    work = tempfile.mkdtemp(prefix="xk-conf-")
    sock, cfg, hdd, iso = (os.path.join(work, n) for n in ("qmp.sock", "xemu.toml", "hdd.qcow2", "test.iso"))
    # The three small files give the disc's folder an order that is not the alphabet's (io.disc_file.answers lists it).
    mkxiso.write_image(iso, {"default.xbe": xbe, "skip_checks.txt": skip_text.encode("latin-1"), "disc_a.txt": b"a\r\n", "disc_b.txt": b"b\r\n",
                             "disc_c.txt": b"c\r\n"})
    shutil.copyfile(a.hdd, hdd)
    open(cfg, "w").write(
        "[general]\nshow_welcome = false\nskip_boot_anim = true\n\n" + XEMU_UNATTENDED_DISPLAY +
        "[sys]\nmem_limit = '64'\n\n[sys.files]\n"
        f"bootrom_path = '{os.path.abspath(a.mcpx_rom) if a.mcpx_rom else ''}'\nflashrom_path = '{os.path.abspath(a.bios)}'\n"
        f"eeprom_path = '{os.path.join(work, 'eeprom.bin')}'\ndvd_path = '{iso}'\nhdd_path = '{hdd}'\n" + XEMU_NO_PAD_BINDING)
    log = open(os.path.join(work, "xemu.log"), "w")
    proc = subprocess.Popen([a.xemu, "-config_path", cfg, "-qmp", f"unix:{sock},server,nowait"], stdout=log, stderr=subprocess.STDOUT, env=xemu_env())
    checks, stuck, why, last_running, bug_check, frozen = None, None, None, None, 0, False
    try:
        for _ in range(100):
            if os.path.exists(sock):
                break
            time.sleep(0.1)
        started = time.time()
        address = None
        while address is None and time.time() - started < START_LIMIT:
            time.sleep(2)
            address = locate(sock, work)
        if address is None:
            registers = ask(sock, "human-monitor-command", **{"command-line": "info registers"}).get("return", "")
            raise NotStarted(" ".join(re.findall(r"\b(?:EIP|CR3)=\w+", registers)) + f"; logs in {work}")
        progress, changed = None, time.time()
        while address:
            block = read_block(sock, work, address)
            if block is None:  # the block is gone: the console restarted
                stuck, why = last_running or "(the title's start)", "the console restarted"
                break
            done, running, checks, bug_check = block
            if done:
                break
            if running < len(checks):
                last_running = checks[running]["id"]
            now = (running, [(c["state"], c["count"]) for c in checks])
            if now != progress:
                progress, changed = now, time.time()
            if time.time() - changed > STALL_LIMIT or time.time() - started > BOOT_LIMIT:
                stuck, why = last_running or "(the title's start)", read_bug_check(sock, work, bug_check)
                break
            time.sleep(1)
    except Frozen:
        frozen = True
        raise
    finally:
        proc.terminate()
        try:
            proc.wait(10)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(10)
        log.close()
        if frozen:  # nothing in its folder says why
            shutil.rmtree(work, ignore_errors=True)
    return checks, stuck, why, hdd, work


def boot_twice(a, xbe, skip_text):
    """boot, once more when xemu froze (a frozen xemu is not the kernel's doing) or the title did not start."""
    try:
        return boot(a, xbe, skip_text)
    except Frozen:
        print("  xemu froze: once more", flush=True)
    except NotStarted as where:
        print(f"  the conformance title did not start in {START_LIMIT} s ({where}): once more", flush=True)
    try:
        return boot(a, xbe, skip_text)
    except Frozen:
        sys.exit("  [FAIL] xemu froze twice\nRESULT: FAIL")
    except NotStarted as where:
        sys.exit(f"  [FAIL] the conformance title did not start ({where})\nRESULT: FAIL")


def run_title(a, xbe, skipped, only):
    """Runs the title until a boot completes, leaving out every check that does not finish. Returns (results, hdd): results maps a check id to
    {"state": "done", "words": ["name=0x........", ...]}, {"state": "skipped"} or {"state": DID_NOT_FINISH, "why": ...}; hdd is the last boot's disk."""
    unfinished = {}
    for _ in range(MAX_BOOTS):
        leave_out = list(skipped) + list(unfinished)
        skip_text = "".join(f"+{i}\r\n" for i in only if i not in leave_out) if only else "".join(f"{i}\r\n" for i in leave_out)
        checks, stuck, why, hdd, work = boot_twice(a, xbe, skip_text)
        if stuck is None:
            break
        print(f"  {stuck}: did not finish ({why}); booting again without it", flush=True)
        if stuck in unfinished or stuck.startswith("("):
            sys.exit(f"  [FAIL] the title does not get past {stuck} (logs in {work})\nRESULT: FAIL")
        unfinished[stuck] = why
        shutil.rmtree(work, ignore_errors=True)
    else:
        sys.exit(f"  [FAIL] no boot completed in {MAX_BOOTS}\nRESULT: FAIL")
    results = {}
    for check in checks:
        if check["id"] in unfinished:
            results[check["id"]] = {"state": DID_NOT_FINISH, "why": unfinished[check["id"]]}
        elif check["state"] != DONE:
            results[check["id"]] = {"state": "skipped"}
        else:
            names = check["names"] + [f"word_{i}" for i in range(len(check["names"]), len(check["words"]))]
            if check["count"] > min(len(check["names"]), MAX_WORDS):  # fewer is a check that stopped early
                print(f"  [WARN] {check['id']}: {check['count']} words recorded, {len(check['names'])} named (at most {MAX_WORDS} are kept)")
            results[check["id"]] = {"state": "done", "words": [f"{name}=0x{word:08X}" for name, word in zip(names, check["words"])]}
    return results, hdd


# --- Results as text

def describe(word):
    """A result word `name=0x........`, with the status's name or the text's characters where that helps the reader."""
    name, _, value = word.partition("=")
    number = int(value, 16)
    if name.endswith("text"):
        return f"{word} '" + "".join(chr(b) if 32 <= b < 127 else "." for b in struct.pack("<I", number)) + "'"
    known = STATUS_NAMES.get(number)
    if known and (number >= 0x40000000 or "status" in name or "wait" in name):
        return f"{word} ({known})"
    return word


def read_list(path):
    """A file of `check.id: why` lines as a dict (blank lines and lines that start with # left out)."""
    entries = {}
    if path and os.path.exists(path):
        for line in open(path, encoding="utf-8"):
            line = line.strip()
            if line and not line.startswith("#"):
                name, _, why = line.partition(":")
                entries[name.strip()] = why.strip()
    return entries


def compare(results, reference, expected, skipped, only):
    """Prints every check against the reference; returns the number of failures."""
    failures = 0
    for name in sorted(set(results) | set(reference)):
        if only and name not in only:
            continue
        ours, theirs = results.get(name), reference.get(name)
        why = expected.get(name)
        if ours is None:
            print(f"  [FAIL] {name}: in the reference, not in the title")
            failures += 1
        elif theirs is None:
            print(f"  [FAIL] {name}: not in the reference (record it again)")
            failures += 1
        elif ours["state"] == DID_NOT_FINISH:
            print(f"  [FAIL] {name}: DID NOT FINISH ({ours['why']})")
            failures += 1
        elif ours["state"] == "skipped":
            reason = skipped.get(name, "left out")
            if why:
                print(f"  {name}: SKIPPED here ({reason}); expected: {why}")
            else:
                print(f"  [FAIL] {name}: SKIPPED here ({reason}), and not listed as an expected difference")
                failures += 1
        elif theirs["state"] != "done":
            print(f"  {name}: NO REFERENCE ({theirs['state']} on the stock kernel" + (f": {theirs['why']})" if "why" in theirs else ")"))
            print("      here:  " + " ".join(describe(w) for w in ours["words"]))
        elif ours["words"] == theirs["words"]:
            if why:
                print(f"  [FAIL] {name}: SAME, but listed as an expected difference ({why}): remove its line")
                failures += 1
            else:
                print(f"  {name}: SAME  " + " ".join(describe(w) for w in ours["words"]))
        else:
            if why:
                print(f"  {name}: DIFFERENT (expected: {why})")
            else:
                print(f"  [FAIL] {name}: DIFFERENT")
                failures += 1
            for mine, stock in zip(ours["words"], theirs["words"]):
                if mine != stock:
                    print(f"      {mine.partition('=')[0]}: stock {describe(stock).partition('=')[2]}, here {describe(mine).partition('=')[2]}")
            if len(ours["words"]) != len(theirs["words"]):
                print(f"      {len(theirs['words'])} words on the stock kernel, {len(ours['words'])} here")
            print("      stock: " + " ".join(describe(w) for w in theirs["words"]))
            print("      here:  " + " ".join(describe(w) for w in ours["words"]))
    return failures


# --- The status list

def fetch_status_list(hdd):
    """The pairs the title wrote to the disk, as {status: error}; None when the file is not there."""
    data = FATX(Qcow2(hdd), "E").read_file(STATUS_LIST_ON_DISK)
    if data is None:
        return None
    pairs = {}
    for line in data.decode("latin-1").split():
        status, _, error = line.partition("=")
        pairs[int(status, 16)] = int(error)
    return pairs


def follows(status, error):
    """The rule a pair follows, if any: the error is the status's low 16 bits, or the status itself."""
    if error == status & 0xFFFF:
        return "low 16 bits"
    if error == status:
        return "status"
    return None


def write_status_list(path, pairs, header):
    """One `status=error` line per pair (hex status, decimal error), in order. RUN_LENGTH or more statuses in a row that follow one rule are one line,
    `first..last=low 16 bits` or `first..last=status`: whole ranges answer so, and the pairs with errors of their own stay readable."""
    statuses = sorted(pairs)
    lines, i = [], 0
    while i < len(statuses):
        rule, j = follows(statuses[i], pairs[statuses[i]]), i + 1
        while rule and j < len(statuses) and statuses[j] == statuses[j - 1] + 1 and follows(statuses[j], pairs[statuses[j]]) == rule:
            j += 1
        if rule and j - i >= RUN_LENGTH:
            lines.append(f"{statuses[i]:08X}..{statuses[j - 1]:08X}={rule}")
            i = j
        else:
            lines.append(f"{statuses[i]:08X}={pairs[statuses[i]]}")
            i += 1
    with open(path, "w", encoding="utf-8") as f:
        f.write(header + "\n".join(lines) + "\n")


def read_status_list(path):
    """A file write_status_list wrote, as {status: error}."""
    pairs = {}
    for line in open(path, encoding="utf-8"):
        line = line.split("#")[0].strip()
        if not line:
            continue
        statuses, _, error = line.partition("=")
        first, _, last = statuses.partition("..")
        for status in range(int(first, 16), int(last or first, 16) + 1):
            pairs[status] = status & 0xFFFF if error == "low 16 bits" else status if error == "status" else int(error)
    return pairs


STATUS_LIST_HEADER = (
    "# What RtlNtStatusToDosError answered on {kernel} for every status the conformance title sweeps (tests/conformance_title,\n"
    "# rtl.status_to_error.sweep) that did not get the default, {default}: `status=error`, the status in hex, the error in decimal. {run} or more\n"
    "# statuses in a row whose error is the status's low 16 bits, or the status itself, are one line: `first..last=low 16 bits`, `first..last=status`.\n"
    "# Written by tests/conformance_test.py from what the title observed; do not edit.\n")


def compare_status_lists(ours, stock):
    """Prints how this run's pairs differ from the stock kernel's."""
    only_stock = sorted(s for s in stock if s not in ours)
    only_ours = sorted(s for s in ours if s not in stock)
    other = sorted(s for s in ours if s in stock and ours[s] != stock[s])
    print(f"  status list: {len(stock)} statuses with an error of their own on the stock kernel, {len(ours)} here; "
          f"{len(only_stock)} only on the stock kernel, {len(only_ours)} only here, {len(other)} with another error")
    groups = (("only on the stock kernel", only_stock, lambda s: f"{s:08X}={stock[s]}"), ("only here", only_ours, lambda s: f"{s:08X}={ours[s]}"),
              ("another error", other, lambda s: f"{s:08X}: stock {stock[s]}, here {ours[s]}"))
    for title, group, text in groups:
        if group:
            print(f"    {title}: " + ", ".join(text(s) for s in group[:12]) + (f", ... ({len(group) - 12} more)" if len(group) > 12 else ""))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--bios", required=True)
    ap.add_argument("--xbe", required=True, help="the conformance title's default.xbe (build/tests/conformance_title/xbox)")
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--record", metavar="FILE", help="write the results as the reference")
    mode.add_argument("--reference", metavar="FILE", help="compare the results with this reference")
    ap.add_argument("--expected", metavar="FILE", help="the checks allowed to differ from the reference (`check.id: why` lines)")
    ap.add_argument("--skip", metavar="FILE", help="the checks this side leaves out (`check.id: why` lines)")
    ap.add_argument("--only", help="comma-separated check ids: run only these")
    ap.add_argument("--status-list", metavar="FILE", help="the stock kernel's status list: written with --record, compared with otherwise")
    ap.add_argument("--save-status-list", metavar="OUT", help="keep this run's status list")
    ap.add_argument("--mcpx-rom")
    ap.add_argument("--hdd", required=True)
    ap.add_argument("--xemu", default=shutil.which("xemu") or os.path.expanduser("~/.local/bin/xemu"))
    a = ap.parse_args()
    xbe = open(a.xbe, "rb").read()
    skipped, expected = read_list(a.skip), read_list(a.expected)
    only = [i for i in a.only.split(",") if i] if a.only else []
    print(f"conformance test: {os.path.basename(a.bios)}", flush=True)
    results, hdd = run_title(a, xbe, skipped, only)
    counts = {state: sum(1 for r in results.values() if r["state"] == state) for state in ("done", "skipped", DID_NOT_FINISH)}
    print(f"  {len(results)} checks: {counts['done']} done, {counts['skipped']} skipped, {counts[DID_NOT_FINISH]} did not finish")
    pairs = fetch_status_list(hdd) if results.get("rtl.status_to_error.sweep", {}).get("state") == "done" else None
    shutil.rmtree(os.path.dirname(hdd), ignore_errors=True)
    if pairs is not None and a.save_status_list:
        os.makedirs(os.path.dirname(os.path.abspath(a.save_status_list)), exist_ok=True)
        write_status_list(a.save_status_list, pairs, STATUS_LIST_HEADER.format(kernel=os.path.basename(a.bios), default=DEFAULT_ERROR, run=RUN_LENGTH))

    if a.record:
        for name in sorted(results):
            result = results[name]
            print(f"  {name}: " + (" ".join(describe(w) for w in result["words"]) if result["state"] == "done" else
                                   result["state"].upper() + (f" ({result['why']})" if "why" in result else "")))
        if only:
            sys.exit("  --only: nothing recorded\nRESULT: FAIL")
        with open(a.record, "w", encoding="utf-8") as f:
            json.dump({"checks": results}, f, indent=1, sort_keys=True)
            f.write("\n")
        print(f"  reference written: {a.record}")
        if a.status_list and pairs is not None:
            write_status_list(a.status_list, pairs, STATUS_LIST_HEADER.format(kernel="the stock kernel", default=DEFAULT_ERROR, run=RUN_LENGTH))
            print(f"  status list written: {a.status_list} ({len(pairs)} statuses)")
        ok = pairs is not None or not a.status_list
        if not ok:
            print("  [FAIL] the status list is not on the disk")
    else:
        reference = json.load(open(a.reference, encoding="utf-8"))["checks"]
        failures = compare(results, reference, expected, skipped, only)
        stale = [name for name in expected if name not in results and not only]
        for name in stale:
            print(f"  [FAIL] {name}: listed as an expected difference, but the title has no such check")
        if a.status_list and pairs is not None and os.path.exists(a.status_list):
            compare_status_lists(pairs, read_status_list(a.status_list))
        ok = failures == 0 and not stale
    print("RESULT:", "PASS" if ok else "FAIL")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
