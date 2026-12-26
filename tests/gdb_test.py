#!/usr/bin/env python3
r"""GDB stub test (spec/oxos_internal/51): drives the stub over xemu's serial port with the gdb remote protocol, as gdb does (no gdb needed), with the gdb
test title (tests/gdb_test_title) on a disc. Two ways in:
  - a GDB=1 GDB_WAIT=1 kernel, whose own stub waits for gdb at the boot (make test_gdb);
  - with --extension: a release kernel with oxos_gdb.xos enabled on the disk (C:\OXOS\oxos_extensions.ini, and its oxos_gdb.ini with wait_for_gdb = yes),
    which waits for gdb at the title's start (make test_gdb_extension).

Checks, in order (the boot stop's checks 1-3 only with a GDB_WAIT=1 kernel; the extension's start replaces them):
  1. the boot stop: the kernel waits for gdb ('?' answers SIGTRAP in the stub's WaitForDebugger, called by InitGdbStub); registers ('g'), kernel memory
     ('m'), qSupported; the title's low addresses still map the kernel's own pages there
  2. a title breakpoint set at that stop (`monitor title CdRom0`, then Z0 at StepGdbTest) waits for the title: the kernel page it maps now is left alone
     (an int3 put there once hung the console's boot)
  3. Ctrl-C: the running kernel stops (SIGINT)
  1x. (extension) the title's start: the extension announces the wait on the serial port and '?' answers SIGTRAP; registers, kernel memory, qSupported;
      Ctrl-C while the title starts stops it (SIGINT); then the title breakpoint (Z0 at StepGdbTest) goes in at once (the title is there)
  4. the title breakpoint is hit once the title runs; the float registers ('p', 'P') from the thread's save area (no float instruction yet)
  5. the thread list has the idle thread and the title's; a function called from the debugger (gdb `call`: arguments below the stack pointer, esp
     moved) returns its value and the title goes on; a single step moves eip
  5a. memory search on the console (qSearch:memory, gdb's `find`) finds the XBE header at the title's base and the counter's value at its address, and nothing
      in a range without it; the library list (qXfer:libraries:read) names the kernel (oxoskrnl.elf; with --extension also oxos_gdb.xos), and the title once
      `monitor symbols main.exe` names its file, at its first section; `monitor info` answers oxos_gdb's status line (a GDB=1 kernel: that it has none);
      `monitor display` answers the frame buffer on screen in its one-line form, its first pixels readable at 0xF0000000 + its address;
      watchpoints in pieces: an unaligned one takes three debug registers, one too long for the four is refused
  5r. what the title does on request, within one round: its call of the kernel's breakpoint export (DbgBreakPoint) stops in gdb and goes on (the kernel's
      debugger flags show a debugger while gdb is attached); with `monitor firstchance on` an access violation the title handles itself stops at its
      instruction first, 'c' runs it again, 'C0b' hands it to the title's handler, and with it off there is no stop; a breakpoint set in a section that
      is not loaded goes in when the title loads the section, and again after the title unloaded and loaded it
  With --overflow, a session of its own that ends after step 4: the title uses up its stack (the console's double fault); the stop comes as SIGSEGV
  with eip in the title's function and the stack pointer at the stack's end, registers and memory can still be read, and nothing resumes from it.
  5b. vRun with no path starts the title again: the stop reply comes at once, and after 'c' a library stop (T05 library:) as the console comes back with
      the title; then the title breakpoint, set again, is hit in the new launch (gdb follows the console from one title into the next)
  5c. (--network) gdb gone without a detach: the title runs on, its debug text read with OXOS-LOG?; CPU samples (`monitor sample start` before gdb
      went) read with OXOS-SAMPLES?, sampling restarted with fewer stack words and without the idle thread, then stopped, with OXOS-SAMPLE
  6. a write watchpoint (Z2 on GdbTestCounter) stops with its address
  7. the title's access violation stops as SIGSEGV in main; its DbgPrint lines came as O packets while it ran; the float registers from the processor
  8. after detaching, the bug check ends in the stub: '?' answers SIGABRT in WaitAfterBugCheck (attach after a crash)
  9. the kernel's code is unchanged at the end: KeInsertQueueDpc (and, with a GDB_WAIT=1 kernel, the kernel page under the title's breakpoint address)

usage: gdb_test.py --bios BIOS --map oxoskrnl.map --title DIR --hdd HDD [--extension oxos_gdb.xos] [--bridge] [--mcpx-rom MCPX] [--xemu PATH]
DIR is the gdb test title's XODK debug build folder: xbox/default.xbe and bin/main.exe (with its symbol table). --bridge goes through
tools/gdb_bridge.py, as gdb on the Modxo rig does (console.py log --gdb): the bridge passes gdb's bytes on only once the stub has said it is ready.
"""
import argparse, collections, os, re, shutil, socket, struct, subprocess, sys, tempfile, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import mkxiso  # noqa: E402
from qcow2 import Qcow2  # noqa: E402
from fatx import FATXWriter  # noqa: E402
import gdb_bridge  # noqa: E402  (RspSplitter: the serial stream's log text and packets)
from controller_test import xemu_env  # noqa: E402  (no window: SDL's offscreen driver)
from virtual_gamepad import XEMU_NO_PAD_BINDING  # noqa: E402

KERNEL_BASE = 0x80000000  # the kernel's image is at 0x80010000 and up; at boot the low addresses map the same pages


def map_symbol(path, name):
    """A symbol's address from the kernel's linker map (the decorated name as the map lists it; a name ending in '*' matches any name it starts, for
    functions in an anonymous namespace)."""
    for line in open(path):
        fields = line.split()
        if len(fields) >= 3 and (fields[1] == name or (name.endswith("*") and fields[1].startswith(name[:-1]))):
            return int(fields[2], 16)
    sys.exit(f"  [FAIL] {name} is not in {path}\nRESULT: FAIL")


def title_symbols(exe, work):
    """The title's C symbols (name without the leading underscore -> address), from main.exe's symbol table (objcopy to ELF, then nm)."""
    elf = os.path.join(work, "main.elf")
    subprocess.run(["objcopy", "-O", "elf32-i386", exe, elf], check=True, timeout=60)
    out = subprocess.run(["nm", elf], capture_output=True, text=True, check=True, timeout=60).stdout
    symbols = {}
    for line in out.splitlines():
        fields = line.split()
        if len(fields) == 3 and fields[2].startswith("_"):
            symbols[fields[2][1:]] = int(fields[0], 16)
    return symbols


def first_section(exe):
    """The lowest section address of a PE file (where gdb relocates it from)."""
    out = subprocess.run(["objdump", "-h", exe], capture_output=True, text=True, check=True, timeout=60).stdout
    return min(int(f[3], 16) for f in (line.split() for line in out.splitlines()) if len(f) >= 7 and f[0].isdigit())


def text_range(exe):
    """A PE file's .text section: its start and end addresses."""
    out = subprocess.run(["objdump", "-h", exe], capture_output=True, text=True, check=True, timeout=60).stdout
    for f in (line.split() for line in out.splitlines()):
        if len(f) >= 7 and f[0].isdigit() and f[1] == ".text":
            return int(f[3], 16), int(f[3], 16) + int(f[2], 16)
    sys.exit(f"  [FAIL] {exe} has no .text\nRESULT: FAIL")


def without_preload(xbe, name):
    """The XBE with its section `name` marked as not preloaded (flag 2 off in its section header): the kernel then loads it only when the title asks for
    it (XeLoadSection)."""
    data = bytearray(xbe)
    base, count, headers = (struct.unpack_from("<I", data, at)[0] for at in (0x104, 0x11C, 0x120))
    for header in range(headers - base, headers - base + count * 0x38, 0x38):
        name_at = struct.unpack_from("<I", data, header + 0x14)[0] - base
        if data[name_at:name_at + len(name) + 1] == name.encode() + b"\0":
            struct.pack_into("<I", data, header, struct.unpack_from("<I", data, header)[0] & ~2)
            return bytes(data)
    sys.exit(f"  [FAIL] the title has no section {name}\nRESULT: FAIL")


def request_checks(stub, kernel_map, title, report):
    """5r: what the title does on request (GdbTestRequest), each followed by the title's stop in NoteGdbTestRequestServed."""
    request, served_count, served, fault_at, on_demand = (title[n] for n in ("GdbTestRequest", "GdbTestRequestsServed", "NoteGdbTestRequestServed",
                                                                             "GdbTestFaultAt", "GdbTestOnDemand"))
    break_point = map_symbol(kernel_map, "_DbgBreakPoint@0")
    flags = [map_symbol(kernel_map, n) for n in ("_KdDebuggerEnabled", "_KdDebuggerNotPresent")]

    def ask(number):
        stub.command(b"M%x,4:%s" % (request, number.to_bytes(4, "little").hex().encode()))

    def resume(packet=b"c"):
        stub.send(packet)
        return stub.reply(30)

    def is_served(stop, before):
        """The stop is the breakpoint at NoteGdbTestRequestServed's start, with `before` requests counted so far."""
        done = stub.memory(served_count, 4)
        return b"swbreak" in stop and stop_eip(stop) == served and done == before.to_bytes(4, "little")

    def step_off(address):
        """Past the breakpoint the title is stopped at, as gdb does it: out, one step, in again."""
        stub.command(b"z0,%x,1" % address)
        stub.command(b"s")
        stub.command(b"Z0,%x,1" % address)

    def monitor(command):
        return stub.command(b"qRcmd," + command.hex().encode())

    stub.command(b"Z0,%x,1" % served)
    shown = [stub.memory(flag, 1) for flag in flags]
    report("the kernel's debugger flags while gdb is attached: KdDebuggerEnabled 1, KdDebuggerNotPresent 0", shown == [b"\x01", b"\x00"], repr(shown))

    # The breakpoint export: the stop is in the kernel's DbgBreakPoint, just after its int3, with no breakpoint of gdb's there.
    ask(1)
    stop = resume()
    eip = stop_eip(stop)
    report("DbgBreakPoint called by the title stops in gdb (SIGTRAP in the kernel's export)", stop.startswith(b"T05") and b"swbreak" not in stop
           and eip is not None and break_point < eip <= break_point + 0x20, f"{stop[:40]!r}, eip {eip and hex(eip)}, DbgBreakPoint {break_point:#x}")
    stop = resume()
    report("... and the title goes on after it", is_served(stop, 0), stop[:60].decode(errors="replace"))
    step_off(served)

    # First-chance stops: the title's own handler would take the access violation at GdbTestFaultAt.
    answer = monitor(b"firstchance on")
    ask(2)
    stop = resume()
    report("monitor firstchance on: an access violation the title handles stops at its instruction first (SIGSEGV)", answer == b"OK"
           and stop.startswith(b"T0b") and stop_eip(stop) == fault_at, f"{answer!r} {stop[:40]!r}, eip {stop_eip(stop) and hex(stop_eip(stop))}")
    stop = resume()
    report("... 'c' runs the instruction again: the same stop", stop.startswith(b"T0b") and stop_eip(stop) == fault_at, stop[:40].decode(errors="replace"))
    stop = resume(b"C0b")
    report("... 'C0b' hands it to the title's handler: the title goes on", is_served(stop, 1), stop[:60].decode(errors="replace"))
    step_off(served)
    answer = monitor(b"firstchance off")
    ask(2)
    stop = resume()
    report("monitor firstchance off: the handled access violation does not stop", answer == b"OK" and is_served(stop, 2),
           f"{answer!r} {stop[:60]!r}")
    step_off(served)

    # A section loaded on demand: the breakpoint waits for its pages, goes in at XeLoadSection, comes out at XeUnloadSection and goes in again.
    absent = stub.memory(on_demand, 1)
    answer = stub.command(b"Z0,%x,1" % on_demand)
    report("a section that is not preloaded: no memory there yet, a breakpoint in it is taken", absent is None and answer == b"OK",
           f"{absent!r} {answer!r}")
    ask(3)
    stop = resume()
    report("... and is hit at the first call after the title loaded the section", b"swbreak" in stop and stop_eip(stop) == on_demand,
           f"{stop[:60]!r}, eip {stop_eip(stop) and hex(stop_eip(stop))}")
    step_off(on_demand)
    stop = resume()
    report("... and again after the title unloaded and loaded it", b"swbreak" in stop and stop_eip(stop) == on_demand,
           f"{stop[:60]!r}, eip {stop_eip(stop) and hex(stop_eip(stop))}")
    step_off(on_demand)
    stop = resume()
    report("... and the title goes on after it", is_served(stop, 3), stop[:60].decode(errors="replace"))
    stub.command(b"z0,%x,1" % on_demand)
    stub.command(b"z0,%x,1" % served)


