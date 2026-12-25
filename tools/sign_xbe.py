#!/usr/bin/env python3
"""Signs an XBE with the homebrew key: sign_xbe.py XBEDUMP INPUT.xbe OUTPUT.xbe

XBEDUMP is the xbe binary built from XboxDev/xbedump (GPL-2.0; make -C kernel xbedump). Its -habibi option writes each section's SHA-1 digest into its
section header, allows every media type, and signs the header with the homebrew key (RSA-2048): the key softmod loaders put in place of the kernel's
before they start an XBE. The entry point and kernel thunk keys stay the retail ones, so a kernel that checks no signature starts the signed XBE as before.

The signed file is verified with xbedump (digests and signature) before OUTPUT is written, and replaces OUTPUT in one step.
"""

import os
import subprocess
import sys
import tempfile

TOOL_SECONDS = 60                           # limit for one xbedump run
INTEGRITY_OK = "XBE file integrity:    OK"  # xbedump: every section digest matches
SIGNATURE_OK = "2048 RSA Signature:    pass"  # xbedump: the header signature verifies with the key


def run_xbedump(xbedump, folder, arguments):
    """Runs xbedump in FOLDER (it writes out.xbe into its working directory) and returns its output; exits on a failure."""
    result = subprocess.run([xbedump] + arguments, cwd=folder, capture_output=True, text=True, errors="replace", timeout=TOOL_SECONDS)
    if result.returncode != 0:
        sys.exit(f"sign_xbe: xbedump {' '.join(arguments)} failed:\n{result.stdout}{result.stderr}")
    return result.stdout


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    xbedump, source, target = (os.path.abspath(path) for path in sys.argv[1:])
    with open(source, "rb") as file:
        if file.read(4) != b"XBEH":
            sys.exit(f"sign_xbe: {source} is not an XBE")
    with tempfile.TemporaryDirectory() as folder:
        run_xbedump(xbedump, folder, [source, "-habibi"])
        signed = os.path.join(folder, "out.xbe")
        if not os.path.isfile(signed):
            sys.exit("sign_xbe: xbedump wrote no out.xbe")
        report = run_xbedump(xbedump, folder, [signed, "-vh", "-shabibi"])
        if INTEGRITY_OK not in report or SIGNATURE_OK not in report:
            sys.exit(f"sign_xbe: the signed XBE does not verify:\n{report}")
        os.makedirs(os.path.dirname(target), exist_ok=True)
        partial = target + ".new"
        with open(signed, "rb") as file, open(partial, "wb") as out:
            out.write(file.read())
        os.replace(partial, target)


if __name__ == "__main__":
    main()
