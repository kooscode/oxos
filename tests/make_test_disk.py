#!/usr/bin/env python3
"""The tests' hard disk: a copy of a disk image with C:\\OXOS\\oxos_settings.ini saying launch_dvd_at_boot = yes, so a test title in xemu's drive starts
at power-on as it did before the setting was off by default (spec/oxos_internal/36 §2). The source image is never written.

    python3 -I tests/make_test_disk.py SOURCE.qcow2 OUT.qcow2
"""
import os
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fatx import FATXWriter  # noqa: E402
from qcow2 import Qcow2  # noqa: E402

SETTINGS = "; tests/make_test_disk.py: the tests start the disc in xemu's drive\r\n[compatibility]\r\nlaunch_dvd_at_boot = yes\r\n"


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    source, out = sys.argv[1], sys.argv[2]
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    shutil.copyfile(source, out + ".tmp")
    q = Qcow2(out + ".tmp")
    w = FATXWriter(q, "C")
    w.makedirs("OXOS")
    w.write_file("OXOS\\oxos_settings.ini", SETTINGS.encode())
    q.save(out + ".new")
    os.remove(out + ".tmp")
    os.replace(out + ".new", out)


if __name__ == "__main__":
    main()