def overflow_checks(stub, title, step, report):
    """--overflow: the title calls itself until its stack is used up. The double fault stops in gdb where it happened; the console halts after it."""
    request, overflow = title["GdbTestRequest"], title["GdbTestOverflow"]
    stub.command(b"z0,%x,1" % step)  # the title is stopped at this breakpoint: out, so that it goes on
    stub.command(b"M%x,4:%s" % (request, (4).to_bytes(4, "little").hex().encode()))
    stub.send(b"c")
    stop = stub.reply(60)
    eip = stop_eip(stop)
    report("a stack used up (a double fault) stops in gdb: SIGSEGV in the title's function", stop.startswith(b"T0b") and eip is not None
           and overflow <= eip < overflow + 0x80, f"{stop[:60]!r}, eip {eip and hex(eip)}, GdbTestOverflow {overflow:#x}")
    registers = stub.command(b"g")
    esp = int.from_bytes(bytes.fromhex(registers[32:40].decode()), "little") if len(registers) >= 40 else 0
    below, above = stub.memory(esp - 0x10, 4), stub.memory((esp | 0xFFF) + 1, 4)
    report("its stack pointer is at the stack's end: the page below it is not there, the page above it is",
           esp != 0 and above is not None and (below is None or stub.memory((esp & ~0xFFF) - 4, 4) is None), f"esp {esp:#x}, below {below!r}, above {above!r}")
    code = stub.memory(overflow, 4)
    report("memory can still be read at that stop", code is not None and len(code) == 4, repr(code))


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


class Stub:
    """gdb's side of the remote protocol over xemu's serial port (a TCP server): log lines and O packets are collected, other packets are replies."""

    def __init__(self, port, log_file=None, network=False):
        self.lines = []    # the kernel's log lines, from text and from O packets
        self.log_file = log_file  # through gdb_bridge.py: the bridge's log (it keeps the serial port's text lines to itself)
        self.replies = []  # packet bodies from the stub, other than O packets
        self.splitter = gdb_bridge.RspSplitter(self.lines.append, self._packet, lambda ack: None)
        self.network = network
        # Over the network, xemu's port forward accepts at once and closes again while nothing listens on the console: connect until a connection stays.
        deadline = time.time() + (120 if network else 30)
        while True:
            try:
                self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
                if network:
                    self.sock.settimeout(1)
                    try:
                        data = self.sock.recv(65536)
                        if not data:
                            raise ConnectionError("not listening yet")
                        self.splitter.feed(data)
                    except socket.timeout:
                        pass
                break
            except OSError:
                if time.time() > deadline:
                    raise
                time.sleep(0.5)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def _packet(self, packet):
        self.sock.sendall(b"+")
        body = packet[1:-3]
        if body[:1] == b"O" and len(body) > 1 and re.fullmatch(rb"([0-9a-f]{2})+", body[1:]):
            return  # console output (RspSplitter gave its lines to self.lines)
        self.replies.append(body)

    def read(self, seconds):
        """Takes what the serial port sends within `seconds`."""
        self.sock.settimeout(seconds)
        try:
            data = self.sock.recv(65536)
        except socket.timeout:
            return
        if not data:
            raise ConnectionError("xemu closed the serial port")
        self.splitter.feed(data)

    def send(self, body):
        self.sock.sendall(b"$" + body + b"#%02x" % (sum(body) & 0xFF))

    def reply(self, timeout):
        deadline = time.time() + timeout
        while not self.replies:
            if time.time() > deadline:
                raise TimeoutError("no reply from the stub within %d s" % timeout)
            self.read(0.2)
        return self.replies.pop(0)

    def command(self, body, timeout=10):
        self.send(body)
        return self.reply(timeout)

    def bridge_lines(self):
        try:
            return open(self.log_file, errors="replace").read().splitlines() if self.log_file else []
        except OSError:
            return []

    def wait_line(self, text, timeout):
        deadline = time.time() + timeout
        while not any(text in line for line in self.lines + self.bridge_lines()):
            if time.time() > deadline:
                raise TimeoutError("no %r line within %d s" % (text, timeout))
            self.read(0.2)

    def memory(self, address, length):
        data = self.command(b"m%x,%x" % (address, length))
        return bytes.fromhex(data.decode()) if re.fullmatch(rb"([0-9a-f]{2})+", data) else None


def read_extension_entry(stub, kernel_map, name):
    """The extension list's entry called name (OXOS_EXTENSION_INFO, 208 bytes: Name at 4, Version at 100, StatusText at 144), read from the kernel's
    ExtensionList through gdb; None when there is no list or no such entry."""
    pointer = stub.memory(map_symbol(kernel_map, "?ExtensionList@extensions@xk@@3PAUXK_EXTENSION_LIST@@A"), 4)
    count = pointer and int.from_bytes(pointer, "little") and stub.memory(int.from_bytes(pointer, "little"), 4)
    if not count:
        return None
    for i in range(min(int.from_bytes(count, "little"), 32)):
        entry = stub.memory(int.from_bytes(pointer, "little") + 4 + i * 208, 208)
        if entry and entry[4:36].split(b"\0")[0].decode(errors="replace") == name:
            return entry
    return None


def read_extension_status(stub, kernel_map, name):
    """The status line of the extension list's entry called name (OXOS_EXTENSION_INFO, StatusText at 144), read from the kernel's ExtensionList through
    gdb; None when there is no list or no such entry."""
    entry = read_extension_entry(stub, kernel_map, name)
    return entry[144:208].split(b"\0")[0].decode(errors="replace") if entry else None


def stop_eip(reply):
    """eip (register 08) from a stop reply's expedited registers."""
    m = re.search(rb"(?:^T..|;)08:([0-9a-f]{8})", reply)
    return int.from_bytes(bytes.fromhex(m.group(1).decode()), "little") if m else None


def continue_to_stop(stub, timeout):
    """'c', and the next stop that is not a library stop (gdb goes on after one by itself)."""
    stub.send(b"c")
    stop = stub.reply(timeout)
    while b"library:" in stop:
        stub.send(b"c")
        stop = stub.reply(timeout)
    return stop


def read_libraries(stub):
    """The library list's XML, read in pieces as gdb reads it."""
    data, offset = b"", 0
    while True:
        piece = stub.command(b"qXfer:libraries:read::%x,200" % offset)
        if not piece or piece[:1] not in (b"m", b"l"):
            return data + piece
        data += piece[1:]
        offset += len(piece) - 1
        if piece[:1] == b"l":
            return data


def float_checks(stub, where, report):
    """The float registers through 'p' and 'P' (gdb's i386 numbers: 0x27 xmm7, 0x28 mxcsr): mxcsr with every exception masked, and xmm7 written, read
    back and restored."""
    mxcsr = stub.command(b"p28")
    ok = re.fullmatch(rb"[0-9a-f]{8}", mxcsr) is not None and int.from_bytes(bytes.fromhex(mxcsr.decode()), "little") & 0x1F80 == 0x1F80
    report(f"{where}: mxcsr ('p')", ok, mxcsr.decode(errors="replace"))
    original = stub.command(b"p27")
    pattern = bytes(range(0x10, 0x20)).hex().encode()
    wrote = stub.command(b"P27=" + pattern)
    back = stub.command(b"p27")
    restored = stub.command(b"P27=" + original) if re.fullmatch(rb"[0-9a-f]{32}", original) else b"(not read)"
    report(f"{where}: xmm7 written and read back ('P', 'p')", wrote == b"OK" and back == pattern and restored == b"OK",
           f"{original!r} {wrote!r} {back!r} {restored!r}")


def boot_stop_checks(stub, kernel_map, step, report):
    """Checks 1-3 (a GDB_WAIT=1 kernel): the boot stop, a title breakpoint set there, Ctrl-C while the kernel boots. The kernel's code there (KeInsertQueueDpc
    and the page under the title's breakpoint address), for check 9."""
    init_stub = map_symbol(kernel_map, "?WaitForDebugger@gdb_stub@oxos@@YAXPBD@Z")
    insert_dpc = map_symbol(kernel_map, "_KeInsertQueueDpc@12")
    alias = KERNEL_BASE + step  # the kernel page the title's breakpoint address maps at boot
    # 1. The boot stop.
    stub.wait_line("gdb: waiting for gdb", 60)
    stop = stub.command(b"?")
    eip = stop_eip(stop)
    report("boot stop: SIGTRAP in WaitForDebugger", stop.startswith(b"T05") and eip is not None and init_stub <= eip < init_stub + 0x400,
           f"{stop[:40]!r}, eip {eip and hex(eip)}")
    supported = stub.command(b"qSupported:swbreak+;hwbreak+")
    report("qSupported", b"PacketSize=" in supported, supported.decode(errors="replace"))
    registers = stub.command(b"g")
    report("registers ('g')", len(registers) >= 128 and int.from_bytes(bytes.fromhex(registers[64:72].decode()), "little") == eip,
           f"{len(registers)} hex digits")
    dpc_code = stub.memory(insert_dpc, 64)
    alias_code = stub.memory(alias, 16)
    report("kernel memory ('m')", dpc_code is not None and alias_code is not None and len(dpc_code) == 64)
    # At this stop the low addresses still map the kernel's pages: what gdb reads at the title's address is the kernel's code. A breakpoint gdb sets
    # now must wait for the title, or its int3 goes into the kernel.
    low_code = stub.memory(step, 16)
    report("at the boot the title's addresses map the kernel (what the next checks guard)", low_code is not None and low_code == alias_code,
           "not mapped" if low_code is None else "other bytes")

    # 2. A title breakpoint set at the boot stop, before the title is there, as gdb does when it connects.
    answer = stub.command(b"qRcmd," + b"title CdRom0".hex().encode())
    report("monitor title CdRom0", answer == b"OK", answer.decode(errors="replace"))
    answer = stub.command(b"Z0,%x,1" % step)
    report("title breakpoint set at the boot (Z0, pending)", answer == b"OK", answer.decode(errors="replace"))
    report("kernel page under the title's breakpoint address left alone", stub.memory(alias, 16) == alias_code)

    # 3. Ctrl-C while the kernel boots.
    stub.send(b"c")
    stub.read(1.0)
    stub.sock.sendall(b"\x03")
    stop = stub.reply(5)
    report("Ctrl-C: SIGINT", stop.startswith(b"T02"), stop[:40].decode(errors="replace"))
    return {insert_dpc: dpc_code, alias: alias_code}


