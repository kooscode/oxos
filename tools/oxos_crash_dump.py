#!/usr/bin/env python3
"""Read an OXOS crash dump (C:\\OXOS\\crash\\oxos_crash_dump_NNN.crash, spec/oxos_internal/53) on the PC.

usage: oxos_crash_dump.py info DUMP
       oxos_crash_dump.py core DUMP -o OUT.core
       oxos_crash_dump.py report DUMP --symbols SYMBOLS [--symbols MORE] [--source CHECKOUT] [--title-symbols ELF] [-o REPORT.txt]

info:   the header: the kernel, the crash's time, the bug check, the title, the processor, the threads and the images.
core:   an ELF core gdb opens: one PT_LOAD per range of virtual addresses the page tables at CR3 map to memory, one NT_PRSTATUS per thread (the crashing
        one first); then the gdb command line, with the kernel's symbols and each extension's.
report: what crashed and why, in words; the crashing thread's backtrace with source lines, arguments and local variables; the source around the crash; the
        registers; every thread's backtrace. SYMBOLS: the release's oxos_vX.Y.Z_debug_symbols.zip (or its folder), or a build folder of the kernel
        (build/kernel/release, with oxoskrnl.dwarf.elf); MORE: any folder with NAME.dwarf.elf (or NAME.xos) for extensions not in it. The kernel's symbols
        are chosen by the PE time stamp the dump records. CHECKOUT: the source the kernel was built from (a checkout of the release's tag) for the source
        lines. Needs gdb-multiarch (or --gdb PROGRAM).
"""
import argparse, json, os, re, shutil, struct, subprocess, sys, tempfile, time, zipfile

HEADER_SIZE = 0x4000
STATES = {1: "reserved (no dump)", 2: "writing (the dump was cut short)", 3: "complete"}
THREAD_STATES = ["new", "ready", "running", "standby", "ended", "waiting"]
REGISTERS = ["eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi", "eip", "eflags", "cs", "ss", "ds", "es", "fs", "gs"]
EXTENSION_LINK_BASE = 0x10000000  # the SDK's /BASE: an extension's symbols move by its load address less this
KERNEL_MODULES_BASE, KERNEL_MODULES_SPAN = 0xB0000000, 0x00400000  # spec/oxos_internal/43: mapped there while in use (§3)
# The bug checks OXOS raises (and those titles' code may), by code.
BUG_CHECKS = {0x0A: "IRQL_NOT_LESS_OR_EQUAL", 0x0C: "MAXIMUM_WAIT_OBJECTS_EXCEEDED", 0x0E: "a thread returned from its start routine",
              0x1E: "KMODE_EXCEPTION_NOT_HANDLED", 0x35: "NO_MORE_IRP_STACK_LOCATIONS", 0x44: "MULTIPLE_IRP_COMPLETE_REQUESTS",
              0x4E: "PFN_LIST_CORRUPT", 0x5E: "OBJECT_INITIALIZATION_FAILED", 0x7F: "UNEXPECTED_KERNEL_MODE_TRAP", 0xB8: "ATTEMPTED_SWITCH_FROM_DPC",
              0xC2: "BAD_POOL_CALLER", 0xE3: "a wait on the idle thread"}
EXCEPTIONS = {0xC0000005: "access violation", 0x80000003: "breakpoint", 0x80000004: "single step", 0xC000001D: "illegal instruction",
              0xC0000094: "integer division by zero", 0xC0000095: "integer overflow", 0xC0000096: "privileged instruction",
              0xC00000FD: "stack overflow", 0x80000002: "misaligned data"}


def read_header(data):
    if data[:8] != b"OXOSCRSH":
        sys.exit("not an OXOS crash dump (no OXOSCRSH at its start)")
    h = {}
    h["version"], h["state"], h["header_size"], h["memory_size"] = struct.unpack_from("<4I", data, 8)
    h["kernel"] = data[0x18:0x38].split(b"\0")[0].decode("latin-1")
    h["kernel_stamp"], h["kernel_sum"] = struct.unpack_from("<2I", data, 0x38)
    h["code"], *h["parameters"] = struct.unpack_from("<5I", data, 0x40)
    low, high = struct.unpack_from("<2I", data, 0x54)
    h["time"] = high << 32 | low
    h["title_id"] = struct.unpack_from("<I", data, 0x5C)[0]
    h["title_path"] = data[0x60:0xA0].split(b"\0")[0].decode("latin-1")
    h["cr0"], h["cr2"], h["cr3"], h["cr4"], h["irql"], h["current"], nthreads, nimages, h["context_kind"] = struct.unpack_from("<9I", data, 0xA0)
    h["context"] = list(struct.unpack_from("<16I", data, 0xC4))
    h["threads"] = []
    for i in range(min(nthreads, 64)):
        thread, state, priority = struct.unpack_from("<IIi", data, 0x200 + 76 * i)
        h["threads"].append({"thread": thread, "state": state, "priority": priority,
                             "registers": list(struct.unpack_from("<16I", data, 0x200 + 76 * i + 12))})
    h["images"] = []
    for i in range(min(nimages, 36)):
        name, base, size = struct.unpack_from("<16sII", data, 0x1600 + 24 * i)
        h["images"].append({"name": name.split(b"\0")[0].decode("latin-1"), "base": base, "size": size})
    return h


