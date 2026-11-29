#!/usr/bin/env python3
"""Check the kernel image's layout after the link (kernel/Makefile runs it).

usage: check_kernel_layout.py --exe OXOSKRNL.exe --map OXOSKRNL.map --boot-objs A.obj,B.obj --boot-entries F,G
                              --data-copy SIZE OBJECTS...

1. Boot-only memory (spec/oxos_internal/18_boot_memory.md): the boot-only sections (.xka data, .xkb code) are freed before the first title starts, so kept code
   must not use them. The linker keeps one copy of an inline function or a shared constant that several objects define, and that copy can be the one a boot-only
   file put in .xkb. So every global symbol the map places in a boot-only section must be absent from every other object, except the boot objects (--boot-objs:
   the splash and the network code, which call one another before the pages are freed) and the boot-only functions that kept code calls during a cold boot,
   before the pages are freed (--boot-entries, function names).
2. The quick-reboot copy of .data (arch/entry.S, KI_DATA_COPY_SIZE = --data-copy): the initialised part of .data, as tools/mkbios.py stores it, must fit, or a
   quick reboot of a network-booted kernel would take another kernel's.
3. The title-start call (spec/oxos_internal/23_trainer_hook.md): dashboards search 0x80010000-0x8003AF90 for the first `call [0x00010128]` (or `call
   [0x80000010]`) to redirect it to a game trainer, and later search for `call [0x8000000C]` to put it back. The image must hold exactly one title-start call,
   inside that range and outside the boot-only sections, and none of the other two.
4. Tables a bus master reads by physical address must not cross a 64 KB boundary: the IDE controller's PRD table (kernel/src/hardware/ide/ide_channel.cpp),
   aligned only to 8 bytes so no alignment padding sits in the resident data. The kernel image is mapped at physical = virtual - 0x80000000, so the boundary is
   the same in the map's addresses.
5. No static constructors: the kernel never runs them (no C++ start-up code), so a variable the compiler initialises at run time (a .CRT entry) would stay
   zero. A compiler can make one of an initialiser that calls a function (LLVM 21's -Og build did, for memory/init.cpp's SystemPteRange).
"""
import argparse, os, re, struct, subprocess, sys


def qualified_name(symbol):
    """A namespaced C++ symbol's name below namespace xk ("?Name@storage@xk@@..." -> "storage::Name"), else ""."""
    m = re.match(r"\?([A-Za-z0-9_]+)@((?:[A-Za-z0-9_]+@)+)@", symbol)
    if not m:
        return ""
    scopes = m[2].rstrip("@").split("@")[::-1]
    return "::".join((scopes[1:] if scopes[0] == "xk" else scopes) + [m[1]])


def boot_only_users(map_path, boot, entries, objects):
    sections, boot_syms = set(), {}
    for line in open(map_path):
        m = re.match(r"\s*([0-9a-f]{4}):[0-9a-f]{8} [0-9a-f]{8}H (\.xka|\.xkb)\S*", line)
        if m:
            sections.add(m[1])
            continue
        m = re.match(r"\s*([0-9a-f]{4}):[0-9a-f]{8}\s+(\S+)\s+[0-9a-f]{16}\s+(?:\S+\s+)*?(\S+\.obj)\s*$", line)
        # The plain name: C++ names start "?Name@", C ones "_Name"; string literals ("??_C@...") have none of their own. A namespaced C++ name
        # ("?Name@storage@xk@@...") is also matched as "storage::Name".
        if m and m[1] in sections and re.match(r"[?_]*([A-Za-z0-9_]*)", m[2])[1] not in entries and \
                qualified_name(m[2]) not in entries:
            boot_syms[m[2]] = m[3]
    used = {}
    out = subprocess.run(["nm", "-A"] + objects, capture_output=True, text=True, check=True).stdout
    for line in out.splitlines():
        m = re.match(r"(.+?\.obj):(?:[0-9a-f]+)?\s+([A-Z])\s+(\S+)$", line)
        if m and m[3] in boot_syms:
            used.setdefault(m[3], set()).add(m[1])
    bad = [f"  {sym} (boot-only, from {owner}) is used by {obj}" for sym, owner in sorted(boot_syms.items()) for obj in sorted(used.get(sym,
           ())) if os.path.basename(obj) not in (owner, *boot)]
    return len(boot_syms), bad


def constructor_bytes(exe):
    """The size of the image's .CRT section (static constructor and initialiser tables), 0 without one."""
    pe = open(exe, "rb").read()
    lfanew = struct.unpack_from("<I", pe, 0x3C)[0]
    nsec, optsz = struct.unpack_from("<H", pe, lfanew + 6)[0], struct.unpack_from("<H", pe, lfanew + 20)[0]
    for i in range(nsec):
        sh = lfanew + 24 + optsz + 40 * i
        if pe[sh:sh + 8].rstrip(b"\0") == b".CRT":
            return struct.unpack_from("<I", pe, sh + 8)[0]
    return 0