def extension_start_checks(stub, kernel_map, step, report):
    """Check 1x (oxos_gdb.xos with wait_for_gdb = yes): the title's start, Ctrl-C while the title runs, the title breakpoint set. The kernel's code
    (KeInsertQueueDpc), for check 9."""
    insert_dpc = map_symbol(kernel_map, "_KeInsertQueueDpc@12")
    if stub.network:  # the announcement went out before gdb connected: ask the stub instead (it answers once the title waits)
        stop = stub.command(b"?", 90)
    else:
        stub.wait_line("gdb: waiting for gdb at the title's start", 90)
        stop = stub.command(b"?")
    report("the title's start: SIGTRAP", stop.startswith(b"T05") and stop_eip(stop) is not None, stop[:40].decode(errors="replace"))
    supported = stub.command(b"qSupported:swbreak+;hwbreak+")
    report("qSupported", b"PacketSize=" in supported, supported.decode(errors="replace"))
    registers = stub.command(b"g")
    report("registers ('g')", len(registers) >= 128 and int.from_bytes(bytes.fromhex(registers[64:72].decode()), "little") == stop_eip(stop),
           f"{len(registers)} hex digits")
    dpc_code = stub.memory(insert_dpc, 64)
    report("kernel memory ('m')", dpc_code is not None and len(dpc_code) == 64)
    title_code = stub.memory(step, 16)
    report("the title's memory ('m')", title_code is not None and len(title_code) == 16)

    # Ctrl-C while the title starts: well before its fourth round (100 ms apart), whose access violation check 7 wants.
    stub.send(b"c")
    stub.read(0.05)
    stub.sock.sendall(b"\x03")
    stop = stub.reply(5)
    report("Ctrl-C: SIGINT", stop.startswith(b"T02"), stop[:40].decode(errors="replace"))
    answer = stub.command(b"Z0,%x,1" % step)
    report("title breakpoint set (Z0)", answer == b"OK", answer.decode(errors="replace"))
    return {insert_dpc: dpc_code}


def discovery_query(port, query):
    """The debugger's answer to `query` through xemu's UDP forward to its discovery port, or "" (spec/oxos_internal/52 §4.5)."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(1.0)
    try:
        for _ in range(10):
            s.sendto(query, ("127.0.0.1", port))
            try:
                return s.recvfrom(512)[0].decode("ascii", "replace")
            except socket.timeout:
                continue
    finally:
        s.close()
    return ""


def discover(port):
    """The debugger's answer to "OXOS-GDB?" through xemu's UDP forward to its discovery port, or "" (spec/oxos_internal/52 §4.5)."""
    return discovery_query(port, b"OXOS-GDB?")


def discovery_datagram(port, query):
    """One raw reply datagram to `query` from the debugger's discovery port, or b"" on timeout (spec/oxos_internal/52 §4.10)."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(0.5)
    try:
        for _ in range(6):
            s.sendto(query, ("127.0.0.1", port))
            try:
                return s.recvfrom(2048)[0]
            except socket.timeout:
                continue
    finally:
        s.close()
    return b""


def memory_read(port, address, length=1):
    """Reads memory with "OXOS-MEM? ADDRESS LENGTH" on the discovery port (spec/oxos_internal/52 §4.10): the header text and (at, len, tsc, bytes), or
    (header text, None) when the answer is not a valid read."""
    answer = discovery_datagram(port, b"OXOS-MEM? %x %d" % (address, length))
    header, newline, data = answer.partition(b"\n")
    m = re.fullmatch(rb"OXOS-MEM at=([0-9a-f]{8}) len=(\d+) tsc=([0-9a-f]{16})", header)
    if not newline or not m or int(m.group(2)) != len(data):
        return header.decode("ascii", "replace"), None
    return header.decode(), (int(m.group(1), 16), int(m.group(2)), int(m.group(3), 16), data)


def memory_checks(discovery_port, title, xbe_header, kernel_head, scratch, scratch_old, report):
    """Non-stop memory reads and one-word writes (spec/oxos_internal/52 §4.10) with the title running and no gdb attached: the same bytes as gdb's
    reads of the XBE header (1,400 bytes), the kernel image and the GPU's view of the title; refusals; a short read at the RAM's end; one writable word."""
    header, result = memory_read(discovery_port, 0x10000, 1400)
    report("OXOS-MEM? at the title's XBE header: 1400 bytes, the header, the same bytes as gdb's read",
           result is not None and result[0] == 0x10000 and result[1] == 1400 and result[3] == xbe_header, header)
    first_tsc = result[2] if result else 0
    header, result = memory_read(discovery_port, 0x10000, 16)
    report("... at=, len= and a 16-digit TSC that advances between reads",
           result is not None and result[1] == 16 and result[3] == xbe_header[:16] and result[2] > first_tsc, header)
    header, result = memory_read(discovery_port, 0x80010000, 16)
    report("OXOS-MEM? reads the kernel image at 0x80010000", result is not None and result[3] == kernel_head, header)
    header, result = memory_read(discovery_port, 0xF0000000 + 0x10000, 16)
    report("OXOS-MEM? reads RAM through the GPU's view (0xF0000000 + physical address: the kernel image at 0x10000)",
           result is not None and result[3] == kernel_head, header)
    refused = [memory_read(discovery_port, a, 32) for a in (0x00000000, 0x00000FFF, 0xFD000000, 0xF4000000)]
    report("OXOS-MEM? refuses the low page, the I/O registers and the GPU's view past the 64 MB of RAM (len=0)",
           all(r is not None and r[1] == 0 and r[3] == b"" for _, r in refused), str([h for h, _ in refused]))
    header, result = memory_read(discovery_port, 0xF3FFFFF0, 32)
    report("OXOS-MEM? stops at the end of the RAM in the GPU's view: 16 of 32 bytes", result is not None and result[1] == 16 and len(result[3]) == 16,
           header)
    errors = [discovery_datagram(discovery_port, q).decode("ascii", "replace") for q in
              (b"OXOS-MEM? zz 10", b"OXOS-MEM? 10000 0", b"OXOS-MEM? 10000 1401", b"OXOS-MEM? 10000")]
    report("OXOS-MEM? rejects a bad address, length 0, length 1401 and a missing length",
           errors[0] == "OXOS-MEM error usage: OXOS-MEM? ADDRESS LENGTH" and errors[1] == "OXOS-MEM error length 1-1400" and
           errors[2] == "OXOS-MEM error length 1-1400" and errors[3] == "OXOS-MEM error usage: OXOS-MEM? ADDRESS LENGTH", repr(errors))
    value = 0x12345678
    answer = discovery_datagram(discovery_port, b"OXOS-MEMW %x %x" % (scratch, value)).decode("ascii", "replace")
    written = re.fullmatch(r"OXOS-MEMW at=([0-9a-f]{8}) old=([0-9a-f]{8}) new=([0-9a-f]{8})", answer)
    header, result = memory_read(discovery_port, scratch, 4)
    report("OXOS-MEMW writes one title word: the old and new values, and OXOS-MEM? reads the word back",
           written is not None and int(written.group(1), 16) == scratch and int(written.group(2), 16) == int.from_bytes(scratch_old, "little")
           and int(written.group(3), 16) == value and result is not None and result[3] == value.to_bytes(4, "little"), answer)
    answer = discovery_datagram(discovery_port, b"OXOS-MEMW %x %x" % (scratch, int.from_bytes(scratch_old, "little"))).decode("ascii", "replace")
    report("... and back: the word restored", answer == "OXOS-MEMW at=%08x old=%08x new=%08x" % (scratch, value, int.from_bytes(scratch_old, "little")),
           answer)
    read_only = (title["StepGdbTest"] & ~0xFFF) + 0x1000  # the .text page after the section's first (that one is left writable: shared pages)
    refused = [discovery_datagram(discovery_port, q).decode("ascii", "replace") for q in
               (b"OXOS-MEMW %x 1" % read_only, b"OXOS-MEMW 80010000 1", b"OXOS-MEMW %x 1" % (scratch + 1), b"OXOS-MEMW 10 1",
                b"OXOS-MEMW zz 1")]
    report("OXOS-MEMW refuses a read-only page, the kernel's space, a misaligned address, an absent page and malformed input",
           all(r == "OXOS-MEMW error not an aligned writable word below 0x80000000" for r in refused[:4]) and
           refused[4] == "OXOS-MEMW error usage: OXOS-MEMW ADDRESS VALUE", repr(refused))


def read_debug_text(port, start, seconds):
    """The debugger's debug text from position start on, asked with "OXOS-LOG? N" on its discovery port for `seconds` (spec/oxos_internal/52 §4.6): the text
    and the headers of the answers."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(0.5)
    text, headers, position, deadline = b"", [], start, time.time() + seconds
    try:
        while time.time() < deadline:
            s.sendto(b"OXOS-LOG? %d" % position, ("127.0.0.1", port))
            try:
                answer = s.recvfrom(2048)[0]
            except socket.timeout:
                continue
            header, _, data = answer.partition(b"\n")
            m = re.fullmatch(rb"OXOS-LOG from=(\d+) next=(\d+) dropped=(\d+)", header)
            if not m:
                headers.append(header)
                break
            headers.append(header)
            text += data
            position = int(m.group(2))
            if not data:
                time.sleep(0.2)
    finally:
        s.close()
    return text.decode("ascii", "replace"), headers


def sampler_command(port, command):
    """oxos_gdb's reply to "OXOS-SAMPLE COMMAND" on the discovery port (spec/oxos_internal/52 §4.8); "" on timeout."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(1.0)
    try:
        for _ in range(5):
            s.sendto(b"OXOS-SAMPLE " + command.encode(), ("127.0.0.1", port))
            try:
                return s.recvfrom(2048)[0].decode("ascii", "replace")
            except socket.timeout:
                continue
    finally:
        s.close()
    return ""


SAMPLE_HEADER = struct.Struct("<IIIIIIBBBB")  # TSC (low, high), eip, esp, ebp, thread, context, IRQL, words, flags; the stack words follow