def filetime_text(value):
    if not value:
        return "unknown"
    seconds = value / 1e7 - 11644473600  # 100 ns since 1601
    return time.strftime("%Y-%m-%d %H:%M:%S", time.gmtime(seconds)) + " (the console's clock, UTC)"


def image_of(h, address):
    """'name+0xOFFSET' for an address inside one of the dump's images (or the kernel modules), else ''."""
    for i in h["images"]:
        if i["base"] <= address < i["base"] + i["size"]:
            return f"{i['name']}+{address - i['base']:#x}"
    if KERNEL_MODULES_BASE <= address < KERNEL_MODULES_BASE + KERNEL_MODULES_SPAN:
        return f"kernel_modules+{address - KERNEL_MODULES_BASE:#x}"
    return ""


def cause(h):
    """The crash in words: the bug check by name, and for an exception what it was and where."""
    code, p = h["code"], h["parameters"]
    name = BUG_CHECKS.get(code, "")
    text = f"bug check {code:#010x}" + (f" ({name})" if name else "")
    if code == 0x1E:
        what = EXCEPTIONS.get(p[0], f"exception {p[0]:#010x}")
        at = image_of(h, p[1])
        text += f": {what} at {p[1]:#010x}" + (f" ({at})" if at else "")
        if p[0] == 0xC0000005:
            access = {0: "a read of", 1: "a write to", 8: "running code at"}.get(p[2], "an access to")
            text += f", {access} {p[3]:#010x}"
    else:
        text += " (" + ", ".join(f"{x:#x}" for x in p) + ")"
    return text


def info(h):
    print(f"crash dump, format {h['version']}, {STATES.get(h['state'], h['state'])}; {h['memory_size'] >> 20} MB of memory")
    print(f"kernel: {h['kernel'] or '?'} (time stamp {h['kernel_stamp']:#010x}, checksum {h['kernel_sum']:#x})")
    print(f"crash: {filetime_text(h['time'])}")
    print(cause(h))
    print(f"title: {h['title_id']:08X} {h['title_path']}")
    print(f"cr0 {h['cr0']:#x} cr2 {h['cr2']:#x} cr3 {h['cr3']:#x} cr4 {h['cr4']:#x}, irql {h['irql']}")
    kind = {1: "the exception's frame (bug check 0x1E)", 2: "the bug check's own frame"}.get(h["context_kind"], "?")
    c = h["context"]
    print(f"crashing context ({kind}): eip {c[8]:#010x} esp {c[4]:#010x} ebp {c[5]:#010x}")
    print(f"threads ({len(h['threads'])}):")
    for t in h["threads"]:
        mark = " <- crashed" if t["thread"] == h["current"] else ""
        state = THREAD_STATES[t["state"]] if t["state"] < len(THREAD_STATES) else t["state"]
        print(f"  {t['thread']:#010x} {state:8s} priority {t['priority']:3d} eip {t['registers'][8]:#010x} esp {t['registers'][4]:#010x}{mark}")
    print(f"images ({len(h['images'])}):")
    for i in h["images"]:
        print(f"  {i['name']:16s} {i['base']:#010x} {i['size']:#x}")


