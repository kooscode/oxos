#!/usr/bin/env python3
"""Controller input test: boot a BIOS with the controller test title's disc, press every input of a virtual gamepad and check which Xbox controller input the
title receives for each.

The title (tests/controller_test_title) is built with XODK and keeps its state in a block with the signature "XKCTLTST"; this script finds it in a RAM dump (QMP
pmemsave) and then reads it through its virtual address after each press.

With --igs (oxos_igs.xos, a FATX --hdd), also the in-game shortcuts (spec/oxos_internal/48) on the same pad: the disk gets the extension with one shortcut,
BLACK + WHITE -> coldboot at once (launch_delay = 0); pressing it must power the console off and on (the title starts again: its report count starts over)
and log its line in C:\\OXOS\\log\\extensions.log. Then LT + RT + BACK + BLACK held 3.5 s, which no shortcut uses, must do the same through the kernel's last
resort (spec/oxos_internal/48 §5). Before them a second shortcut, LTHUMB + RTHUMB -> screenshot (§3.5): the title must go on afterwards, and once xemu has
stopped its screenshot_folder (C:\\OXOS\\test_shots\\one\\: two levels made, the trailing \\ dropped) must hold a 640x480 PNG of more than one
colour (every chunk's CRC checked, the image data inflated).

With --usb (oxos_usb.xos, a FATX --hdd; spec/oxos_internal/50), the extension takes the USB controller over: the title then reads xemu's controller through
the extension's own driver and the virtual controller it drives, so every check above goes through them; the shortcuts check that the kernel still sees the
pads' reports (oxos_pad_report).

With --remote-pad (oxos_gdb.xos, with --usb; spec/oxos_internal/50 §8.4, 52 §4.7), remote pads over the network with nothing at the PC's pad: xemu gets
a network with the debugger's discovery port forwarded, and "OXOS-PAD ..." datagrams alone must plug a second controller in (player 2), press A and move
its left stick, and unplug it ("off"); on player 1, the virtual gamepad's, a remote B must merge into that pad's reports.

usage: controller_test.py --bios BIOS --iso controller_test_title.iso [--mcpx-rom MCPX] [--hdd HDD] [--igs oxos_igs.xos] [--usb oxos_usb.xos]
       [--remote-pad oxos_gdb.xos] [--xemu PATH]
"""
import argparse, json, os, re, shutil, socket, struct, subprocess, sys, tempfile, time, zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from virtual_gamepad import VPAD_PRODUCT, VPAD_VENDOR, XEMU_PORT1_BINDING, VirtualPad  # noqa: E402
from qcow2 import Qcow2  # noqa: E402
from fatx import FATX, FATXWriter  # noqa: E402

ANALOG = ["A", "B", "X", "Y", "BLACK", "WHITE", "LT", "RT"]
DIGITAL = ["UP", "DOWN", "LEFT", "RIGHT", "START", "BACK", "LS", "RS"]
AXES = ["LX", "LY", "RX", "RY"]
SLOT_SIZE, SLOT_BASE, SLOTS = 64, 28, 4

# Host input (virtual pad control, value) -> the Xbox input it should produce (xemu's default pad mapping).
STEPS = [("A", 1, "A"), ("B", 1, "B"), ("X", 1, "X"), ("Y", 1, "Y"), ("RB", 1, "BLACK"), ("LB", 1, "WHITE"), ("LT", 255, "LT"), ("RT", 255, "RT"), ("HATY", -1,
    "UP"), ("HATY", 1, "DOWN"), ("HATX", -1, "LEFT"), ("HATX", 1, "RIGHT"), ("START", 1, "START"), ("BACK", 1, "BACK"), ("LS", 1, "LS"), ("RS", 1, "RS"), ("LX",
    -32768, "LX-"), ("LX", 32767, "LX+"), ("LY", -32768, "LY+"), ("LY", 32767, "LY-"), ("RX", -32768, "RX-"), ("RX", 32767, "RX+"), ("RY", -32768, "RY+"),
    ("RY", 32767, "RY-"),
]


def decode(report):
    """Active Xbox inputs in a 20-byte xid_gamepad_in report."""
    buttons = struct.unpack_from("<H", report, 2)[0]
    active = {DIGITAL[i] for i in range(8) if buttons & (1 << i)}
    active |= {ANALOG[i] for i in range(8) if report[4 + i] >= 0x80}
    for i, v in enumerate(struct.unpack_from("<4h", report, 12)):
        if v < -16000:
            active.add(AXES[i] + "-")
        elif v > 16000:
            active.add(AXES[i] + "+")
    return active