def read_samples(port, start, seconds):
    """Reads sampling profiler records from sequence number `start` with "OXOS-SAMPLES? N" for `seconds` (spec/oxos_internal/52 §4.8). Returns the
    records (sequence number, header fields, dense words, scan entries as (offset, value), scan matches not kept), the reply headers, the final position,
    and whether every reply began at the requested position (or dropped= ahead of it) and held only whole records."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(0.5)
    samples, headers, position, deadline, consistent = [], [], start, time.time() + seconds, True
    try:
        while time.time() < deadline:
            s.sendto(b"OXOS-SAMPLES? %d" % position, ("127.0.0.1", port))
            try:
                answer = s.recvfrom(2048)[0]
            except socket.timeout:
                continue
            header, _, data = answer.partition(b"\n")
            m = re.fullmatch(rb"OXOS-SAMPLES from=(\d+) next=(\d+) dropped=(\d+) size=(\d+)( scan=\d+)?", header)
            headers.append(header.decode("ascii", "replace"))
            if not m:
                break
            first, size, scan = int(m.group(1)), int(m.group(4)), m.group(5) is not None
            at, count = 0, 0
            while at + size <= len(data):  # with the scan, each record is followed by its kept entries
                fields = SAMPLE_HEADER.unpack_from(data, at)
                words = struct.unpack_from("<%dI" % ((size - SAMPLE_HEADER.size - (4 if scan else 0)) // 4), data, at + SAMPLE_HEADER.size)
                entries, left_out = [], 0
                if scan:
                    kept, left_out = struct.unpack_from("<HH", data, at + size - 4)
                    entries = [struct.unpack_from("<HI", data, at + size + 6 * i) for i in range(kept)]
                    at += 6 * kept
                at += size
                samples.append((first + count, fields, words, entries, left_out))
                count += 1
            consistent = consistent and first == position + int(m.group(3)) and int(m.group(2)) - first == count and at == len(data)
            position = int(m.group(2))
            if not data:
                time.sleep(0.05)
    finally:
        s.close()
    return samples, headers, position, consistent


def sampler_checks(discovery_port, code, report):
    """Sampling profiler (spec/oxos_internal/52 §4.8) with the title running and no gdb attached: enabled with `monitor sample start 1000 32 all` before
    gdb disconnected, read with OXOS-SAMPLES?, reconfigured, stopped and queried with OXOS-SAMPLE."""
    started = time.time()
    samples, headers, position, consistent = read_samples(discovery_port, 0, 1.5)
    times = [f[0] | f[1] << 32 for _, f, *_ in samples]
    where = collections.Counter(f[6] for _, f, *_ in samples)
    report("OXOS-SAMPLES? while the title runs: 156-byte records, each reply at the requested position or dropped= ahead, TSC monotonic",
           len(samples) >= 300 and all(" size=156" in h for h in headers) and consistent and times == sorted(times),
           f"{len(samples)} samples in {time.time() - started:.1f} s, {headers[:1]}, where {dict(where)}")
    print(f"    sampling profiler: {len(samples)} records in {time.time() - started:.1f} s, context {dict(sorted(where.items()))} (0 title, 1 kernel, 2 idle, "
          f"3 other)", flush=True)
    report("... sequence number 0 already overwritten: reported in dropped=", re.search(r" dropped=[1-9]", headers[0]) is not None
           if headers else False, headers[:1])
    well_formed = [f for _, f, *_ in samples if f[2] and f[3] and f[5] and f[6] <= 3 and f[8] <= 32 and f[9] == 0]
    report("... each with eip, esp, thread, context (idle samples present in `all` mode) and up to 32 stack words",
           len(well_formed) == len(samples) and where[2] > 0 and sum(1 for _, f, *_ in samples if f[8] == 32) > len(samples) // 2,
           f"{len(well_formed)}/{len(samples)} well formed, {sum(1 for _, f, *_ in samples if f[8] == 32)} with 32 words")
    answer = sampler_command(discovery_port, "start 500 8 title")
    report("OXOS-SAMPLE start 500 8 title: enabled, 8 stack words, idle ticks counted only",
           re.match(r"OXOS-SAMPLE on hz=500 words=8 mode=title size=60 ring=0/", answer) is not None, answer)
    time.sleep(1.0)
    samples, headers, position, _ = read_samples(discovery_port, position, 0.5)
    info = sampler_command(discovery_port, "info")
    idle = re.search(r" idle=(\d+) ", info)
    report("... 60-byte records, no idle-thread samples (counted in idle=)", all(" size=60" in h for h in headers) and
           all(f[6] != 2 for _, f, *_ in samples) and idle is not None and int(idle.group(1)) > 0,
           f"{len(samples)} samples, {headers[:1]}, {info}")
    # Stack scan (`scan=N code=START-END [depth=KB]`): code and stack addresses above the dense words, code addresses first. The title busy-loops
    # 20 ms per round four calls deep (GdbTestBusy), so its return addresses lie beyond the 16 dense words.
    answer = sampler_command(discovery_port, "start 1000 16 title scan=64 code=%x-%x depth=64" % code)
    report("OXOS-SAMPLE start 1000 16 title scan=64 code=TEXT depth=64: enabled, 96-byte fixed record, ring capacity 546",
           re.match(r"OXOS-SAMPLE on hz=1000 words=16 mode=title size=96 ring=0/546 .* scan=64 code=%08x-%08x depth=64$" % code, answer) is not None,
           answer)
    time.sleep(0.3)
    samples, headers, position, consistent = read_samples(discovery_port, position, 1.5)

    def is_code(value):
        return code[0] <= value < code[1] or 0x80010000 <= value < 0x80400000

    def well_scanned(sample, most):
        """Code entries first, then stack entries pointing above their own slot; each run in ascending offset order, past the dense words."""
        _, f, _, entries, _ = sample
        kinds = [is_code(v) for _, v in entries]
        code_run, stack_run = entries[:kinds.count(True)], entries[kinds.count(True):]
        ascending = all([o for o, _ in run] == sorted({o for o, _ in run}) for run in (code_run, stack_run))
        upward = all(f[3] + 4 * o < v < f[3] + 0x40000 for o, v in stack_run)
        upward = upward and all(o + 1 in {c for c, _ in code_run} for o, _ in stack_run)  # each saved EBP just below a return address
        first_title = min((o for o, v in code_run if code[0] <= v < code[1]), default=None)  # kernel addresses only before it
        live_kernel = first_title is None or all(o < first_title for o, v in code_run if not code[0] <= v < code[1])
        return all(kinds[:len(code_run)]) and ascending and upward and live_kernel and all(o >= 16 for o, _ in entries) and len(entries) <= most

    title = [s for s in samples if s[1][6] == 0 and not s[1][9] & 2]
    found = [s for s in title if any(is_code(v) for _, v in s[3]) and any(not is_code(v) for _, v in s[3])]
    info = sampler_command(discovery_port, "info")
    report("... return addresses (kernel only before the first title one), then saved EBPs below them, each run ascending; title samples hold both",
           len(title) >= 50 and all(" size=96 scan=64" in h for h in headers) and consistent and all(well_scanned(s, 64) for s in samples)
           and len(found) > len(title) * 3 // 4, f"{len(samples)} samples, {len(title)} of the title's, {len(found)} with a return and a stack address")
    cycles = re.search(r" cycles=(\d+)", info)
    print(f"    stack scan: {len(samples)} records, {len(title)} in title code, {sum(len(s[3]) for s in title) / max(len(title), 1):.1f} entries per title "
          f"sample ({sum(sum(is_code(v) for _, v in s[3]) for s in title) / max(len(title), 1):.1f} code), "
          f"{sum(1 for s in samples if s[1][9] & 1)} truncated, {sum(1 for s in samples if s[1][9] & 2)} not on a thread stack, "
          f"{cycles.group(1) if cycles else '?'} cycles per sample (xemu)", flush=True)
    answer = sampler_command(discovery_port, "start 1000 16 title scan=2 code=%x-%x" % code)
    time.sleep(0.3)
    samples, headers, position, consistent = read_samples(discovery_port, position, 1.0)
    title = [s for s in samples if s[1][6] == 0 and not s[1][9] & 2]
    code_only = [s for s in title if len(s[3]) == 2 and all(is_code(v) for _, v in s[3])]
    report("... scan=2: at most 2 entries per record, further matches counted; title samples keep code addresses over stack addresses",
           consistent and len(title) > 0 and all(len(s[3]) <= 2 and well_scanned(s, 2) for s in samples) and any(s[4] > 0 for s in samples)
           and len(code_only) >= len(title) * 9 // 10, f"{len(samples)} samples, {len(code_only)}/{len(title)} title samples with 2 code entries")
    errors = [sampler_command(discovery_port, c) for c in ("start 1000 16 scan=64", "start 1000 16 scan=201 code=1000-2000",
                                                           "start 1000 128 scan=200 code=1000-2000", "start 1000 16 scan=8 code=1000-2000 depth=8",
                                                           "start 1000 16 depth=32")]
    report("OXOS-SAMPLE start rejects scan= without code=, N = 201, a record over 1360 bytes, depth=8, depth= without scan=",
           errors[0].startswith("OXOS-SAMPLE error usage: start HZ [WORDS] [title|all] [scan=N code=START-END [depth=KB]]") and
           errors[1] == "OXOS-SAMPLE error scan 1-200" and errors[2].startswith("OXOS-SAMPLE error record size over 1360 bytes") and
           errors[3] == "OXOS-SAMPLE error depth 16-64" and errors[4].startswith("OXOS-SAMPLE error usage: "), repr(errors))
    answer = sampler_command(discovery_port, "stop")
    report("OXOS-SAMPLE stop: disabled", answer.startswith("OXOS-SAMPLE off hz=0 "), answer)
    samples, headers, position, _ = read_samples(discovery_port, position, 0.3)
    time.sleep(0.3)
    info = sampler_command(discovery_port, "info")
    report("... remaining records read, ring freed, no samples after stop", f" ring=0/0 next={position} " in info, info)
    report("OXOS-SAMPLE with an unknown command: usage error", sampler_command(discovery_port, "go").startswith("OXOS-SAMPLE error usage: "), "")


GPU_SAMPLES_HEADER = re.compile(rb"OXOS-SAMPLES from=(\d+) next=(\d+) dropped=(\d+) size=(\d+) gpu=1")


def gpu_sampler_checks(discovery_port, report):
    """The sampler's `gpu` option (spec/oxos_internal/52 §4.17): 8 GPU bytes after the header, flags 0x10/0x20, and the counters in `info`."""
    answer = sampler_command(discovery_port, "start 1000 0 title gpu")
    report("OXOS-SAMPLE start ... gpu: 36-byte records, gpu=on counters at zero",
           re.match(r"OXOS-SAMPLE (on|starting) hz=1000 words=0 mode=title size=36 ring=0/0 .* "
                    r"gpu=on gpu_ticks=0 gpu_busy=0 gpu_backlog=0 gpu_wrapped=0$", answer) is not None, answer)
    time.sleep(0.8)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(0.5)
    samples = []
    raw_packet = b""
    try:
        s.sendto(b"OXOS-SAMPLES? 0", ("127.0.0.1", discovery_port))
        data = s.recvfrom(2048)[0]
        raw_packet = data
        header, _, body = data.partition(b"\n")
        m = GPU_SAMPLES_HEADER.fullmatch(header)
        if m:
            first, nxt, size = int(m.group(1)), int(m.group(2)), int(m.group(4))
            if size == 36 and nxt - first == len(body) // 36:
                for i in range(nxt - first):
                    fields = SAMPLE_HEADER.unpack_from(body, 36 * i)
                    get, put = struct.unpack_from("<II", body, 36 * i + 28)
                    samples.append((fields, get, put))
    finally:
        s.close()
    info = sampler_command(discovery_port, "info")
    counters = re.search(r" gpu=on gpu_ticks=(\d+) gpu_busy=(\d+) gpu_backlog=(\d+) gpu_wrapped=(\d+)$", info)
    ticks = int(counters.group(1)) if counters else -1
    busy = int(counters.group(2)) if counters else -1
    report("OXOS-SAMPLES? ... gpu=1: 36-byte records, flags 0x10, GpuGet and GpuPut after the header; info counts every tick",
           len(samples) > 0 and all(f[9] & 0x10 and (f[9] & 0x20) in (0, 0x20) for f, _, _ in samples) and counters is not None and ticks > 0 and
           0 <= busy <= ticks and len(samples) <= ticks,
           f"{len(samples)} records, {info}")
    print(f"    OXOS-SAMPLES? 0 gpu datagram: {raw_packet[:len(raw_packet.partition(b'\n')[0]) + 1 + 36].hex()}", flush=True)
    print(f"    {info}", flush=True)
    answer = sampler_command(discovery_port, "start 1000 0 title pmc gpu")
    report("OXOS-SAMPLE start ... pmc gpu in xemu: pmc is off, refused", answer == "OXOS-SAMPLE error pmc is off", answer)
    answer = sampler_command(discovery_port, "start 1000 0 title gpu scan=64 code=1000-2000")
    report("OXOS-SAMPLE start ... gpu scan=64: 40-byte fixed record", " size=40 " in answer and
           answer.endswith("gpu=on gpu_ticks=0 gpu_busy=0 gpu_backlog=0 gpu_wrapped=0"), answer)
    answer = sampler_command(discovery_port, "start 1000 128 scan=200 code=1000-2000 gpu")
    report("OXOS-SAMPLE start ... gpu with a scan over 1360 bytes: scan lowered to 134", " scan=134 " in answer and " size=552 " in answer, answer)
    answer = sampler_command(discovery_port, "start 1000 0 title")
    info = sampler_command(discovery_port, "info")
    report("... without gpu the status line carries no gpu token (old hosts see the same bytes)", answer.startswith("OXOS-SAMPLE on ") and " gpu=" not in answer and
           info.startswith("OXOS-SAMPLE on ") and " gpu=" not in info, f"{answer!r} / {info!r}")
    print(f"    {info}", flush=True)
    answer = sampler_command(discovery_port, "stop")
    report("OXOS-SAMPLE stop after gpu: disabled", answer.startswith("OXOS-SAMPLE off hz=0 "), answer)