def mapped_ranges(data, h):
    """(virtual, physical, length) of every range the page tables at CR3 map to memory, contiguous ranges merged."""
    memory = data[HEADER_SIZE:HEADER_SIZE + h["memory_size"]]
    size = len(memory)
    cr3 = h["cr3"] & ~0xFFF
    pages = []
    for i in range(1024):
        pde = struct.unpack_from("<I", memory, cr3 + 4 * i)[0] if cr3 + 4 * i + 4 <= size else 0
        if not pde & 1:
            continue
        if pde & 0x80:  # a 4 MB page
            for k in range(1024):
                pages.append(((i << 22) | (k << 12), (pde & 0xFFC00000) + (k << 12)))
            continue
        table = pde & ~0xFFF
        if table + 4096 > size:
            continue
        for k, pte in enumerate(struct.unpack_from("<1024I", memory, table)):
            if pte & 1:
                pages.append(((i << 22) | (k << 12), pte & ~0xFFF))
    ranges = []
    for va, pa in pages:
        if pa + 4096 > size:
            continue  # device registers, the flash: not memory
        if ranges and ranges[-1][0] + ranges[-1][2] == va and ranges[-1][1] + ranges[-1][2] == pa:
            ranges[-1][2] += 4096
        else:
            ranges.append([va, pa, 4096])
    return ranges


def prstatus(index, registers):
    """An i386 NT_PRSTATUS (Linux's elf_prstatus, 144 bytes): pr_pid = the thread's number, pr_reg in user_regs_struct's order."""
    eax, ecx, edx, ebx, esp, ebp, esi, edi, eip, eflags, cs, ss, ds, es, fs, gs = registers
    head = struct.pack("<3ih2xIIiiii", 0, 0, 0, 0, 0, 0, index, 0, 0, 0) + b"\0" * 32
    regs = struct.pack("<17I", ebx, ecx, edx, esi, edi, ebp, eax, ds, es, fs, gs, 0xFFFFFFFF, eip, cs, eflags, esp, ss)
    return head + regs + struct.pack("<i", 0)


def note(name, kind, desc):
    n = name + b"\0"
    pad = lambda b: b + b"\0" * (-len(b) % 4)
    return struct.pack("<3I", len(n), len(desc), kind) + pad(n) + pad(desc)


def write_core(data, h, out):
    """The ELF core; returns (mapped ranges, threads in the core's order: the crashing one first)."""
    if h["state"] == 1:
        sys.exit("this is the file kept ready for the next crash (C:\\OXOS\\crash\\oxos_next_crash_dump.reserved): no dump in it. The saved dumps are "
                 "oxos_crash_dump_YYYY-MM-DD_HH-MM-SS.crash, named after the crash's date and time (UTC)")
    if h["state"] != 3:
        sys.exit(f"the dump is not complete ({STATES.get(h['state'], h['state'])}: the console was turned off while it was saved)")
    ranges = mapped_ranges(data, h)
    threads = sorted(h["threads"], key=lambda t: t["thread"] != h["current"])
    notes = b"".join(note(b"CORE", 1, prstatus(i + 1, t["registers"])) for i, t in enumerate(threads))
    phnum = 1 + len(ranges)
    notes_offset = 52 + 32 * phnum
    memory_offset = (notes_offset + len(notes) + 4095) & ~4095
    headers = struct.pack("<16sHHIIIIIHHHHHH", b"\x7fELF\x01\x01\x01" + b"\0" * 9, 4, 3, 1, 0, 52, 0, 0, 52, 32, phnum, 40, 0, 0)
    headers += struct.pack("<8I", 4, notes_offset, 0, 0, len(notes), 0, 0, 4)  # PT_NOTE
    for va, pa, length in ranges:
        headers += struct.pack("<8I", 1, memory_offset + pa, va, pa, length, length, 7, 4096)  # PT_LOAD, rwx
    with open(out, "wb") as f:
        f.write(headers)
        f.write(notes)
        f.write(b"\0" * (memory_offset - notes_offset - len(notes)))
        f.write(data[HEADER_SIZE:HEADER_SIZE + h["memory_size"]])
    return ranges, threads


def core(data, h, out):
    ranges, threads = write_core(data, h, out)
    print(f"{out}: {len(ranges)} mapped ranges, {len(threads)} threads")
    extensions = [i for i in h["images"] if i["name"] not in ("oxoskrnl", "title")]
    adds = " ".join(f"-ex \"add-symbol-file OXOS/extensions/{i['name']}.xos -o {(i['base'] - EXTENSION_LINK_BASE) & 0xFFFFFFFF:#x}\"" for i in extensions)
    print("gdb:")
    print(f"  gdb-multiarch -ex \"set osabi GNU/Linux\" OXOS/bios/debugger_symbols/oxoskrnl_vX.Y.Z.elf -ex \"core-file {out}\" {adds} -ex \"bt\"")
    print(f"  (the .elf of this kernel: time stamp {h['kernel_stamp']:#010x}; `info threads` lists the threads, `thread N` switches;")
    print("   source lines and variables: oxos_crash_dump.py report with the release's debug symbols zip)")


