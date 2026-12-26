#!/usr/bin/env python3
"""Make a release's ready-to-boot xemu disk from its zip: oxos_vX.Y.Z_xemu_disk.zip holding oxos_xemu_disk.qcow2.

usage: make_xemu_disk.py RELEASE_ZIP OUT_ZIP [--size 8G]

The disk (asked for by XODK's `xodk xemu setup`, user 2026-12-05): an exFAT disk (GPT, tests/exfat.py's writer) with the release zip's OXOS folder as
C:\\OXOS, exactly as it ships, except in C:\\OXOS\\oxos_settings.ini: dashboard_1 = C:\\OXOS\\apps\\xodk_dash.xbe (it boots into XODK Dash),
boot_video_enabled = no (test boots are cold boots), launch_dvd_at_boot = yes (a disc image loaded in xemu starts each time xemu starts, user
2026-12-14) and skip_disk_check = yes (a reset of xemu is a power cut, so the disk check would start at almost every start, user 2026-12-14). Empty
E:, X:, Y:, Z:, F:; the debugger off as shipped; no BIOS (xemu takes the zip's OXOS/bios/bios_vX.Y.Z.bin) and nothing from Microsoft. Built on the PC:
no xemu run, and the same zip always gives the same disk.
"""
import argparse, os, re, sys, tempfile, zipfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from exfat import Builder, parse_size  # noqa: E402
from reproducible_zip import add_file  # noqa: E402

XODK_DASH = r"C:\OXOS\apps\xodk_dash.xbe"


def xemu_settings(text):
    """The shipped oxos_settings.ini with XODK Dash as the first dashboard, the boot video off, a loaded disc started at power-on and no disk check."""
    text, dashboards = re.subn(r"(?m)^dashboard_1\s*=.*$", "dashboard_1 = " + XODK_DASH.replace("\\", "\\\\"), text)
    text, videos = re.subn(r"(?m)^boot_video_enabled\s*=.*$", "boot_video_enabled = no", text)
    text, discs = re.subn(r"(?m)^launch_dvd_at_boot\s*=.*$", "launch_dvd_at_boot = yes", text)
    text, checks = re.subn(r"(?m)^skip_disk_check\s*=.*$", "skip_disk_check = yes", text)
    if (dashboards, videos, discs, checks) != (1, 1, 1, 1):
        sys.exit(f"oxos_settings.ini: expected one dashboard_1, boot_video_enabled, launch_dvd_at_boot and skip_disk_check (found {dashboards}, {videos}, "
                 f"{discs}, {checks})")
    return text


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("release_zip")
    ap.add_argument("out_zip")
    ap.add_argument("--size", default="8G", help="the disk's size (default 8G)")
    a = ap.parse_args()
    disk = Builder(parse_size(a.size))
    files = 0
    with zipfile.ZipFile(a.release_zip) as z:
        for info in z.infolist():
            if not info.filename.startswith("OXOS/"):
                continue
            path = "/C/" + info.filename.rstrip("/")
            if info.is_dir():
                disk.add(path)
                continue
            data = z.read(info)
            if info.filename == "OXOS/oxos_settings.ini":
                data = xemu_settings(data.decode("latin-1")).encode("latin-1")
            disk.add(path, data)
            files += 1
    if not files:
        sys.exit(f"{a.release_zip}: no OXOS folder")
    with tempfile.TemporaryDirectory() as tmp:
        qcow2 = os.path.join(tmp, "oxos_xemu_disk.qcow2")
        disk.write(qcow2)
        with zipfile.ZipFile(a.out_zip, "w") as out:
            add_file(out, qcow2, "oxos_xemu_disk.qcow2")
    print(f"{a.out_zip}: {os.path.getsize(a.out_zip)} bytes, {files} files in C:\\OXOS, {a.size} exFAT disk")


if __name__ == "__main__":
    main()