def pmc_checks(discovery_port, report):
    """Performance counters in xemu (spec/oxos_internal/52 §4.11): no counter registers (pmc=0), OXOS-PMC unsupported, the sampler's pmc option refused."""
    answers = [discovery_datagram(discovery_port, q).decode("ascii", "replace") for q in
               (b"OXOS-PMC set 4300c0 030079", b"OXOS-PMC off", b"OXOS-PMC info")]
    report("OXOS-PMC set, off, info: unsupported in xemu (no P6 counter registers)",
           answers == ["OXOS-PMC unsupported"] * 3, repr(answers))
    answer = sampler_command(discovery_port, "start 1000 32 title pmc")
    report("OXOS-SAMPLE start ... pmc while counting is off: refused with 'OXOS-SAMPLE error pmc is off'",
           answer == "OXOS-SAMPLE error pmc is off", answer)
    info = sampler_command(discovery_port, "info")
    report("... the sampler stays off, its status line unchanged without pmc", " pmc=" not in info and info.startswith("OXOS-SAMPLE off "), info)


THREAD_HEADER = re.compile(r"OXOS-THREADS from=(\d+) next=(\d+) count=(\d+) tsc=([0-9a-f]{16}) switches=(\d+)")


def read_threads(port, start=None):
    """Reads the thread list with "OXOS-THREADS? [FROM]" on the discovery port (spec/oxos_internal/52 §4.12): the header match, its text and the thread
    lines as token dicts."""
    query = b"OXOS-THREADS?" if start is None else b"OXOS-THREADS? %d" % start
    answer = discovery_datagram(port, query).decode("ascii", "replace")
    header, _, body = answer.partition("\n")
    lines = [dict(word.split("=", 1) for word in line.split()) for line in body.splitlines() if line]
    return THREAD_HEADER.fullmatch(header), header, lines


def thread_checks(discovery_port, title, report):
    """The thread list (spec/oxos_internal/52 §4.12) with the title running: idle first, every token, the two extra threads with their start routine,
    rising switch counts, FROM paging."""
    start = next(value for name, value in title.items() if name.startswith("GdbTestExtraThread"))  # NTAPI decorates the symbol with @4

    def well_formed(line, index):
        ok = re.fullmatch(r"[0-9a-f]{8}", line.get("t", "")) is not None and line.get("state") in set("012345") and \
             re.fullmatch(r"-?\d+", line.get("pri", "")) is not None and line.get("sw", "").isdigit() and line.get("ktime", "").isdigit() and \
             line.get("wait", "").isdigit() and re.fullmatch(r"[0-9a-f]{8}-[0-9a-f]{8}", line.get("stack", "")) is not None
        if index == 0:
            return ok and "start" not in line  # the idle thread is a bare KTHREAD
        return ok and re.fullmatch(r"[0-9a-f]{8}", line.get("start", "")) is not None

    header, raw, lines = read_threads(discovery_port)
    report("OXOS-THREADS?: the idle thread first, then every thread's t/state/pri/sw/ktime/wait/start/stack",
           header is not None and int(header.group(1)) == 0 and int(header.group(3)) == len(lines) and int(header.group(2)) == len(lines) and
           bool(lines) and all(well_formed(line, i) for i, line in enumerate(lines)), raw)
    extra = [line for line in lines if line.get("start") == "%08x" % start]
    report("... the title's two extra threads are listed with their start routine (GdbTestExtraThread)",
           len(extra) == 2 and len({line["t"] for line in extra}) == 2, f"{len(extra)} of {len(lines)} threads have that start")
    time.sleep(0.15)
    header2, raw2, lines2 = read_threads(discovery_port)
    later = {line["t"]: int(line["sw"]) for line in lines2}
    report("... their context switches rise between two queries, as do the header's switches and TSC",
           header is not None and header2 is not None and int(header2.group(4), 16) > int(header.group(4), 16) and
           int(header2.group(5)) > int(header.group(5)) and bool(extra) and all(later.get(line["t"], 0) > int(line["sw"]) for line in extra),
           f"{[int(line['sw']) for line in extra]} -> {[later.get(line['t']) for line in extra]}")
    header1, raw1, lines1 = read_threads(discovery_port, 1)
    report("... FROM=1 starts at the second thread",
           header1 is not None and int(header1.group(1)) == 1 and int(header1.group(2)) == 1 + int(header1.group(3)) and bool(lines1) and
           [line["t"] for line in lines1] == [line["t"] for line in lines2][1:1 + len(lines1)], raw1)
    end = len(lines2)
    header_end, raw_end, lines_end = read_threads(discovery_port, end)
    report("... FROM past the end: count=0, no lines", header_end is not None and int(header_end.group(1)) == end and
           int(header_end.group(3)) == 0 and lines_end == [], raw_end)


SWITCH_RECORD = struct.Struct("<IIIIBBbb")


def switch_command(port, command):
    """oxos_gdb's reply to "OXOS-SWITCH COMMAND" on the discovery port (spec/oxos_internal/52 §4.13)."""
    return discovery_datagram(port, b"OXOS-SWITCH " + command.encode()).decode("ascii", "replace")


def switches_at(port, position):
    """One read of switch records from `position` on the discovery port: (first, next, dropped, size), the records, or (None, [], position)."""
    answer = discovery_datagram(port, b"OXOS-SWITCHES? %d" % position)
    header, newline, body = answer.partition(b"\n")
    m = re.fullmatch(rb"OXOS-SWITCHES from=(\d+) next=(\d+) dropped=(\d+) size=(\d+)", header)
    if not newline or not m:
        return None, [], position
    first, nxt, dropped, size = (int(group) for group in m.groups())
    records = [SWITCH_RECORD.unpack_from(body, at) for at in range(0, len(body) - size + 1, size)] if size else []
    if len(records) * size != len(body):
        return None, [], position
    return (first, nxt, dropped, size), records, nxt


def switch_checks(discovery_port, title, report):
    """Thread-switch records (spec/oxos_internal/52 §4.13) in xemu: start, records of the two extra threads handing an event back and forth 1,000 times
    (alternating, old state waiting on each), the header's switches agreeing with OXOS-THREADS?, stop and the ring freed."""
    handoff = title["GdbTestHandoff"]
    start = next(value for name, value in title.items() if name.startswith("GdbTestExtraThread"))
    answer = switch_command(discovery_port, "start")
    m = re.fullmatch(r"OXOS-SWITCH starting size=20 ring=0/0 next=(\d+) taken=0 cycles=0", answer)
    report("OXOS-SWITCH start: starting, 20-byte records", m is not None, answer)
    position = int(m.group(1)) if m else 0
    info = ""
    for _ in range(100):
        info = switch_command(discovery_port, "info")
        if info.startswith("OXOS-SWITCH on "):
            break
        time.sleep(0.01)
    report("... then on: 64 KB ring of 3,276 records, records kept", re.match(r"OXOS-SWITCH on size=20 ring=\d+/3276 next=\d+ taken=[1-9]\d* cycles=\d+$", info) is not None,
           info)
    # The handoff: the two extra threads hand an event back and forth 1,000 times (written by the host through OXOS-MEMW).
    _, _, before = read_threads(discovery_port)
    before_sw = {line["t"]: int(line["sw"]) for line in before}
    extra = [line for line in before if line.get("start") == "%08x" % start]
    report("... the title's two extra threads are in the thread list", len(extra) == 2, f"{len(extra)} of {len(before)}")
    written = discovery_datagram(discovery_port, b"OXOS-MEMW %x 1" % handoff).decode("ascii", "replace")
    done = False
    deadline = time.time() + 3.0
    while time.time() < deadline:
        header, result = memory_read(discovery_port, handoff, 4)
        if result is not None and result[3] == (2).to_bytes(4, "little"):
            done = True
            break
        time.sleep(0.01)
    report("... OXOS-MEMW starts the handoff; the title sets GdbTestHandoff to 2 when the 1,000 hand-offs are done",
           written.startswith("OXOS-MEMW at=%08x old=00000000 new=00000001" % handoff) and done, written)
    _, _, after = read_threads(discovery_port)
    after_sw = {line["t"]: int(line["sw"]) for line in after}
    stop = switch_command(discovery_port, "stop")
    report("OXOS-SWITCH stop: off", stop.startswith("OXOS-SWITCH off size=20 ring="), stop)
    records, pos, dropped, consistent = [], position, 0, True
    for _ in range(16):
        header, page, nxt = switches_at(discovery_port, pos)
        if header is None:
            consistent = False
            break
        first, next_pos, page_dropped, size = header
        consistent = consistent and first == pos and size == 20 and next_pos - first == len(page)
        dropped += page_dropped
        records.extend(page)
        if next_pos == pos:
            break
        pos = next_pos
    times = [r[0] | r[1] << 32 for r in records]
    report("OXOS-SWITCHES?: whole 20-byte records from the requested position, dropped=0, TSC monotonic",
           consistent and dropped == 0 and len(records) >= 1000 and times == sorted(times), f"{len(records)} records, dropped {dropped}, first {header}")
    ids = [int(line["t"], 16) for line in extra]
    names = [line["t"] for line in extra]
    pair = [r for r in records if r[2] in ids and r[3] in ids]
    handoff_records = [r for r in pair if r[5] == 6]  # the event waits; the 2 ms sleeps are wait reason 4 (delay execution)
    mismatches = [i for i in range(1, len(handoff_records)) if not (handoff_records[i][2] == handoff_records[i - 1][3] and
                                                                   handoff_records[i][2] != handoff_records[i][3])]
    directions = [sum(1 for r in handoff_records if r[2] == ids[0] and r[3] == ids[1]), sum(1 for r in handoff_records if r[2] == ids[1] and r[3] == ids[0])]
    report("... the two threads' event hand-offs alternate between them: old state 5 (waiting), wait reason 6 (user request) on each",
           len(handoff_records) >= 990 and len(mismatches) <= 4 and min(directions) >= 490 and all(r[4] == 5 for r in pair),
           f"{len(handoff_records)} event records of {len(pair)} between them, states {sorted({(r[4], r[5]) for r in pair})}, "
           f"directions {directions}, mismatches {mismatches}")
    switches_in = [sum(1 for r in records if r[3] == ids[i]) for i in range(2)]
    deltas = [after_sw.get(names[i], 0) - before_sw.get(names[i], 0) for i in range(2)]
    report("... the switch-in counts agree with OXOS-THREADS?' sw counts (within a few switches read before/after)",
           all(abs(switches_in[i] - deltas[i]) <= 8 for i in range(2)), f"records {switches_in}, sw delta {deltas}")
    time.sleep(0.3)
    info = switch_command(discovery_port, "info")
    report("... the ring freed after the last record was read", " ring=0/0 " in info, info)
    errors = [switch_command(discovery_port, command) for command in ("start pmc", "bogus")]
    report("OXOS-SWITCH start pmc while counting is off: refused; an unknown command: usage error",
           errors[0] == "OXOS-SWITCH error pmc is off" and errors[1] == "OXOS-SWITCH error usage: OXOS-SWITCH start [pmc], stop, info", repr(errors))


def read_logtimes(port, position=0):
    """Reads debug text marks with "OXOS-LOGTIMES? N" on the discovery port (spec/oxos_internal/52 §4.14): header fields, raw header, marks."""
    query = b"OXOS-LOGTIMES?" if position is None else b"OXOS-LOGTIMES? %d" % position
    answer = discovery_datagram(port, query)
    header, newline, body = answer.partition(b"\n")
    m = re.fullmatch(rb"OXOS-LOGTIMES from=(\d+) next=(\d+) dropped=(\d+) size=(\d+)", header)
    marks = [struct.unpack_from("<III", body, at) for at in range(0, len(body) - 11, 12)] if m else []
    if m and len(marks) * 12 != len(body):
        m = None
    return m, header.decode("ascii", "replace"), marks