# --- report


def pe_stamp(path):
    data = open(path, "rb").read(4096)
    nt = struct.unpack_from("<I", data, 0x3C)[0]
    return struct.unpack_from("<I", data, nt + 8)[0]


def symbol_folders(paths, work):
    """Every folder the --symbols paths hold (a zip unpacked into work), each with its subfolders."""
    folders = []
    for n, path in enumerate(paths):
        if zipfile.is_zipfile(path):
            target = os.path.join(work, f"symbols{n}")
            with zipfile.ZipFile(path) as z:
                z.extractall(target)
            path = target
        if not os.path.isdir(path):
            sys.exit(f"--symbols {path}: not a zip or a folder")
        for root, dirs, _ in os.walk(path):
            folders.append(root)
            if root[len(path):].count(os.sep) >= 3:
                dirs.clear()
    return folders


def find_kernel(folders, stamp):
    """The folder with this kernel's oxoskrnl.dwarf.elf: from a symbols zip's manifest, or a build folder whose oxoskrnl.exe has the time stamp."""
    seen = []
    for folder in folders:
        manifest = os.path.join(folder, "symbols.json")
        if os.path.exists(manifest):
            m = json.load(open(manifest))
            seen += [f"{k['image']} {k['time_stamp']}" for k in m["kernels"]]
            same = [k for k in m["kernels"] if int(k["time_stamp"], 16) == stamp]  # images that differ only before the kernel share it (the 1.6's)
            if same:
                return os.path.join(folder, same[0]["folder"]), " = ".join(k["image"] for k in same), m.get("source_root", "/oxos")
        exe, elf = os.path.join(folder, "oxoskrnl.exe"), os.path.join(folder, "oxoskrnl.dwarf.elf")
        if os.path.exists(exe) and os.path.exists(elf):
            seen.append(f"{folder} {pe_stamp(exe):#010x}")
            if pe_stamp(exe) == stamp:
                return folder, os.path.basename(folder.rstrip(os.sep)), "/oxos"
    sys.exit(f"no symbols for this dump's kernel (time stamp {stamp:#010x}); the symbols given are for:\n  " + "\n  ".join(seen or ["nothing"]))


def find_file(folders, name):
    for folder in folders:
        path = os.path.join(folder, name)
        if os.path.exists(path):
            return path
    return None


def run_gdb(gdb, script, timeout=600):
    out = subprocess.run([gdb, "-batch", "-nx", "-x", script], capture_output=True, text=True, timeout=timeout)
    return [l for l in out.stdout.splitlines() if not l.startswith(("warning: ", "Reading symbols", "add symbol table", "[New LWP", "(y or n)"))]


