#!/usr/bin/env python3
"""DVD-video test: UDF is a kernel module that a title gets when it opens a DVD-video disc, and only then (spec/oxos_internal/43 §3).

The title (tests/dvd_video_title, XODK) is the dashboard of a test disk. It reads the disc in the drive at the cold boot, after a quick reboot, and after one
with the kernel modules' cache file deleted, and keeps what each run saw in a block with the signature "XKDVDVID", read here from xemu's RAM. The disc is a
DVD-video's (tests/mkudf.py), with --game-disc a game disc's file system with the same files (tests/mkxiso.py), which must never map the modules, or with
--data-disc one that is neither, for which they are mapped and given back.

usage: dvd_video_test.py --bios BIOS --xbe default.xbe --hdd HDD [--exfat] [--game-disc | --data-disc] [--mcpx-rom MCPX] [--xemu PATH]
"""
import argparse, os, shutil, struct, subprocess, sys, tempfile, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import exfat, mkudf, mkxiso  # noqa: E401,E402
from controller_test import XEMU_UNATTENDED_DISPLAY, qmp, xemu_env  # noqa: E402
from fatx import FATXWriter  # noqa: E402
from qcow2 import Qcow2  # noqa: E402
from virtual_gamepad import XEMU_NO_PAD_BINDING  # noqa: E402

MAGIC = b"XKDVDVID\x01\x00\x00\x00"
RUNS = 3
RUN = struct.Struct("<6I8s7I")
FIELDS = ("mapped_at_start free_at_start status stack_used mapped free file_system video_bytes video_sum block_end info_sum remount_sum "
          "low_memory_pages low_memory_error").split()
TIMEOUT = 120  # seconds for the console to start and the title to run three times
STATUS_UNRECOGNIZED_VOLUME = 0xC000014F
RARE_STATUS_ERROR = 193  # the stock kernel's answer for the title's rare status, 0xC000000A (tests/conformance_title/stock_status_to_error.txt)
LOOKUP_PAGES = 14  # the title's: free pages it leaves for that lookup; the modules' image and page table take 12, a second copy 11 more
SETTINGS = b"; dvd_video_test.py\r\n[dashboard]\r\ndashboard_1 = E:\\dvd_video_test\\default.xbe\r\n"
# The most pages a mounted DVD-video takes: the kernel modules' image (at most 128 KB, spec 43 §2: 11 pages today), its page table, the volume's pool.
MOST_PAGES = 16


def make_disk(source, path, xbe, on_exfat):
    """A copy of the FATX disk source with the title on E: as the dashboard, as an exFAT disk when asked."""
    disk = Qcow2(source)
    system, data = FATXWriter(disk, "C"), FATXWriter(disk, "E")
    system.makedirs("OXOS")
    if system.lookup("OXOS\\oxos_settings.ini"):
        system.delete_entry("OXOS\\oxos_settings.ini")
    system.write_file("OXOS\\oxos_settings.ini", SETTINGS)
    data.makedirs("dvd_video_test")
    data.write_file("dvd_video_test\\default.xbe", open(xbe, "rb").read())
    disk.save(path)
    if on_exfat:
        exfat.from_fatx(path, path + ".exfat", exfat.parse_size("64G"), exfat.parse_size("32K"))
        os.replace(path + ".exfat", path)