# xemu.toml lines for an unattended xemu: no vsync. With vsync on, xemu's frames wait for the screen's refresh, which a locked screen does not give, and the
# guest then ran so slowly that a 0.3 s press reached it only at the next one (test_controller, test_extensions and test_boot_video failed while the PC's screen
# was locked, 2026-11-24).
XEMU_UNATTENDED_DISPLAY = "[display.window]\nvsync = false\n\n"


def xemu_env(window=False):
    """Environment for an xemu that sees only the virtual pad, also while its window is not focused. Without window, xemu opens no window at all: SDL's
    offscreen video driver, which still renders on the PC's GPU (an unattended test must not put windows on the user's desktop, 2026-11-29); only what grabs
    xemu's window for pictures (tools/xemu_screenshot.py) asks for one. OXOS_XEMU_WINDOW=1 in the environment shows the window anyway, to watch a test."""
    offscreen = {} if window or os.environ.get("OXOS_XEMU_WINDOW") == "1" else {"SDL_VIDEODRIVER": "offscreen"}
    return dict(os.environ, **offscreen,
                # SDL ignores gamepads while the app has no focus unless told otherwise: without this, a test fails whenever focus moves elsewhere (e.g. back to
                # the terminal).
                SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS="1",
                # The user's own controllers would take controller port 1 and could press things mid-test.
                SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT=f"0x{VPAD_VENDOR:04x}/0x{VPAD_PRODUCT:04x}")


# Seconds a test waits for xemu to answer a QMP command. xemu answers within a second or two (a 64 MB pmemsave included), but now and then it freezes outright
# (every thread waiting, no CPU used, nothing answered), and a test waiting for the answer then waited for ever: a release build stood 7 hours (2026-11-18).
QMP_TIMEOUT = 60


def qmp(path, command, **arguments):
    """Send one QMP command to the xemu listening on path and return its answer (the whole reply: "return" or "error"). Without an answer within
    QMP_TIMEOUT seconds the test fails (exits), so the caller's cleanup stops xemu."""
    try:
        s = socket.socket(socket.AF_UNIX)
        s.settimeout(QMP_TIMEOUT)
        s.connect(path)
        f = s.makefile("rw")
        f.readline()
        for msg in ({"execute": "qmp_capabilities"}, {"execute": command, "arguments": arguments}):
            f.write(json.dumps(msg) + "\n")
            f.flush()
            while True:
                r = json.loads(f.readline())
                if "return" in r or "error" in r:
                    break
        s.close()
    except TimeoutError:  # converted here: callers catch OSError (TimeoutError's base) for other reasons
        sys.exit(f"  [FAIL] xemu: no answer to QMP {command} within {QMP_TIMEOUT} s (xemu froze)\nRESULT: FAIL")
    return r


class PadState:
    def __init__(self, sock, work):
        self.sock, self.dump = sock, os.path.join(work, "pad.bin")
        self.addr = None

    def locate(self):
        """Find the title's state block in physical RAM; returns True once found."""
        ram = os.path.join(os.path.dirname(self.dump), "ram.bin")
        out = qmp(self.sock, "pmemsave", val=0, size=0x4000000, filename=ram)
        if not os.path.exists(ram):
            sys.exit(f"pmemsave failed: {out}")
        data = open(ram, "rb").read()
        os.remove(ram)
        at = data.find(b"XKCTLTST\x01\x00\x00\x00")
        while at >= 0:  # copies of the title image (file cache) still hold Self = 0
            self.addr = struct.unpack_from("<I", data, at + 12)[0]
            if self.addr:
                return True
            at = data.find(b"XKCTLTST\x01\x00\x00\x00", at + 1)
        return False

    def read(self):
        qmp(self.sock, "memsave", val=self.addr, size=SLOT_BASE + SLOTS * SLOT_SIZE, filename=self.dump)
        return open(self.dump, "rb").read()

    def slots(self):
        d = self.read()
        out = []
        for s in range(SLOTS):
            o = SLOT_BASE + s * SLOT_SIZE
            present, uid, type_, reports = struct.unpack_from("<4I", d, o)
            out.append({"present": present, "type": type_, "reports": reports, "last": d[o + 16:o + 36]})
        return out