def data_init_size(exe):
    pe = open(exe, "rb").read()
    lfanew = struct.unpack_from("<I", pe, 0x3C)[0]
    nsec, optsz = struct.unpack_from("<H", pe, lfanew + 6)[0], struct.unpack_from("<H", pe, lfanew + 20)[0]
    for i in range(nsec):
        sh = lfanew + 24 + optsz + 40 * i
        if pe[sh:sh + 8].rstrip(b"\0") == b".data":
            vsize, _, rawsize = struct.unpack_from("<III", pe, sh + 8)
            return min((rawsize + 0xF) & ~0xF, vsize)  # as tools/mkbios.py flatten()
    sys.exit(f"{exe}: no .data section")


TITLE_SCAN_START, TITLE_SCAN_END = 0x80010000, 0x8003AF90
TITLE_CALL = bytes.fromhex("ff1528010100")
OTHER_CALLS = (bytes.fromhex("ff1510000080"), bytes.fromhex("ff150c000080"))


NO_64K_CROSSING = {"hardware::ide::PrdTable": 33 * 8}  # name: bytes


def crossing_errors(map_path):
    """The tables of NO_64K_CROSSING that cross a 64 KB boundary, or are not in the map."""
    found = {}
    for line in open(map_path):
        m = re.match(r"\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{16})\s", line)
        if m and qualified_name(m[1]) in NO_64K_CROSSING:
            found[qualified_name(m[1])] = int(m[2], 16)
    errors = []
    for name, size in NO_64K_CROSSING.items():
        if name not in found:
            errors.append(f"{name} is not in the map (renamed? update NO_64K_CROSSING)")
        elif found[name] >> 16 != (found[name] + size - 1) >> 16:
            errors.append(f"{name} at {found[name]:#x} ({size:#x} bytes) crosses a 64 KB boundary, which its bus master cannot read across")
    return errors


def title_call_errors(exe):
    pe = open(exe, "rb").read()
    lfanew = struct.unpack_from("<I", pe, 0x3C)[0]
    nsec, optsz = struct.unpack_from("<H", pe, lfanew + 6)[0], struct.unpack_from("<H", pe, lfanew + 20)[0]
    base = struct.unpack_from("<I", pe, lfanew + 24 + 28)[0]
    image = bytearray(pe[:struct.unpack_from("<I", pe, lfanew + 24 + 60)[0]])  # the headers, as loaded
    boot = []
    for i in range(nsec):
        sh = lfanew + 24 + optsz + 40 * i
        name = pe[sh:sh + 8].rstrip(b"\0").decode()
        vsize, va, rawsize, raw = struct.unpack_from("<IIII", pe, sh + 8)
        if len(image) < va + vsize:
            image.extend(bytes(va + vsize - len(image)))
        image[va:va + min(rawsize, vsize)] = pe[raw:raw + min(rawsize, vsize)]
        if name in (".xka", ".xkb"):
            boot.append((base + va, base + va + vsize))
    window = bytes(image[:TITLE_SCAN_END - base + 5])

    def found(pattern):
        hits, i = [], window.find(pattern)
        while i >= 0:
            hits.append(base + i)
            i = window.find(pattern, i + 1)
        return hits

    errors = []
    calls = found(TITLE_CALL)
    if len(calls) != 1:
        errors.append(f"{len(calls)} title-start calls (FF 15 28 01 01 00) below {TITLE_SCAN_END:#x}: "
                      f"{[hex(c) for c in calls]}, need exactly one (src/titles/title_loader.cpp titles::TitleThread)")
    elif any(lo <= calls[0] < hi for lo, hi in boot):
        errors.append(f"the title-start call at {calls[0]:#x} is in a boot-only section")
    for other in OTHER_CALLS:
        if found(other):
            errors.append(f"{other.hex(' ')} found at {[hex(c) for c in found(other)]}: dashboards would patch it")
    return errors, calls


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--map", required=True)
    ap.add_argument("--boot-objs", default="")
    ap.add_argument("--boot-entries", default="")
    ap.add_argument("--data-copy", type=lambda v: int(v, 0), required=True)
    ap.add_argument("objects", nargs="+")
    a = ap.parse_args()
    errors = []
    count, bad = boot_only_users(a.map, set(filter(None, a.boot_objs.split(","))),
                                 set(filter(None, a.boot_entries.split(","))), a.objects)
    if bad:
        errors.append("boot-only code or data used by kept code (make it static, or move it out of the boot-only " "file):\n" + "\n".join(bad))
    init = data_init_size(a.exe)
    if init > a.data_copy:
        errors.append(f"the initialised .data is {init:#x} bytes, more than the quick-reboot copy holds "
                      f"({a.data_copy:#x}, KI_DATA_COPY_SIZE in src/arch/entry.S)")
    crt = constructor_bytes(a.exe)
    if crt:
        errors.append(f"static constructors ({crt} bytes of .CRT): the kernel never runs them, so those variables would stay zero; initialise them with "
                      "constants (no function calls)")
    call_errors, calls = title_call_errors(a.exe)
    errors += call_errors + crossing_errors(a.map)
    if errors:
        sys.exit("\n".join(errors))
    print(f"kernel layout: {count} boot-only symbols, none used by kept code; .data initialiser {init:#x} of "
          f"{a.data_copy:#x} bytes; title-start call at {calls[0]:#x}; DMA tables inside 64 KB regions")


if __name__ == "__main__":
    main()