def read_results(sock, work):
    """The runs' results as dicts, or None while the title has not finished."""
    ram = os.path.join(work, "ram.bin")
    qmp(sock, "pmemsave", val=0, size=0x4000000, filename=ram)
    data = open(ram, "rb").read()
    os.remove(ram)
    at = data.find(MAGIC)
    while at >= 0:
        address, done = struct.unpack_from("<2I", data, at + len(MAGIC))
        if address and done == 1:  # address 0 in copies of the title's image (the file cache)
            return [dict(zip(FIELDS, RUN.unpack_from(data, at + len(MAGIC) + 8 + i * RUN.size))) for i in range(RUNS)]
        at = data.find(MAGIC, at + 1)
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bios", required=True)
    ap.add_argument("--xbe", required=True, help="the DVD-video test title's default.xbe (build/tests/dvd_video_title/xbox)")
    ap.add_argument("--hdd", required=True, help="a FATX disk image (copied, never written)")
    ap.add_argument("--exfat", action="store_true", help="the disk made an exFAT one first")
    ap.add_argument("--game-disc", action="store_true", help="the same files on a game disc's file system")
    ap.add_argument("--data-disc", action="store_true", help="a disc that is neither: an ISO 9660 volume")
    ap.add_argument("--mcpx-rom")
    ap.add_argument("--xemu", default=shutil.which("xemu") or os.path.expanduser("~/.local/bin/xemu"))
    a = ap.parse_args()

    work = tempfile.mkdtemp(prefix="xk-dvd-")
    sock, cfg, hdd, disc = (os.path.join(work, n) for n in ("qmp.sock", "xemu.toml", "hdd.qcow2", "disc.iso"))
    make_disk(a.hdd, hdd, a.xbe, a.exfat)
    if a.game_disc:
        mkxiso.write_image(disc, {"VIDEO_TS": mkudf.TREE["VIDEO_TS"]})
    elif a.data_disc:
        volume = bytearray(4 << 20)
        volume[16 * 2048:16 * 2048 + 7] = b"\x01CD001\x01"  # the volume descriptors: a primary one and the end of the list
        volume[17 * 2048:17 * 2048 + 7] = b"\xffCD001\x01"
        open(disc, "wb").write(volume)
    else:
        mkudf.build(disc)
    open(cfg, "w").write(
        "[general]\nshow_welcome = false\nskip_boot_anim = true\n\n" + XEMU_UNATTENDED_DISPLAY + "[sys]\nmem_limit = '64'\n\n[sys.files]\n"
        f"bootrom_path = '{os.path.abspath(a.mcpx_rom) if a.mcpx_rom else ''}'\nflashrom_path = '{os.path.abspath(a.bios)}'\n"
        f"eeprom_path = '{os.path.join(work, 'eeprom.bin')}'\ndvd_path = '{disc}'\nhdd_path = '{hdd}'\n" + XEMU_NO_PAD_BINDING)
    log = open(os.path.join(work, "xemu.log"), "w")
    proc = subprocess.Popen([a.xemu, "-config_path", cfg, "-qmp", f"unix:{sock},server,nowait"], stdout=log, stderr=subprocess.STDOUT, env=xemu_env())
    runs = None
    try:
        deadline = time.time() + TIMEOUT
        while time.time() < deadline and not runs:
            time.sleep(2)
            if os.path.exists(sock):
                runs = read_results(sock, work)
    finally:
        proc.terminate()
        try:
            proc.wait(5)
        except subprocess.TimeoutExpired:
            proc.kill()
        log.close()
        os.remove(hdd)

    name = ("a game disc" if a.game_disc else "a data disc" if a.data_disc else "a DVD-video") + (", exFAT disk" if a.exfat else ", FATX disk")
    checks = {"the title ran three times": bool(runs)}
    if runs:
        video, info = (mkudf.TREE["VIDEO_TS"][n] for n in ("VTS_01_1.VOB", "VIDEO_TS.IFO"))
        expected = {"video_bytes": len(video), "video_sum": mkxiso.checksum(video), "info_sum": mkxiso.checksum(info), "remount_sum": mkxiso.checksum(info)}
        good = [r["status"] == 0 and all(r[k] == v for k, v in expected.items()) for r in runs]
        for i, r in enumerate(runs):
            print(f"  run {i + 1}: modules mapped {r['mapped_at_start']} -> {r['mapped']}, free pages {r['free_at_start']} -> {r['free']}, "
                  f"first open {r['status']:#x} ({r['stack_used']} bytes of stack), a 32 MB block ends at {r['block_end']:#x}")
        cold, warm, no_cache = runs
        # The block an XDK title's Direct3D takes ends where it does without a disc: at the top of contiguous memory, below the GPU's instance memory.
        checks["a 32 MB contiguous block still fits at the top of memory (every run)"] = all(r["block_end"] == 0x3FE0000 for r in runs)
        if a.game_disc or a.data_disc:
            for r in runs:
                print(f"  a status lookup with {r['low_memory_pages']} pages free: error {r['low_memory_error']}")
            checks[f"a rare status is looked up with {LOOKUP_PAGES} pages free"] = \
                all(0 < r["low_memory_pages"] <= LOOKUP_PAGES and r["low_memory_error"] == RARE_STATUS_ERROR for r in (cold, warm))
        if a.game_disc:
            checks["its files read right in every run"] = all(good)
            checks["the kernel modules were never mapped"] = not any(r["mapped_at_start"] or r["mapped"] for r in runs)
        elif a.data_disc:
            checks["it is not recognised in any run"] = all(r["status"] == STATUS_UNRECOGNIZED_VOLUME for r in runs)
            checks["the kernel modules are given back after each try, with their memory"] = \
                not any(r["mapped"] for r in runs) and all(r["free_at_start"] - r["free"] <= 1 for r in runs)  # 1: the file cache may take a page
        else:
            checks["the first title after power-on starts with the disc mounted by the launch"] = cold["mapped_at_start"] == 1
            used = warm["free_at_start"] - warm["free"]
            checks["its files read right at the cold boot and after a quick reboot, again after a dismount"] = good[0] and good[1]
            checks["its file system is UDF's"] = all(r["file_system"][:4] == b"UDFX" for r in (cold, warm))
            checks["the kernel modules are gone when the title has ended, and mapped once the disc is opened"] = \
                not warm["mapped_at_start"] and warm["mapped"] == 1 and not no_cache["mapped_at_start"]
            checks[f"the disc takes {used} pages while it is mounted (at most {MOST_PAGES})"] = 0 < used <= MOST_PAGES
            checks["the next title gets them back"] = no_cache["free_at_start"] == warm["free_at_start"]
            checks["without the kernel modules' cache the disc is not recognised, and takes nothing"] = \
                no_cache["status"] == STATUS_UNRECOGNIZED_VOLUME and not no_cache["mapped"] and no_cache["free"] == no_cache["free_at_start"]
            checks["the first open leaves a quarter of a default kernel stack free"] = all(0 < r["stack_used"] <= 0x3000 * 3 // 4 for r in runs)
    for text, passed in checks.items():
        print(f"  [{'PASS' if passed else 'FAIL'}] DVD-video ({name}): {text}")
    ok = all(checks.values())
    print("RESULT:", "PASS" if ok else f"FAIL (logs in {work})")
    if ok:
        shutil.rmtree(work, ignore_errors=True)
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