def report(data, h, a):
    gdb = a.gdb or shutil.which("gdb-multiarch") or shutil.which("gdb")
    if not gdb:
        sys.exit("report needs gdb-multiarch (or --gdb PROGRAM)")
    work = tempfile.mkdtemp(prefix="oxos-crash-")
    try:
        folders = symbol_folders(a.symbols, work)
        kernel_folder, kernel_image, source_root = find_kernel(folders, h["kernel_stamp"])
        core_path = os.path.join(work, "dump.core")
        _, threads = write_core(data, h, core_path)
        loaded, missing = [f"oxoskrnl: {kernel_image}"], []
        script = ["set pagination off", "set width 0", "set height 0", "set confirm off", "set osabi GNU/Linux", "set print frame-arguments all",
                  f"file {os.path.join(kernel_folder, 'oxoskrnl.dwarf.elf')}", f"core-file {core_path}"]
        modules = os.path.join(kernel_folder, "kernel_modules.dwarf.elf")
        if os.path.exists(modules):
            script.append(f"add-symbol-file {modules}")
        for image in h["images"]:
            if image["name"] in ("oxoskrnl", "title"):
                continue
            path = find_file(folders, f"{image['name']}.dwarf.elf") or find_file(folders, f"{image['name']}.xos")
            if path:
                script.append(f"add-symbol-file {path} -o {(image['base'] - EXTENSION_LINK_BASE) & 0xFFFFFFFF:#x}")
                loaded.append(f"{image['name']}: {os.path.basename(path)}")
            else:
                missing.append(image["name"])
        if a.title_symbols:
            script.append(f"add-symbol-file {a.title_symbols}")
            loaded.append(f"title: {os.path.basename(a.title_symbols)}")
        if a.source:
            script.append(f"set substitute-path {source_root} {os.path.abspath(a.source)}")
        script += ["thread 1", "echo @@CRASHING\\n", "bt full", "echo @@SOURCE\\n", "frame 0", "list", "echo @@INSTRUCTIONS\\n", "x/6i $pc",
                   "echo @@REGISTERS\\n", "info registers", "echo @@THREADS\\n", "thread apply all bt"]
        script_path = os.path.join(work, "report.gdb")
        open(script_path, "w").write("\n".join(script) + "\n")
        lines = run_gdb(gdb, script_path)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    sections, current = {}, None
    for line in lines:
        if line.startswith("@@"):
            current = line[2:]
            sections[current] = []
        elif current:
            sections[current].append(line)
    # Addresses gdb could not name: which image and how far into it.
    annotate = lambda l: re.sub(r"(0x[0-9a-f]{8}) in \?\? \(\)", lambda m: m.group(0) + (f"  [{image_of(h, int(m.group(1), 16))}]"
                                                                                        if image_of(h, int(m.group(1), 16)) else ""), l)
    thread_names = {i + 1: t for i, t in enumerate(threads)}
    out = []
    out.append(f"OXOS crash report: {os.path.basename(a.dump)}")
    out.append(f"  kernel     {h['kernel'] or '?'} ({kernel_image}, time stamp {h['kernel_stamp']:#010x})")
    out.append(f"  crashed    {filetime_text(h['time'])}")
    out.append(f"  title      {h['title_id']:08X} {h['title_path']}")
    out.append(f"  cause      {cause(h)}")
    out.append(f"  context    {'the exception frame' if h['context_kind'] == 1 else 'the bug check call'}: eip {h['context'][8]:#010x}"
               f" [{image_of(h, h['context'][8]) or '?'}], cr2 {h['cr2']:#010x}, irql {h['irql']}")
    out.append("  symbols    " + "; ".join(loaded) + (f"; none for {', '.join(missing)}" if missing else ""))
    out.append("")
    out.append(f"== The crashing thread ({h['current']:#010x}): every frame with its arguments and local variables")
    out += [annotate(l) for l in sections.get("CRASHING", []) if not l.startswith("[Switching to thread")]
    if sections.get("SOURCE"):
        out.append("")
        out.append("== The source at the crash" + ("" if a.source else " (--source CHECKOUT shows the lines)"))
        out += sections["SOURCE"]
    out.append("")
    out.append("== The instructions from the crash")
    out += sections.get("INSTRUCTIONS", [])
    out.append("")
    out.append("== The registers at the crash")
    out += sections.get("REGISTERS", [])
    out.append("")
    out.append("== Every thread")
    for l in sections.get("THREADS", []):
        m = re.match(r"Thread (\d+) \(LWP \d+\)", l)
        if m and int(m.group(1)) in thread_names:
            t = thread_names[int(m.group(1))]
            state = THREAD_STATES[t["state"]] if t["state"] < len(THREAD_STATES) else t["state"]
            l = f"Thread {m.group(1)}: KTHREAD {t['thread']:#010x}, {state}, priority {t['priority']}" + ("  <- crashed" if t["thread"] == h["current"] else "")
        out.append(annotate(l))
    text = "\n".join(out) + "\n"
    if a.output:
        open(a.output, "w").write(text)
        print(f"{a.output}: {len(out)} lines")
    else:
        sys.stdout.write(text)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter,
                                 epilog=__doc__.split("\n\n", 1)[1])
    ap.add_argument("command", choices=["info", "core", "report"])
    ap.add_argument("dump")
    ap.add_argument("-o", "--output", help="core: the core file; report: the report's file (default: printed)")
    ap.add_argument("--symbols", action="append", default=[], help="report: a debug symbols zip or folder, a kernel build folder (repeatable)")
    ap.add_argument("--source", help="report: the source checkout the kernel was built from (the release's tag)")
    ap.add_argument("--title-symbols", help="report: the title's own symbols (an ELF with its addresses)")
    ap.add_argument("--gdb", help="report: the gdb to run (default gdb-multiarch)")
    a = ap.parse_args()
    data = open(a.dump, "rb").read()
    h = read_header(data)
    if a.command == "info":
        info(h)
    elif a.command == "core":
        if not a.output:
            sys.exit("core needs -o OUT.core")
        core(data, h, a.output)
    else:
        if not a.symbols:
            sys.exit("report needs --symbols (the release's debug symbols zip, or a kernel build folder)")
        report(data, h, a)


if __name__ == "__main__":
    main()