def info_checks(discovery_port, report):
    """The log time marks and the memory line (spec/oxos_internal/52 §4.14, §4.15) with the title running and no gdb attached."""
    # Log time marks: one per piece of text kept; its position in the OXOS-LOG? stream and the TSC then.
    m, raw, marks = read_logtimes(discovery_port, 0)
    positions = [mark[0] for mark in marks]
    times = [mark[1] | mark[2] << 32 for mark in marks]
    text, headers = read_debug_text(discovery_port, 0, 0.4)
    text_first, text_next = 0, 0
    if headers:
        tm = re.match(rb"OXOS-LOG from=(\d+) next=(\d+) dropped=(\d+)", headers[0])
        te = re.match(rb"OXOS-LOG from=(\d+) next=(\d+) dropped=(\d+)", headers[-1])
        if tm and te:
            text_first, text_next = int(tm.group(1)), int(te.group(2))
    starts_at_round = False
    for position in positions[-5:]:
        if 0 <= position:
            answer = discovery_datagram(discovery_port, b"OXOS-LOG? %d" % position)
            h, _, body = answer.partition(b"\n")
            if re.fullmatch(rb"OXOS-LOG from=%d next=\d+ dropped=0" % position, h) and body.startswith(b"gdb test: round "):
                starts_at_round = True
                break
    report("OXOS-LOGTIMES? 0: one 12-byte mark per piece of kept text, increasing positions and TSC, within the text ring, a mark at a line's start",
           m is not None and m.group(4) == b"12" and len(marks) >= 10 and positions == sorted(positions) and len(set(positions)) == len(positions) and
           times == sorted(times) and positions[-1] <= text_next and positions[0] >= text_first and starts_at_round,
           f"{raw}, {len(marks)} marks, text from={text_first} next={text_next}, pos0={positions[:2]}, posN={positions[-2:]}, "
           f"round={starts_at_round}, sorted={positions == sorted(positions)}, tsc={times == sorted(times)}")
    m_end, raw_end, marks_end = read_logtimes(discovery_port, None)
    report("... OXOS-LOGTIMES? without N: the position only (from=next, no marks)",
           m_end is not None and m_end.group(1) == m_end.group(2) and marks_end == [], raw_end)
    last_mark = int(m_end.group(1)) if m_end else 0
    one = discovery_datagram(discovery_port, b"OXOS-LOGTIMES? %d" % (last_mark - 1)) if last_mark else b""
    oh, _, ob = one.partition(b"\n")
    om = re.fullmatch(rb"OXOS-LOGTIMES from=(\d+) next=(\d+) dropped=(\d+) size=12", oh)
    report("... OXOS-LOGTIMES? before the end: from=last-1 next=last, one 12-byte mark",
           om is not None and int(om.group(1)) == last_mark - 1 and int(om.group(2)) == last_mark and len(ob) == 12, one.hex())
    print(f"    {one.hex()}", flush=True)
    # Memory outside the title (OXOS-MEMORY?): one line of pages.
    line = discovery_datagram(discovery_port, b"OXOS-MEMORY?").decode("ascii", "replace")
    fields = dict(word.split("=", 1) for word in line.split() if "=" in word)
    numbers = {key: int(value) for key, value in fields.items() if value.isdigit()}
    required = ("total", "free", "kernel", "extensions", "extension_rings")
    report("OXOS-MEMORY?: total, free, kernel, extensions, extension_rings (in 4 KB pages) and the kernel's usage breakdown",
           line.startswith("OXOS-MEMORY ") and all(key in numbers for key in required) and all(key in numbers for key in ("cache", "pool", "image", "virtual"))
           and numbers["total"] == 16384 and 0 < numbers["free"] <= numbers["total"] and 0 < numbers["kernel"] and numbers["extensions"] >= 2 and
           numbers["extension_rings"] >= 5 and numbers["free"] + numbers["kernel"] + numbers["extensions"] + numbers["extension_rings"] <= numbers["total"],
           line)
    print(f"    {line}", flush=True)


def nv2a_checks(discovery_port, report):
    """The GPU register snapshot (spec/oxos_internal/52 §4.16) with the title running: the short line, the tile tokens and the usage error."""
    short = discovery_datagram(discovery_port, b"OXOS-NV2A?").decode("ascii", "replace")
    m = re.fullmatch(r"OXOS-NV2A tsc=([0-9a-f]{16}) put=([0-9a-f]{8}) get=([0-9a-f]{8}) status=([0-9a-f]{8}) idle=([01])", short)
    ok_short = m is not None and int(m.group(5)) == int(int(m.group(3), 16) == int(m.group(2), 16) and int(m.group(4), 16) == 0)
    report("OXOS-NV2A?: tsc, put, get, status and idle (get == put and status 0)", ok_short, short)
    full = discovery_datagram(discovery_port, b"OXOS-NV2A? tiles").decode("ascii", "replace")
    tile = re.compile(r"tile([0-7])=([0-9a-f]{8}),([0-9a-f]{8}),([0-9a-f]{8})")
    zcomp = re.compile(r"zcomp([0-7])=([0-9a-f]{8})")
    prefix, tail = full.split(" tile0=", 1) if " tile0=" in full else (full, "")
    tail = " tile0=" + tail if tail else ""
    tiles = tile.findall(tail)
    zcomps = zcomp.findall(tail)
    rest = re.search(r" zoffset=([0-9a-f]{8}) cfg0=([0-9a-f]{8}) cfg1=([0-9a-f]{8})$", full)
    report("OXOS-NV2A? tiles: same line, tile0..tile7 (tile, tlimit, tsize), zcomp0..zcomp7, zoffset, cfg0, cfg1",
           all(re.fullmatch(r"OXOS-NV2A tsc=[0-9a-f]{16} put=[0-9a-f]{8} get=[0-9a-f]{8} status=[0-9a-f]{8} idle=[01]", prefix) for _ in (0,)) and
           len(tiles) == 8 and len(zcomps) == 8 and rest is not None and
           [int(t[0]) for t in tiles] == list(range(8)) and [int(z[0]) for z in zcomps] == list(range(8)), full)
    bad = discovery_datagram(discovery_port, b"OXOS-NV2A? bogus").decode("ascii", "replace")
    report("OXOS-NV2A? bogus: usage error", bad == "OXOS-NV2A error usage: OXOS-NV2A? [tiles]", bad)
    print(f"    {short}", flush=True)
    print(f"    {short.encode().hex()}", flush=True)
    print(f"    {full}", flush=True)
    print(f"    {full.encode().hex()}", flush=True)


def gone_client_checks(stub, net_port, discovery_port, step, crash_round, code, title, report):
    """A gdb that goes without detaching (killed, a tool that gives up: its connection reset) while it waits for the title with a breakpoint set: the session
    detaches, so the title runs on past the breakpoint instead of stopping for nobody; the debug text can be read meanwhile without stopping the console;
    `monitor wait off` held over oxos_gdb.ini's wait_for_gdb. Then a new connection takes the console, with the crash round brought back. Returns its
    Stub."""
    answer = discover(discovery_port)
    report("monitor wait off over wait_for_gdb = yes: the new launch does not wait (waiting=0)", " waiting=0 " in answer, answer)
    report("discovery while gdb is attached: peer= its address, held=0", re.search(r" attached=1 peer=\d+\.\d+\.\d+\.\d+ waiting=0 held=0 ", answer)
           is not None, answer)
    stub.command(b"M%x,4:%s" % (crash_round, (1000).to_bytes(4, "little").hex().encode()))  # no access violation while gdb is gone
    stub.command(b"s")  # off the breakpoint's address: the title hits it again in its next round, 100 ms on, after the connection is gone
    stub.command(b"Z0,%x,1" % step)
    # What memory_checks compares its non-stop reads and writes with: gdb's reads of the same addresses while the title is stopped.
    xbe_header = stub.memory(0x10000, 1400)
    kernel_head = stub.memory(0x80010000, 16)
    scratch = title["GdbTestOnDemandResult"]
    scratch_old = stub.memory(scratch, 4)
    # Sampling profiler from gdb (spec/oxos_internal/52 §4.8): `monitor sample start`; it stays enabled after gdb disconnects (sampler_checks).
    lines_before = len(stub.lines)
    answer = stub.command(b"qRcmd," + b"sample start 1000 32 all".hex().encode())
    shown = [line for line in stub.lines[lines_before:] if line.startswith("OXOS-SAMPLE ")]
    report("monitor sample start 1000 32 all: starting (ring allocated once the title resumes)", answer == b"OK" and bool(shown) and
           re.match(r"OXOS-SAMPLE starting hz=1000 words=32 mode=all size=156 ring=0/0 ", shown[-1]) is not None, shown[-1] if shown else "no line")
    stub.send(b"c")
    stub.sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))  # closed with a reset, no D
    stub.sock.close()
    text, headers = read_debug_text(discovery_port, 0, 3.0)
    rounds = [int(n) for n in re.findall(r"gdb test: round (\d+) ", text)]
    report("gdb gone without a detach: the title runs on past its breakpoint (its rounds, read with OXOS-LOG? while it runs)",
           len(rounds) >= 5, f"rounds {rounds[:3]}...{rounds[-3:]} in {len(text)} bytes, {headers[:2]}")
    # The launch before this one printed rounds too: its last 2 KB are still in the ring, ahead of this launch's text (§4.6).
    report("... and the last launch's end is still read: its rounds come before this launch's (round 0 twice)", rounds.count(0) >= 2,
           f"rounds {rounds[:6]}, first answer {headers[:1]}")
    flags = re.findall(r"gdb test: round \d+ result \d+ kd (\d+) ", text)
    report("... and the title reads the kernel's debugger flags as no debugger again (KdDebuggerEnabled 0, KdDebuggerNotPresent 1)",
           len(flags) >= 2 and flags[-1] == "01", f"first {flags[:2]}, last {flags[-2:]}")
    answer = discover(discovery_port)
    report("discovery after it: attached=0 peer= held=0", " attached=0 peer= waiting=0 held=0 " in answer, answer)
    sampler_checks(discovery_port, code, report)
    gpu_sampler_checks(discovery_port, report)
    memory_checks(discovery_port, title, xbe_header, kernel_head, scratch, scratch_old, report)
    pmc_checks(discovery_port, report)
    thread_checks(discovery_port, title, report)
    switch_checks(discovery_port, title, report)
    info_checks(discovery_port, report)
    nv2a_checks(discovery_port, report)
    stub = Stub(net_port, network=True)
    stop = stub.command(b"?")
    report("a new connection stops the running title (SIGINT)", stop.startswith(b"T02"), stop[:40].decode(errors="replace"))
    stub.command(b"M%x,4:%s" % (crash_round, (0).to_bytes(4, "little").hex().encode()))  # the access violation at the end of this round (step 7)
    return stub


def write_extension(hdd, extension, network=False):
    """oxos_gdb.xos on the test disk, enabled in C:\\OXOS\\oxos_extensions.ini, with its oxos_gdb.ini: the title from the disc waits for gdb at its start
    (over the network with network: transport = network)."""
    q = Qcow2(hdd)
    w = FATXWriter(q, "C")
    w.makedirs("OXOS\\extensions")
    w.write_file("OXOS\\oxos_extensions.ini", b"[oxos_gdb]\r\nextension = oxos_gdb.xos\r\nenabled = yes\r\nlogging_enabled = yes\r\n")
    w.write_file("OXOS\\extensions\\oxos_gdb.xos", open(extension, "rb").read())
    w.write_file("OXOS\\extensions\\oxos_gdb.ini", b"wait_for_gdb = yes\r\ntitle = CdRom0\r\n" + (b"transport = network\r\n" if network else b""))
    q.save(hdd + ".new")
    os.replace(hdd + ".new", hdd)


