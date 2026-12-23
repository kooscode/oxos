#!/usr/bin/env python3
"""Packs a release's debug symbols zip, oxos_vVERSION_debug_symbols.zip (spec/oxos_internal/53 §11): the DWARF debug info of every kernel in the release and
of the extensions OXOS ships, and tools/oxos_crash_dump.py, which reads a crash dump with them. Users never need it; whoever reads their crash dumps does.

usage: make_debug_symbols.py --version X.Y.Z --out ZIP --readme README.md --tool oxos_crash_dump.py
                             --kernel IMAGE=BUILD_DIR ... --extension NAME.dwarf.elf ...

In the zip, under oxos_vX.Y.Z_debug_symbols/:
  README.md                  how to read a crash dump (kernel/settings/debug_symbols_readme.md, the version filled in)
  symbols.json               which kernel is which: each BIOS image's kernel by the PE time stamp and checksum the dump's header records (spec 53 §7)
  kernels/IMAGE/             oxoskrnl.dwarf.elf and kernel_modules.dwarf.elf (the kernel and its modules with their debug info, as ELF for gdb), their maps
  extensions/NAME.dwarf.elf  OXOS's extensions with their debug info
  oxos_crash_dump.py         the dump reader
The debug info names source files under /oxos (the repository's root, -fdebug-prefix-map): the reader maps that to a checkout of the release's tag.
"""
import argparse, json, os, struct, sys, zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from reproducible_zip import add_data, add_file  # noqa: E402

KERNEL_FILES = ["oxoskrnl.dwarf.elf", "oxoskrnl.map", "kernel_modules.dwarf.elf", "kernel_modules.map"]


def pe_stamp(path):
    """The PE time stamp and checksum of a kernel image: what the kernel's header in memory holds, and so the dump's header."""
    data = open(path, "rb").read()
    nt = struct.unpack_from("<I", data, 0x3C)[0]
    return struct.unpack_from("<I", data, nt + 8)[0], struct.unpack_from("<I", data, nt + 24 + 64)[0]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--version", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--readme", required=True)
    ap.add_argument("--tool", required=True)
    ap.add_argument("--kernel", action="append", default=[], metavar="IMAGE=BUILD_DIR")
    ap.add_argument("--extension", action="append", default=[], metavar="NAME.dwarf.elf")
    a = ap.parse_args()
    top = f"oxos_v{a.version}_debug_symbols"
    manifest = {"version": a.version, "source_root": "/oxos", "kernels": [], "extensions": {}}
    with zipfile.ZipFile(a.out, "w") as z:
        for entry in a.kernel:
            image, build = entry.split("=", 1)
            missing = [f for f in KERNEL_FILES if not os.path.exists(os.path.join(build, f))]
            if missing:
                sys.exit(f"make_debug_symbols.py: {build} has no {', '.join(missing)}")
            stamp, checksum = pe_stamp(os.path.join(build, "oxoskrnl.exe"))
            folder = f"kernels/{image}"
            for name in KERNEL_FILES:
                add_file(z, os.path.join(build, name), f"{top}/{folder}/{name}")
            manifest["kernels"].append({"image": image, "time_stamp": f"{stamp:#010x}", "checksum": f"{checksum:#x}", "folder": folder})
        for path in a.extension:
            name = os.path.basename(path)[:-len(".dwarf.elf")]
            add_file(z, path, f"{top}/extensions/{name}.dwarf.elf")
            manifest["extensions"][name] = f"extensions/{name}.dwarf.elf"
        add_data(z, f"{top}/symbols.json", json.dumps(manifest, indent=2) + "\n")
        add_data(z, f"{top}/README.md", open(a.readme).read().replace("@VERSION@", a.version), path=a.readme)
        add_file(z, a.tool, f"{top}/oxos_crash_dump.py")
    print(f"{a.out}: {len(manifest['kernels'])} kernels, {len(manifest['extensions'])} extensions, {os.path.getsize(a.out) // 1024} KB")


if __name__ == "__main__":
    main()