# The in-game shortcuts' test set-up (--igs): the extension, listed and logging, with one shortcut; with --usb, oxos_usb listed and logging too.
IGS_EXTENSIONS_INI = "[oxos_igs]\r\nextension = oxos_igs.xos\r\nenabled = yes\r\nlogging_enabled = yes\r\n"
USB_EXTENSIONS_INI = "[oxos_usb]\r\nextension = oxos_usb.xos\r\nenabled = yes\r\nlogging_enabled = yes\r\n"
IGS_INI = ("[test]\r\nbuttons = black + white\r\naction = coldboot\r\nlaunch_delay = 0\r\n"
           "[shot]\r\nbuttons = lthumb + rthumb\r\naction = screenshot\r\nscreenshot_folder = C:\\OXOS\\test_shots\\one\\\r\n"
           "toast_message = Screenshot Saved\r\n")
SHOT_FOLDER = "OXOS\\test_shots\\one"  # its screenshot_folder on C: (two levels made, the trailing \ dropped)
IGS_LOG_LINE = "[oxos_igs] [test] black + white: coldboot"


GDB_EXTENSIONS_INI = "[oxos_gdb]\r\nextension = oxos_gdb.xos\r\nenabled = yes\r\nlogging_enabled = yes\r\n"


def install_extensions(hdd, igs, usb, gdb=None):
    """oxos_igs.xos with its oxos_igs.ini (igs), oxos_usb.xos (usb) and oxos_gdb.xos over the network (gdb), and an oxos_extensions.ini listing them, on
    C: of the FATX disk hdd."""
    q = Qcow2(hdd)
    w = FATXWriter(q, "C")
    w.makedirs("OXOS\\extensions")
    w.write_file("OXOS\\oxos_extensions.ini", ((IGS_EXTENSIONS_INI if igs else "") + (USB_EXTENSIONS_INI if usb else "") +
                                               (GDB_EXTENSIONS_INI if gdb else "")).encode())
    if gdb:
        w.write_file("OXOS\\extensions\\oxos_gdb.ini", b"transport = network\r\n")
        w.write_file("OXOS\\extensions\\oxos_gdb.xos", open(gdb, "rb").read())
    if igs:
        w.write_file("OXOS\\extensions\\oxos_igs.ini", IGS_INI.encode())
        w.write_file("OXOS\\extensions\\oxos_igs.xos", open(igs, "rb").read())
    if usb:
        w.write_file("OXOS\\extensions\\oxos_usb.xos", open(usb, "rb").read())
    q.save(hdd + ".new")
    os.replace(hdd + ".new", hdd)


def report_count(state, slot):
    """The pad's report count in the title's state block, or None when the block cannot be read (its address not mapped) or the pad is gone."""
    try:
        s = state.slots()[slot]
    except struct.error:  # memsave wrote nothing: the address is not mapped
        return None
    return s["reports"] if s["present"] else None


def wait_for_restart(state, slot, seconds=90):
    """True once the title runs again after a power cycle. First the reboot, within 20 s: the pad's report count stops (xemu keeps the RAM through a power
    cycle, so the old block stays readable), falls, or cannot be read. Then a title's block whose count climbs again."""
    deadline = time.time() + 20
    last, still = report_count(state, slot), 0
    while time.time() < deadline:
        time.sleep(0.5)
        count = report_count(state, slot)
        still = still + 1 if count is not None and count == last else 0
        if count is None or (last is not None and count < last) or still >= 6:
            break
        last = count
    else:
        print(f"    no reboot within 20 s: the report count went on ({last})")
        return False
    deadline = time.time() + seconds
    while time.time() < deadline:
        time.sleep(3)
        try:
            if not state.locate():
                continue
        except struct.error:
            continue
        before = [report_count(state, i) for i in range(SLOTS)]
        time.sleep(1)
        after = [report_count(state, i) for i in range(SLOTS)]
        if any(b is not None and a is not None and a > b for b, a in zip(before, after)):
            return True
    print(f"    the title did not start again within {seconds} s")
    return False


