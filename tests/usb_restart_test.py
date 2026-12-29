#!/usr/bin/env python3
"""USB restart test: a title that stops its USB driver and starts it again must find the controller each time (spec/oxos_internal/50 §6.1).

The title (tests/usb_restart_title, XODK) restarts the driver six times and keeps the count of controllers each start found in a block with the signature
"XKUSBRST", read here from xemu's RAM. With --usb the controller is oxos_usb.xos's virtual one; without it, xemu's own.

usage: usb_restart_test.py --bios BIOS --iso usb_restart_title.iso --hdd HDD [--mcpx-rom MCPX] [--usb oxos_usb.xos] [--xemu PATH]
"""
import argparse, os, shutil, struct, subprocess, sys, tempfile, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from controller_test import XEMU_PORT1_BINDING, XEMU_UNATTENDED_DISPLAY, VirtualPad, install_extensions, qmp, xemu_env  # noqa: E402

MAGIC = b"XKUSBRST\x01\x00\x00\x00"
ROUNDS = 6
TIMEOUT = 90  # seconds for the console to start and the title to finish


def read_results(sock, work):
    """The title's results (searches, rounds, found[], done), or None while it does not run."""
    ram = os.path.join(work, "ram.bin")
    qmp(sock, "pmemsave", val=0, size=0x4000000, filename=ram)
    data = open(ram, "rb").read()
    os.remove(ram)
    at = data.find(MAGIC)
    while at >= 0:
        address, searches, rounds, *found, done = struct.unpack_from(f"<3I{ROUNDS}II", data, at + len(MAGIC))
        if address:  # 0 in copies of the title's image (the file cache)
            return searches, rounds, found, done
        at = data.find(MAGIC, at + 1)
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bios", required=True)
    ap.add_argument("--iso", required=True)
    ap.add_argument("--hdd", required=True)
    ap.add_argument("--mcpx-rom")
    ap.add_argument("--usb", metavar="XOS", help="oxos_usb.xos: the title reads the pad through the extension's virtual controller")
    ap.add_argument("--xemu", default=shutil.which("xemu") or os.path.expanduser("~/.local/bin/xemu"))
    a = ap.parse_args()

    work = tempfile.mkdtemp(prefix="xk-usb-")
    sock, cfg, hdd = (os.path.join(work, n) for n in ("qmp.sock", "xemu.toml", "hdd.qcow2"))
    shutil.copyfile(a.hdd, hdd)
    if a.usb:
        install_extensions(hdd, None, a.usb)
    open(cfg, "w").write(
        "[general]\nshow_welcome = false\nskip_boot_anim = true\n\n" + XEMU_UNATTENDED_DISPLAY + "[sys.files]\n"
        f"bootrom_path = '{os.path.abspath(a.mcpx_rom) if a.mcpx_rom else ''}'\nflashrom_path = '{os.path.abspath(a.bios)}'\n"
        f"eeprom_path = '{os.path.join(work, 'eeprom.bin')}'\ndvd_path = '{os.path.abspath(a.iso)}'\nhdd_path = '{hdd}'\n" + XEMU_PORT1_BINDING)
    pad = VirtualPad()  # before xemu starts, so it is bound to a controller port at startup
    log = open(os.path.join(work, "xemu.log"), "w")
    proc = subprocess.Popen([a.xemu, "-config_path", cfg, "-qmp", f"unix:{sock},server,nowait"], stdout=log, stderr=subprocess.STDOUT, env=xemu_env())
    results = None
    try:
        deadline = time.time() + TIMEOUT
        while time.time() < deadline and not (results and results[3]):
            time.sleep(2)
            if os.path.exists(sock):
                results = read_results(sock, work)
    finally:
        proc.terminate()
        try:
            proc.wait(5)
        except subprocess.TimeoutExpired:
            proc.kill()
        log.close()
        pad.close()
        os.remove(hdd)
    searches, rounds, found, done = results or (0, 0, [0] * ROUNDS, 0)
    checks = {f"the title ran and finished ({rounds} of {ROUNDS} restarts)": done == 1,
              f"its first starts find the controller (start {searches or 'none'})": searches > 0,
              f"every restart of its USB driver finds it again (found: {found})": found == [1] * ROUNDS}
    for text, passed in checks.items():
        print(f"  [{'PASS' if passed else 'FAIL'}] USB restart{' through oxos_usb' if a.usb else ''}: {text}")
    ok = all(checks.values())
    print("RESULT:", "PASS" if ok else f"FAIL (logs in {work})")
    if ok:
        shutil.rmtree(work, ignore_errors=True)
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