def run(a, work, report):
    kernel_map = a.map
    wait_after = None if a.extension else map_symbol(kernel_map, "?WaitAfterBugCheck@?A0x*")
    title = title_symbols(os.path.join(a.title, "bin", "main.exe"), work)
    step, counter, main_at, crash_round = title["StepGdbTest"], title["GdbTestCounter"], title["main"], title["GdbTestCrashRound"]
    text_start = first_section(os.path.join(a.title, "bin", "main.exe"))
    title_code = text_range(os.path.join(a.title, "bin", "main.exe"))  # .text range for the stack scan's code= argument

    iso, cfg, hdd = (os.path.join(work, n) for n in ("test.iso", "xemu.toml", "hdd.qcow2"))
    mkxiso.write_image(iso, {"default.xbe": without_preload(open(os.path.join(a.title, "xbox", "default.xbe"), "rb").read(), "ondem")})
    shutil.copyfile(a.hdd, hdd)
    if a.extension:
        write_extension(hdd, a.extension, a.network)
    net_port = free_port()  # with --network: the host's end of xemu's port forward to the console's gdb port
    discovery_port = free_port()  # ... and of the UDP one to its discovery port (2161)
    open(cfg, "w").write(
        "[general]\nshow_welcome = false\nskip_boot_anim = true\n\n"
        "[sys]\nmem_limit = '64'\n\n[sys.files]\n"
        f"bootrom_path = '{os.path.abspath(a.mcpx_rom) if a.mcpx_rom else ''}'\nflashrom_path = '{os.path.abspath(a.bios)}'\n"
        f"eeprom_path = '{os.path.join(work, 'eeprom.bin')}'\ndvd_path = '{iso}'\nhdd_path = '{hdd}'\n" + XEMU_NO_PAD_BINDING
        + (f"\n[net]\nenable = true\nbackend = 'nat'\n[net.nat]\nforward_ports = [{{host = {net_port}, guest = 2159, protocol = 'tcp'}}, "
           f"{{host = {discovery_port}, guest = 2161, protocol = 'udp'}}]\n"
           if a.network else ""))
    port = free_port()
    log = open(os.path.join(work, "xemu.log"), "w")
    serial = f"file:{os.path.join(work, 'serial.log')}" if a.network else f"tcp:127.0.0.1:{port},server=on,wait=on,nodelay=on"
    proc = subprocess.Popen([a.xemu, "-config_path", cfg, "-device", "lpc47m157", "-serial", serial], stdout=log, stderr=subprocess.STDOUT,
                            env=xemu_env())
    stub = bridge = None
    try:
        if a.network:  # gdb straight to the console over xemu's network
            stub = Stub(net_port, network=True)
            answer = discovered = discover(discovery_port)
            report("discovery: 'OXOS-GDB?' on UDP 2161 answers the name, port, transport and kernel (spec/oxos_internal/52 §4.5)",
                   answer.startswith("oxos_gdb name=oxos-gdb ip=") and " port=2159 transport=network " in answer and " kernel=" in answer and
                   " title_id=" in answer and " title_name=" in answer, answer)
            report("discovery: the title held at its start for gdb (waiting=1 held=1), no gdb attached yet (attached=0 peer=)",
                   " attached=0 peer= waiting=1 held=1 " in answer, answer)
            report("discovery: the video mode, before the title's words (video=... video_aspect=..., spec/oxos_internal/52 §4.5)",
                   re.search(r" video=(off|(480i|576i|480p|720p|1080i|vga) video_aspect=(16:9|4:3))( widescreen_setting=(on|off))? title_id=", answer) is not None, answer)
            features = discovery_query(discovery_port, b"OXOS-FEATURES?")
            report("discovery: 'OXOS-FEATURES?' on UDP 2161 lists the debugger's features (spec/oxos_internal/52 §4.9)",
                   re.fullmatch(r"OXOS-FEATURES gdb=\d+\.\d+\.\d+ sample=2 mem=2 pmc=0 threads=1 switch=1 logtimes=1 memory=1 nv2a=1 gpusample=1 tsc_khz=733333", features) is not None, features)
        elif a.bridge:  # gdb's side as on the Modxo rig: gdb_bridge.py between gdb and the serial port
            gdb_port, bridge_log = free_port(), os.path.join(work, "bridge.log")
            bridge = subprocess.Popen([sys.executable, "-I", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools", "gdb_bridge.py"),
                                       "--tcp", f"127.0.0.1:{port}", "--port", str(gdb_port), "--out", bridge_log],
                                      stdout=subprocess.DEVNULL, stderr=open(os.path.join(work, "bridge.err"), "w"))
            stub = Stub(gdb_port, bridge_log)
        else:
            stub = Stub(port)
        kernel_code = (extension_start_checks if a.extension else boot_stop_checks)(stub, kernel_map, step, report)

        # 4. The title breakpoint, once the title runs.
        stop = continue_to_stop(stub, 150)
        eip = stop_eip(stop)
        report("title breakpoint hit (StepGdbTest)", stop.startswith(b"T05") and b"swbreak" in stop and eip == step,
               f"{stop[:60]!r}, eip {eip and hex(eip)}")

        float_checks(stub, "float registers before the title's first float instruction (save area)", report)
        if a.overflow:
            overflow_checks(stub, title, step, report)
            return

        # 5. Threads, a call, a single step.
        threads = stub.command(b"qfThreadInfo")
        count = len(threads[1:].split(b",")) if threads.startswith(b"m") else 0
        report("thread list (qfThreadInfo)", count >= 2, f"{count} threads")
        stub.command(b"z0,%x,1" % step)

        # A function called from the debugger, as gdb `call` does it: a return address and an argument below the stack pointer, esp and eip moved, a
        # breakpoint at the return address (main's start: it does not run again), then every register put back.
        saved = stub.command(b"g")
        esp = int.from_bytes(bytes.fromhex(saved[32:40].decode()), "little")
        frame = (esp - 0x40) & ~15
        wrote = stub.command(b"M%x,8:%s" % (frame, (main_at.to_bytes(4, "little") + (100).to_bytes(4, "little")).hex().encode()))
        stub.command(b"Z0,%x,1" % main_at)
        moved = stub.command(b"P4=%s" % frame.to_bytes(4, "little").hex().encode()) + stub.command(b"P8=%s" % step.to_bytes(4, "little").hex().encode())
        stub.send(b"c")
        stop = stub.reply(10)
        eax = stub.command(b"p0")
        counted = stub.memory(counter, 4)
        stub.command(b"z0,%x,1" % main_at)
        put_back = stub.command(b"G" + saved)
        report("a call from the debugger (StepGdbTest(100) returns 200)",
               wrote == b"OK" and moved == b"OKOK" and stop_eip(stop) == main_at and eax == (200).to_bytes(4, "little").hex().encode()
               and counted == (100).to_bytes(4, "little") and put_back == b"OK", f"{wrote!r} {moved!r} {stop[:40]!r} eax {eax!r} counter {counted!r}")
        stop = stub.command(b"s")
        eip = stop_eip(stop)
        report("single step", stop.startswith(b"T05") and eip is not None and eip != step, f"eip {eip and hex(eip)}")

        # A step over pushf (a break-in's or gdb's) must not leave the trap flag in the flags it pushed: popf would bring it back and trap with no step
        # asked for (an unhandled single step, a bug check: 2026-12-08). pushf; popf written below the stack pointer, stepped, everything put back.
        saved = stub.command(b"g")
        esp = int.from_bytes(bytes.fromhex(saved[32:40].decode()), "little")
        code = (esp - 0x800) & ~15
        old_code = stub.memory(code, 4)
        stub.command(b"M%x,4:9c9d9090" % code)
        stub.command(b"P8=%s" % code.to_bytes(4, "little").hex().encode())
        stop = stub.command(b"s")
        pushed = stub.memory(esp - 4, 4)
        flags = int.from_bytes(pushed, "little") if pushed else 0
        stub.command(b"G" + saved)
        stub.command(b"M%x,4:%s" % (code, old_code.hex().encode()))
        report("a step over pushf leaves no trap flag in the flags it pushed", stop_eip(stop) == code + 1 and pushed is not None and not flags & 0x100,
               f"eip {stop_eip(stop) and hex(stop_eip(stop))}, pushed {flags:#x}")

        # 5a. Memory search on the console (qSearch:memory, gdb's `find`): the XBE header's magic at the title's base, the counter's value (100) at its
        # address, and a range without it; patterns are escaped as gdb sends them.
        def search(start, length, pattern):
            escaped = b"".join(bytes([0x7D, c ^ 0x20]) if c in b"#$}*" else bytes([c]) for c in pattern)
            return stub.command(b"qSearch:memory:%x;%x;" % (start, length) + escaped)
        header, value, missing = search(0x10000, 0x1000, b"XBEH"), search(counter, 0x40, (100).to_bytes(4, "little")), \
            search(counter + 4, 0x100, (100).to_bytes(4, "little"))
        report("memory search (qSearch:memory)", header == b"1,10000" and value == b"1,%x" % counter and missing == b"0",
               f"{header!r} {value!r} {missing!r}")

        # The library list, and watchpoints in pieces.
        libraries = read_libraries(stub)
        wanted = [b'name="oxoskrnl.elf"><segment address="0x80010000"'] + ([b'name="oxos_gdb.xos"'] if a.extension else [])
        report("library list (qXfer:libraries:read)", all(w in libraries for w in wanted), libraries[:200].decode(errors="replace"))
        answer = stub.command(b"qRcmd," + b"symbols main.exe".hex().encode())
        libraries = read_libraries(stub)
        report("monitor symbols main.exe: the title in the library list at its first section", answer == b"OK" and
               b'name="main.exe"><segment address="0x%x"' % text_start in libraries, libraries[-160:].decode(errors="replace"))
        stub.command(b"qRcmd," + b"symbols".hex().encode())
        # monitor info (spec/oxos_internal/51 §6.3): oxos_gdb's status line, as discovery answers it; a GDB=1 kernel's stub has none.
        lines_before = len(stub.lines)
        answer = stub.command(b"qRcmd," + b"info".hex().encode())
        info = [line for line in stub.lines[lines_before:] if "oxos_gdb name=" in line or "no status line" in line]
        expected = "oxos_gdb name=" if a.extension else "no status line here"
        report("monitor info: the status line", answer == b"OK" and any(expected in line and ("kernel=" in line or not a.extension) for line in info),
               info[-1][:160] if info else "no line")
        if a.extension:  # title= is the running title's XBE (spec/oxos_internal/52 §4.5), as title_id and title_name are
            report("monitor info: title= the running title's path", any(line.rstrip().endswith(" title=\\Device\\CdRom0\\default.xbe") for line in info),
                   info[-1][-80:] if info else "no line")
        # monitor display (spec/oxos_internal/51 §6.3): the frame buffer on screen, in the one-line form screenshot tools parse.
        lines_before = len(stub.lines)
        answer = stub.command(b"qRcmd," + b"display".hex().encode())
        display = [line for line in stub.lines[lines_before:] if line.startswith("framebuffer ")]
        # Then the aspect and (oxos_gdb) the console's widescreen setting; after `none`, the registers read.
        shown = re.fullmatch(r"framebuffer (none( start 0x[0-9a-f]+ .*)?|0x[0-9a-f]+ width \d+ height \d+ pitch \d+ format (X8R8G8B8|R5G6B5|X1R5G5B5) gpu "
                             r"(idle|busy put 0x[0-9a-f]+ get 0x[0-9a-f]+ status 0x[0-9a-f]+) aspect (16:9|4:3)( widescreen_setting (on|off))?)",
                             display[-1].rstrip()) if display else None
        report("monitor display: the frame buffer's address, size, pitch and format", answer == b"OK" and shown is not None,
               display[-1].rstrip() if display else "no line")
        if display:
            print(f"    {display[-1].rstrip()}", flush=True)
        if shown and shown.group(3):  # a screenshot tool's read: the first pixels through the GPU's view, 0xF0000000 + the address
            pixels = stub.command(b"m%x,40" % (0xF0000000 + int(display[-1].split()[1], 16)))
            report("monitor display: its pixels readable at 0xF0000000 + the address", len(pixels) == 128 and not pixels.startswith(b"E"), pixels[:16])
            if a.network:  # a screenshot's read speed (informational): 256 KB of the frame in the largest 'm' reads the stub takes
                base, total, chunk, started = 0xF0000000 + int(display[-1].split()[1], 16), 256 * 1024, 0xFFE, time.time()
                for offset in range(0, total, chunk):
                    stub.command(b"m%x,%x" % (base + offset, min(chunk, total - offset)))
                print(f"    'm' reads: {total // 1024 / (time.time() - started):.0f} KB/s", flush=True)
                # 'x' (binary, network only, qSupported binary-upload): the same bytes as 'm', faster.
                supported = stub.command(b"qSupported")
                first = bytes.fromhex(stub.command(b"m%x,1000" % base).decode())
                binary = stub.command(b"x%x,1000" % base)
                unescaped, i = bytearray(), 1
                while i < len(binary):
                    unescaped.append(binary[i + 1] ^ 0x20 if binary[i] == 0x7D else binary[i])
                    i += 2 if binary[i] == 0x7D else 1
                report("binary memory reads (x): offered over the network, the same bytes as m", b"binary-upload+" in supported and binary[:1] == b"b"
                       and len(first) == 0x1000 and first.startswith(bytes(unescaped)) and len(unescaped) > 0, f"{supported!r} {binary[:16]!r}")
                started, offset = time.time(), 0
                while offset < total:
                    reply = stub.command(b"x%x,%x" % (base + offset, min(0x2000, total - offset)))
                    offset += len(reply) - 1 - reply.count(b"}")
                print(f"    'x' reads: {total // 1024 / (time.time() - started):.0f} KB/s", flush=True)
        if a.network:  # late ACK over TCP: no retransmission, which a pipelining client would take as the next reply (XODK under xemu, 2026-12-14)
            stub.send(b"x80010000,1000")  # read the raw socket: the splitter treats the PE header's \r\n as text
            time.sleep(1.5)               # identical copies are retransmissions of one reply, not replies to other requests
            raw = bytearray()
            stub.sock.settimeout(0.5)
            try:
                while chunk := stub.sock.recv(65536):
                    raw += chunk
            except socket.timeout:
                pass
            copies = re.findall(rb"\$([^#]*)#[0-9a-f]{2}", bytes(raw))
            after = stub.command(b"m80010000,2")
            report("late ACK over TCP: reply sent once, next request answered", len(copies) == 1 and copies[0][:3] == b"bMZ"
                   and after == b"4d5a", f"{len(copies)} copies ({len(set(copies))} different), then {after!r}")
        pieces = stub.command(b"Z2,%x,4" % (counter + 1))
        too_long = stub.command(b"Z2,%x,10" % (counter + 1))
        removed = stub.command(b"z2,%x,4" % (counter + 1))
        report("watchpoints in pieces (unaligned: three registers; 16 bytes unaligned: refused)", pieces == b"OK" and too_long.startswith(b"E")
               and removed == b"OK", f"{pieces!r} {too_long!r} {removed!r}")

        request_checks(stub, kernel_map, title, report)

        if a.network:  # `monitor wait off` over oxos_gdb.ini's wait_for_gdb = yes: the next launch does not wait (checked in 5c)
            stub.command(b"qRcmd," + b"wait off".hex().encode())
        # 5b. Start the title again (vRun, no path): the console comes back with it, a library stop, and the breakpoint in the new launch.
        stub.command(b"Z0,%x,1" % step)
        answer = stub.command(b"vRun;")
        report("vRun: the stop reply", answer.startswith(b"T05"), answer[:40].decode(errors="replace"))
        stub.send(b"c")
        stop = stub.reply(120)
        report("the title started again: a library stop", stop.startswith(b"T05") and b"library:" in stop, stop[:60].decode(errors="replace"))
        stub.send(b"c")
        stop = stub.reply(60)
        eip = stop_eip(stop)
        report("the title breakpoint hit in the new launch", stop.startswith(b"T05") and b"swbreak" in stop and eip == step,
               f"{stop[:60]!r}, eip {eip and hex(eip)}")
        stub.command(b"z0,%x,1" % step)
        if a.network:
            stub = gone_client_checks(stub, net_port, discovery_port, step, crash_round, title_code, title, report)

        # 6. A write watchpoint.
        answer = stub.command(b"Z2,%x,4" % counter)
        report("write watchpoint set (Z2)", answer == b"OK", answer.decode(errors="replace"))
        stub.send(b"c")
        stop = stub.reply(30)
        watched = re.search(rb"watch:([0-9a-f]+)", stop)
        report("write watchpoint hit", stop.startswith(b"T05") and watched is not None and int(watched.group(1), 16) == counter,
               stop[:80].decode(errors="replace"))
        stub.command(b"z2,%x,4" % counter)

        # 7. The access violation, and the title's output.
        stub.send(b"c")
        stop = stub.reply(60)
        eip = stop_eip(stop)
        report("access violation: SIGSEGV in main", stop.startswith(b"T0b") and eip is not None and main_at <= eip < main_at + 0x200,
               f"{stop[:40]!r}, eip {eip and hex(eip)}")
        # The new launch's rounds (over the network, those after 5c's new connection, whichever they are).
        printed = "gdb test: round " if a.network else "gdb test: round 2 result 6"
        report("title's DbgPrint as O packets", any(printed in line for line in stub.lines))
        report("the title read the kernel's debugger flags as a debugger's while gdb was attached (kd 10 in its lines)",
               any(printed in line and " kd 10 " in line for line in stub.lines))
        if a.extension:  # oxos_gdb's entry in the extension list (spec/oxos_internal/34 §4.5, 51 §3.5): installed, listed, enabled, loaded, gdb attached
            line = next((line for line in stub.lines if printed in line and " debugger " in line), "")
            state = int(line.split()[-1], 16) if line else 0
            report("extension list: oxos_gdb loaded with gdb attached (OXOS_GDB_ATTACHED)", state & 0x1000F == 0x1000F, line or "no round 2 line")
            on, other = (0x00100000, 0x00200000) if a.network else (0x00200000, 0x00100000)  # OXOS_GDB_ON_NETWORK, OXOS_GDB_ON_SERIAL
            report(f"extension list: gdb attached over the {'network' if a.network else 'serial port'} (OXOS_GDB_ON_{'NETWORK' if a.network else 'SERIAL'})",
                   state & on != 0 and state & other == 0, line or "no round 2 line")
            report(f"extension list: OXOS_GDB_SERIAL_HOST {'clear (transport = network)' if a.network else 'set (gdb talks on the serial port)'}",
                   (state & 0x00400000 == 0) == a.network, line or "no round 2 line")
        if a.network:  # oxos_gdb's status line for dashboards (export 442, spec/oxos_internal/52 §8): its name and address, read from the kernel's list
            address = re.search(r" ip=(\S+)", discovered)
            entry = read_extension_entry(stub, kernel_map, "oxos_gdb")
            version = entry[100:124].split(b"\0")[0].decode(errors="replace") if entry else ""
            status = entry[144:208].split(b"\0")[0].decode(errors="replace") if entry else ""
            report("extension list: oxos_gdb's status line is its name and address (oxos_extension_set_status)",
                   address is not None and status == f"oxos-gdb.local {address.group(1)}:2159", repr(status))
            report("discovery: OXOS-FEATURES gdb= is the loaded extension's version (spec/oxos_internal/52 §4.9)",
                   bool(version) and features == f"OXOS-FEATURES gdb={version} sample=2 mem=2 pmc=0 threads=1 switch=1 logtimes=1 memory=1 nv2a=1 gpusample=1 tsc_khz=733333", f"{features!r} vs {version!r}")
        float_checks(stub, "float registers of the FPU's owner (processor)", report)

        # 8. Detach: the bug check ends in the stub, which answers a debugger that comes afterwards (a release kernel prints no bug-check line: wait).
        answer = stub.command(b"D")
        report("detach", answer == b"OK", answer.decode(errors="replace"))
        if a.extension:
            stub.read(5.0)
        else:
            stub.wait_line("*** bug check", 30)
        stub.read(2.0)
        stop = stub.command(b"?")
        eip = stop_eip(stop)
        in_stub = True if a.extension else eip is not None and wait_after <= eip < wait_after + 0x40  # the extension's addresses are not in the map
        report("after the bug check: SIGABRT in WaitAfterBugCheck", stop.startswith(b"T06") and in_stub, f"{stop[:40]!r}, eip {eip and hex(eip)}")

        # 9. The kernel's code, as at the first stop.
        for address, code in kernel_code.items():
            report(f"kernel code at {address:#x} unchanged", stub.memory(address, len(code)) == code)
    except (TimeoutError, ConnectionError, OSError) as e:
        report("the session went on to the end", False, str(e))
    finally:
        if bridge:
            bridge.terminate()
            try:
                bridge.wait(5)
            except subprocess.TimeoutExpired:
                bridge.kill()
        proc.terminate()
        try:
            proc.wait(5)
        except subprocess.TimeoutExpired:
            proc.kill()
        log.close()
        if stub:
            open(os.path.join(work, "gdb_lines.log" if a.network else "serial.log"), "w").write("\n".join(stub.lines) + "\n")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--bios", required=True, help="a GDB=1 GDB_WAIT=1 BIOS image (build/kernel/gdb_wait/bios.bin), or a release one with --extension")
    ap.add_argument("--map", required=True, help="its kernel's linker map (oxoskrnl.map)")
    ap.add_argument("--title", required=True, help="the gdb test title's build folder (build/tests/gdb_test_title_debug)")
    ap.add_argument("--hdd", required=True, help="a hard disk image with a dashboard (copied; without one the kernel stops at its no-disk error)")
    ap.add_argument("--extension", help="oxos_gdb.xos: put it on the disk, enabled, and debug through it (a release kernel)")
    ap.add_argument("--bridge", action="store_true", help="through tools/gdb_bridge.py, as gdb on the Modxo rig")
    ap.add_argument("--network", action="store_true", help="with --extension: over the network (transport = network), gdb straight to the console")
    ap.add_argument("--overflow", action="store_true", help="a short session of its own: the title uses up its stack, and the double fault stops in gdb")
    ap.add_argument("--mcpx-rom")
    ap.add_argument("--xemu", default=shutil.which("xemu") or os.path.expanduser("~/.local/bin/xemu"))
    a = ap.parse_args()
    work = tempfile.mkdtemp(prefix="xk-gdb-")
    failures = []

    def report(name, ok, detail=""):
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}" + (f" ({detail})" if detail and not ok else ""), flush=True)
        if not ok:
            failures.append(name)

    print(f"gdb stub test: {os.path.basename(a.bios)}", flush=True)
    start = time.time()
    run(a, work, report)
    if failures:
        print(f"RESULT: FAIL (logs in {work})")
        sys.exit(1)
    shutil.rmtree(work, ignore_errors=True)
    print(f"RESULT: PASS ({time.time() - start:.0f} s)")


if __name__ == "__main__":
    main()