def wait_for_pad(state, seconds=60):
    """The slot of the first pad reporting (more than 50 reports), or None."""
    deadline = time.time() + seconds
    while time.time() < deadline:
        try:
            for i, s in enumerate(state.slots()):
                if s["present"] and s["reports"] > 50:
                    return i
        except struct.error:  # not mapped for a moment
            pass
        time.sleep(1)
    return None


def check_shortcuts(pad, state, slot):
    """The in-game shortcut and the kernel's last resort (--igs); True when both power-cycled the console (the log line is checked once xemu has stopped,
    check_shortcut_log)."""
    ok = True
    # The screenshot shortcut first (the title is held still for it, then goes on): the pad must still reach the title afterwards.
    for control in ("LS", "RS"):
        pad.set(control, 1)
    time.sleep(0.5)
    for control in ("LS", "RS"):
        pad.set(control, 0)
    time.sleep(4)
    pad.set("A", 1)
    time.sleep(0.5)
    resumed = "A" in decode(state.slots()[slot]["last"])
    pad.set("A", 0)
    time.sleep(0.5)
    ok &= resumed
    print(f"  [{'PASS' if resumed else 'FAIL'}] in-game shortcut LTHUMB + RTHUMB -> screenshot: the title goes on afterwards (A reaches it)")
    for name, controls, hold in (("in-game shortcut BLACK + WHITE -> coldboot", ("RB", "LB"), 0.5),
                                 ("the kernel's last resort: LT + RT + BACK + BLACK held 3 s", ("LT", "RT", "BACK", "RB"), 3.5)):
        for control in controls:
            pad.set(control, 255 if control in ("LT", "RT") else 1)
        time.sleep(hold)
        for control in controls:
            pad.set(control, 0)
        restarted = wait_for_restart(state, slot)
        slot = wait_for_pad(state) if restarted else slot
        passed = restarted and slot is not None
        ok &= passed
        print(f"  [{'PASS' if passed else 'FAIL'}] {name}: the console powered off and on, the title started again")
        if slot is None:
            return False
    return ok


def read_png(data):
    """(width, height, rows of RGB bytes) of a PNG as oxos_igs writes it (8-bit RGB, filter 0), every chunk's CRC checked; None when it is not one."""
    if not data or data[:8] != b"\x89PNG\r\n\x1a\n":
        return None
    at, idat, width, height = 8, b"", 0, 0
    while at < len(data):
        length, kind = struct.unpack(">I4s", data[at:at + 8])
        body = data[at + 8:at + 8 + length]
        if struct.unpack(">I", data[at + 8 + length:at + 12 + length])[0] != zlib.crc32(kind + body):
            return None
        if kind == b"IHDR":
            width, height = struct.unpack(">II", body[:8])
        elif kind == b"IDAT":
            idat += body
        at += 12 + length
    raw = zlib.decompress(idat)
    rows = [raw[y * (1 + width * 3) + 1:(y + 1) * (1 + width * 3)] for y in range(height)]
    return width, height, rows


def check_shortcut_log(hdd):
    """The shortcuts' lines in C:\\OXOS\\log\\extensions.log and the screenshot's PNG in its folder, read once xemu has written the disk and
    stopped."""
    disk = FATX(Qcow2(hdd), "C")
    log = (disk.read_file("OXOS\\log\\extensions.log") or b"").decode("latin-1").split("\r\n")
    logged = IGS_LOG_LINE in log
    print(f"  [{'PASS' if logged else 'FAIL'}] C:\\OXOS\\log\\extensions.log: '{IGS_LOG_LINE}'")
    shots = [e for e in (disk.listdir(disk.lookup(SHOT_FOLDER)[2]) if disk.lookup(SHOT_FOLDER) else [])
             if re.fullmatch(r"oxos_screenshot_\d{4}-\d\d-\d\d_\d\d-\d\d-\d\d[b-z]?\.png", e[0])]
    picture = read_png(disk.read_file(SHOT_FOLDER + "\\" + shots[0][0])) if shots else None
    colours = len({bytes(row[x:x + 3]) for row in picture[2][::8] for x in range(0, len(row), 24)}) if picture else 0
    saved = picture is not None and picture[:2] == (640, 480) and colours > 1
    shot_line = [line for line in log if line.startswith("[oxos_igs] [shot] screenshot ")]
    print(f"  [{'PASS' if saved else 'FAIL'}] C:\\{SHOT_FOLDER}: {shots[0][0] if shots else 'no PNG'}"
          f"{f', {picture[0]}x{picture[1]}, {colours} colours sampled' if picture else ''}; log: {shot_line[-1] if shot_line else 'no line'}")
    return logged and saved


def send_pad(port, request, seconds=1.0):
    """request ("port=2 buttons=a") sent as OXOS-PAD every 50 ms for seconds, as a tool holds a state; the last answer."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(0.05)
    answer, deadline = "", time.time() + seconds
    try:
        while time.time() < deadline:
            s.sendto(b"OXOS-PAD " + request.encode(), ("127.0.0.1", port))
            try:
                answer = s.recvfrom(512)[0].decode(errors="replace").strip()
            except socket.timeout:
                pass
    finally:
        s.close()
    return answer


def check_remote_pad(state, slot, port):
    """Remote pads through the debugger's OXOS-PAD (spec/oxos_internal/52 §4.7): a second controller from datagrams alone, and a merge into the real pad."""
    ok = True
    deadline = time.time() + 90  # the debugger's network: DHCP from xemu's NAT
    while time.time() < deadline and not send_pad(port, "port=2", 1.0).endswith(" ok"):
        pass
    answer = send_pad(port, "port=2 buttons=a", 2.0)
    others = [i for i, sl in enumerate(state.slots()) if sl["present"] and i != slot]
    held = decode(state.slots()[others[0]]["last"]) if others else set()
    passed = answer == "OXOS-PAD port=2 ok" and len(others) == 1 and held == {"A"}
    ok &= passed
    print(f"  [{'PASS' if passed else 'FAIL'}] OXOS-PAD port=2 buttons=a: a second controller plugged in, A held ({answer!r}, slots {others}, {sorted(held)})")
    if others:
        send_pad(port, "port=2 lx=-32768", 1.0)
        held = decode(state.slots()[others[0]]["last"])
        passed = held == {"LX-"}
        ok &= passed
        print(f"  [{'PASS' if passed else 'FAIL'}] OXOS-PAD port=2 lx=-32768: its left stick ({sorted(held)})")
    answer = send_pad(port, "port=2 off", 0.2)
    time.sleep(2)
    gone = not any(sl["present"] for i, sl in enumerate(state.slots()) if i != slot)
    ok &= gone and answer == "OXOS-PAD port=2 off"
    print(f"  [{'PASS' if gone and answer == 'OXOS-PAD port=2 off' else 'FAIL'}] OXOS-PAD port=2 off: unplugged ({answer!r})")
    send_pad(port, "port=1 buttons=b", 1.5)
    held = decode(state.slots()[slot]["last"])
    send_pad(port, "port=1 off", 0.2)
    time.sleep(0.5)
    released = decode(state.slots()[slot]["last"])
    passed = held == {"B"} and not released and state.slots()[slot]["present"]
    ok &= passed
    print(f"  [{'PASS' if passed else 'FAIL'}] OXOS-PAD port=1 buttons=b: merged into the virtual gamepad's reports (held {sorted(held)}, after off "
          f"{sorted(released) or '-'})")
    answer = send_pad(port, "port=9 buttons=a", 0.2)
    passed = answer.startswith("OXOS-PAD error")
    ok &= passed
    print(f"  [{'PASS' if passed else 'FAIL'}] a bad request answered with an error ({answer!r})")
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bios", required=True)
    ap.add_argument("--mcpx-rom")
    ap.add_argument("--iso", required=True)
    ap.add_argument("--hdd")
    ap.add_argument("--xemu", default=shutil.which("xemu") or os.path.expanduser("~/.local/bin/xemu"))
    ap.add_argument("--hold", type=float, default=0.3, help="seconds each input is held")
    ap.add_argument("--igs", metavar="XOS", help="oxos_igs.xos: also test the in-game shortcuts and the kernel's last resort (needs --hdd)")
    ap.add_argument("--usb", metavar="XOS", help="oxos_usb.xos: the title reads the pad through the extension's virtual controller (needs --hdd)")
    ap.add_argument("--remote-pad", metavar="XOS", help="oxos_gdb.xos: also remote pads over the network (OXOS-PAD; needs --usb)")
    a = ap.parse_args()

    work = tempfile.mkdtemp(prefix="xk-pad-")
    sock, cfg, hdd = (os.path.join(work, n) for n in ("qmp.sock", "xemu.toml", "hdd.qcow2"))
    with socket.socket() as probe:  # the host's end of xemu's forward to the debugger's discovery port (--remote-pad)
        probe.bind(("127.0.0.1", 0))
        discovery = probe.getsockname()[1]
    if a.hdd:
        shutil.copyfile(a.hdd, hdd)
        if a.igs or a.usb:
            install_extensions(hdd, a.igs, a.usb, a.remote_pad)
    open(cfg, "w").write(
        "[general]\nshow_welcome = false\nskip_boot_anim = true\n\n" + XEMU_UNATTENDED_DISPLAY + "[sys.files]\n"
        f"bootrom_path = '{os.path.abspath(a.mcpx_rom) if a.mcpx_rom else ''}'\nflashrom_path = '{os.path.abspath(a.bios)}'\n"
        f"eeprom_path = '{os.path.join(work, 'eeprom.bin')}'\ndvd_path = '{os.path.abspath(a.iso)}'\n"
        + (f"hdd_path = '{hdd}'\n" if a.hdd else "") + XEMU_PORT1_BINDING
        + (f"\n[net]\nenable = true\nbackend = 'nat'\n[net.nat]\nforward_ports = [{{host = {discovery}, guest = 2161, protocol = 'udp'}}]\n"
           if a.remote_pad else ""))
    pad = VirtualPad()  # before xemu starts, so it is bound to a controller port at startup
    log = open(os.path.join(work, "xemu.log"), "w")
    env = xemu_env()
    proc = subprocess.Popen([a.xemu, "-config_path", cfg, "-qmp", f"unix:{sock},server,nowait"], stdout=log, stderr=subprocess.STDOUT, env=env)
    ok = False
    try:
        for _ in range(100):
            if os.path.exists(sock):
                break
            time.sleep(0.1)
        state = PadState(sock, work)
        deadline = time.time() + 60
        while not state.locate():
            if time.time() > deadline:
                sys.exit(f"controller test title did not start (logs in {work})")
            time.sleep(2)
        print(f"  controller test title running, state at {state.addr:#x}")
        while not any(sl["present"] and sl["reports"] > 50 for sl in state.slots()):
            if time.time() > deadline + 30:
                sys.exit(f"  [FAIL] no controller connected (logs in {work})")
            time.sleep(1)

        # Our pad's slot: the controller whose report shows START while it is held.
        slot = None
        for _ in range(20):
            pad.set("START", 1)
            time.sleep(a.hold)
            found = [i for i, s in enumerate(state.slots()) if s["present"] and "START" in decode(s["last"])]
            pad.set("START", 0)
            time.sleep(a.hold)
            if found:
                slot = found[0]
                break
            time.sleep(1)
        if slot is None:
            present = [s for s in state.slots() if s["present"]]
            sys.exit(f"  [FAIL] no controller reports the virtual pad ({len(present)} present; logs in {work})")
        print(f"  virtual pad is controller {slot + 1} (type {state.slots()[slot]['type']:#06x})")

        ok = True
        for control, value, expected in STEPS:
            pad.set(control, value)
            time.sleep(a.hold)
            held = decode(state.slots()[slot]["last"])
            pad.set(control, 0)
            time.sleep(a.hold)
            released = decode(state.slots()[slot]["last"])
            passed = held == {expected} and not released
            ok &= passed
            note = "" if passed else f"  (held: {sorted(held) or '-'}, after release: {sorted(released) or '-'})"
            print(f"  [{'PASS' if passed else 'FAIL'}] {control}={value} -> {expected}{note}")
        reports = state.slots()[slot]["reports"]
        print(f"  {reports} input reports received")
        if a.remote_pad and a.usb and a.hdd:
            ok &= check_remote_pad(state, slot, discovery)
        if a.igs and a.hdd:
            ok &= check_shortcuts(pad, state, slot)
    finally:
        proc.terminate()
        try:
            proc.wait(5)
        except subprocess.TimeoutExpired:
            proc.kill()
        log.close()
        pad.close()
    if a.igs and a.hdd and ok:
        ok &= check_shortcut_log(hdd)
    if os.path.exists(hdd):
        os.remove(hdd)
    print("RESULT:", "PASS" if ok else f"FAIL (logs in {work})")
    if ok:
        shutil.rmtree(work, ignore_errors=True)
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
