#!/usr/bin/env python3
"""Pack a kernel PE into an MCPX 1.0 BIOS image, reusing the base image's init tables and 2BL.

usage: mkbios.py --base BIOS.bin --mcpx-rom MCPX.bin --kernel oxoskrnl.exe --out bios.bin
                 [--flat-kernel OUT.exe] [--splash SVG]
       mkbios.py --open --xcodes X.bin --loader BL.bin --reset RESET.bin --cromwell DIR --kernel oxoskrnl.exe
                 --out bios.bin [--flat-kernel OUT.exe] [--splash SVG] [--size 256K|1M|1M-large-kernel]

The second form builds the open image (no Microsoft parts, no MCPX dump needed; spec/stock/01 §5), see build_open().

Layout (one 256 KiB bank, see spec/stock/00):
  [0, inittblSize)              init tables + X-codes (kept from the base image)
  [kstart, dstart)              kernel: RC4(kernel key, LDI stream of LZX frames)
  [dstart, 0x39E00)             kernel .data initializer (plaintext)
  [0x39E00, 0x3FE00)            2BL, RC4(MCPX 1.0 key); boot params + digest updated here
The kernel is flattened (file offset == RVA, .data incl. BSS stored in full) and its DOS-header fields 0x28..0x37 describe the .data copy used by quick reboot
(spec/stock/02 §1).

Boot splash (optional): the second 256 KiB bank of a 1 MiB image (flash offset 0x40000, 0xFFF40000) holds
  "XKSPLASH", u32 version 2, u32 length, u32 CRC-32, then the vector scene tools/svg_splash.py makes from an SVG. The open image also keeps a copy in each boot
  bank when it fits (see build_open), for 256 KiB images.
The boot ROM reads banks 0 (init table at 0xFF000000) and 3 only; the kernel shows the image when the header is valid and falls back to its drawn emblem
otherwise (spec/oxos_internal/00_boot_splash.md).

LZX: tools/lzx.py compresses each 32 KiB frame as one verbatim block (window 2^17, like the stock 2BL stream); its own decoder checks the result before the
image is written.
"""
import argparse, hashlib, os, struct, sys, zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lzx  # noqa: E402

BANK = 0x40000
FLASH_BASE = 0xFFFC0000
OFF_2BL, LEN_2BL = 0x39E00, 0x6000
BLDR_PARAMS, BLDR_KEYS, BLDR_MAGIC = 0x5FDC, 0x6C, 0x7854794A
FRAME = 0x8000
XBOX_SUBSYSTEM = 14


# --- Building blocks: RC4, the flattened kernel, the LZX stream, the 2BL patch, the splash bank
def rc4(key, data):
    s = list(range(256)); j = 0
    for i in range(256):
        j = (j + s[i] + key[i % len(key)]) & 0xFF
        s[i], s[j] = s[j], s[i]
    out = bytearray(len(data)); i = j = 0
    for n, b in enumerate(data):
        i = (i + 1) & 0xFF; j = (j + s[i]) & 0xFF
        s[i], s[j] = s[j], s[i]
        out[n] = b ^ s[(s[i] + s[j]) & 0xFF]
    return bytes(out)


u32 = lambda d, o: struct.unpack_from("<I", d, o)[0]
u16 = lambda d, o: struct.unpack_from("<H", d, o)[0]


# "XOKM" and the DOS-header field that points at the kernel modules' header: kernel/src/kernel_modules/kernel_modules.h
KERNEL_MODULES_MAGIC, KERNEL_MODULES_HEADER_FIELD = 0x4D4B4F58, 0x38


def kernel_modules_blob(path, kernel_stamp):
    """The kernel modules' image (spec/oxos_internal/43) as the kernel finds it: XK_KERNEL_MODULES_HEADER
    {magic, the kernel's stamp, base, size, entry RVA}, then the image laid out at its RVAs."""
    pe = open(path, "rb").read()
    lfanew = u32(pe, 0x3C)
    nsec, optsz = u16(pe, lfanew + 6), u16(pe, lfanew + 20)
    oh = lfanew + 24
    image = bytearray(u32(pe, oh + 56))
    image[:u32(pe, oh + 60)] = pe[:u32(pe, oh + 60)]
    for i in range(nsec):
        vsize, va, rawsize, rawptr = struct.unpack_from("<IIII", pe, oh + optsz + i * 40 + 8)
        image[va:va + min(vsize, rawsize)] = pe[rawptr:rawptr + min(vsize, rawsize)]
    header = struct.pack("<5I", KERNEL_MODULES_MAGIC, kernel_stamp, u32(pe, oh + 28), len(image), u32(pe, oh + 16))
    return header + bytes(image)


def flatten(pe, data_src_addr_for, kernel_modules=None):
    """Return (image, data_init) with raw == RVA layout and quick-reboot header fields set.

    data_src_addr_for(len) -> flash address where the .data initializer of that length will live.
    kernel_modules: the kernel modules' PE, appended to the image (in its boot-only pages) and named in
    the DOS header at KERNEL_MODULES_HEADER_FIELD.
    """
    lfanew = u32(pe, 0x3C)
    nsec, optsz = u16(pe, lfanew + 6), u16(pe, lfanew + 20)
    oh = lfanew + 24
    size_of_image = u32(pe, oh + 56)
    img = bytearray(size_of_image)
    img[:u32(pe, oh + 60)] = pe[:u32(pe, oh + 60)]
    data = None
    for i in range(nsec):
        sh = oh + optsz + i * 40
        name = pe[sh:sh + 8].rstrip(b"\0")
        vsize, va, rawsize, rawptr = struct.unpack_from("<IIII", pe, sh + 8)
        img[va:va + rawsize] = pe[rawptr:rawptr + rawsize]
        span = (vsize + 0x1F) & ~0x1F
        struct.pack_into("<II", img, sh + 16, span, va)      # SizeOfRawData, PointerToRawData
        if name == b".data":
            data = (va, vsize, rawsize)
    if data is None:
        sys.exit("kernel has no .data section")
    struct.pack_into("<H", img, oh + 68, XBOX_SUBSYSTEM)

    va, vsize, rawsize = data
    init_len = min((rawsize + 0xF) & ~0xF, vsize)
    base = u32(pe, oh + 28)
    struct.pack_into("<IIII", img, 0x28, vsize - init_len, init_len, data_src_addr_for(init_len), base + va)
    if kernel_modules:
        at = (len(img) + 0x1F) & ~0x1F
        blob = kernel_modules_blob(kernel_modules, u32(pe, lfanew + 8))
        img += bytes(at - len(img)) + blob
        img += bytes(-len(img) % 0x20)
        struct.pack_into("<I", img, KERNEL_MODULES_HEADER_FIELD, at)
        struct.pack_into("<I", img, oh + 56, len(img))  # SizeOfImage: the memory manager keeps it until the title
    # PE checksum over the final image.
    struct.pack_into("<I", img, oh + 64, 0)
    s = 0
    for (w,) in struct.iter_unpack("<H", bytes(img[:len(img) & ~1])):
        s += w; s = (s & 0xFFFF) + (s >> 16)
    struct.pack_into("<I", img, oh + 64, ((s & 0xFFFF) + (s >> 16)) + len(img))
    return bytes(img), bytes(img[va:va + init_len])


def lzx_stream(image):
    """LDI stream: per 32 KiB frame {u16 compressed_len, u16 uncompressed_len, LZX bytes}, then 0."""
    frames = lzx.compress_frames(image)
    if lzx.decompress_frames(frames) != image:
        sys.exit("LZX self-check failed")
    return b"".join(struct.pack("<HH", len(c), u) + c for c, u in frames) + b"\0\0\0\0"


# Some modded BIOSes carry a 2BL stub that patches the decompressed kernel at fixed addresses:
#   call $+5; pop esi; cld; xor ecx,ecx; add esi,imm8   -> table of {u8 len, u32 address, len bytes}, 0xFF end
# Those addresses belong to the stock kernel, so the table is emptied for our kernel.
PATCHER_STUB = bytes.fromhex("e8000000005efc33c983c6")


def disable_kernel_patcher(bl):
    i = bl.find(PATCHER_STUB)
    if i < 0:
        return
    table = i + 5 + bl[i + len(PATCHER_STUB)]
    n, t = 0, table
    while t < len(bl) and bl[t] != 0xFF:
        t += 5 + bl[t]
        n += 1
    bl[table] = 0xFF
    print(f"2BL kernel patcher found: disabled its table of {n} patches at 2BL+{table:#x}")


SPLASH_BANK, SPLASH_W, SPLASH_H = 1, 640, 480
BOOT_BANK = 3                                    # of a 1 MiB image: the one the console starts from
LARGE_KERNEL_BANK, LARGE_KERNEL_BANKS = 1, 2     # --size 1M-large-kernel: where the kernel stream is


SPLASH_BLACK = 6  # pixels no brighter than this become black: background noise costs bytes, not quality


def splash_bank(path):
    """The splash bank contents for an SVG: the vector scene (version 2, tools/svg_splash.py), which the kernel draws
    and animates at boot."""
    if not path.lower().endswith(".svg"):
        sys.exit(f"splash {path}: the boot splash is an SVG (spec/oxos_internal/00_boot_splash.md)")
    import svg_splash
    try:
        scene = svg_splash.convert(path)
    except svg_splash.SplashError as e:
        sys.exit(f"splash {path}: {e}")
    blob = b"XKSPLASH" + struct.pack("<III", 2, len(scene), zlib.crc32(scene)) + scene
    if len(blob) > BANK:
        sys.exit(f"splash scene too large: {len(blob):#x} bytes, {BANK:#x} available")
    return blob + b"\xff" * (BANK - len(blob)), len(blob)


# --- Open image (spec/stock/01 §5). Each 256 KiB bank:
#   0x00000 MCPX header + X-codes (kernel/boot/xcodes.S: XboxDev/cromwell's table, ending in the overflow trick) 0x01000 our 2BL (kernel/boot/start.S + bl.cpp),
#   entered at 0xFFFC1000 0x06000 payload header {'OXKP', kernel offset, packed size, image size, keys offset, keys size,
#                           splash offset, splash size} (splash 0, 0 when there is none in the bank)
#   0x06020 version record {'OXKV', version text (16 bytes, NUL-padded: "0.6.7", "0.6.7+s" for a serial build, "DEV"), kernel stamp (the PE's
#                           TimeDateStamp), 0, 0}: what the image holds, for the Kernel From Disk check and apps (spec/oxos_internal/54 §6)
#   0x06040 key block (below), then the kernel as a raw deflate stream
#   ...     a copy of the splash ("XKSPLASH" header + vector scene) when it fits in the space left, so a 256 KiB image
#           (one bank: --size 256K, or the first 256 KiB of a 1 MiB image) shows it too
#   ...     the kernel's .data initializer (quick reboot), ending at 0x3FE00
#   0x3FE00 our reset code (kernel/boot/reset.S) for running without an MCPX boot ROM
# --size 1M-large-kernel: the kernel stream in banks 1 and 2 (512 KiB) instead, and the splash in the boot banks only, where the 2BL looks when bank 1 has
# none. Bank 0 stays a boot bank (the boot ROM reads its init table, and a netboot download starts with it): its payload header has the kernel ahead of it,
# at 0x40000, and bank 3's, which the console starts from, behind it, at -0x80000.
OPEN_LOADER, OPEN_PAYLOAD, OPEN_VERSION, OPEN_KEYS, OPEN_RESET = 0x1000, 0x6000, 0x6020, 0x6040, BANK - 0x200
UNIVERSAL_XCODES_16, UNIVERSAL_END = 0x6200, 0x7110  # boot/universal_layout.h: the 1.6 X-codes, then the kernel stream
OPEN_FLASH = 0xFFFC0000


def cromwell_key_states(cromwell_dir):
    """EEPROM-key HMAC states from XboxDev/cromwell (drivers/ide/BootHddKey.c): for each EEPROM encryption version
    9-12, the SHA-1 state after the inner (key ^ ipad) and outer (key ^ opad) block, five words each."""
    import re
    text = open(os.path.join(cromwell_dir, "drivers/ide/BootHddKey.c")).read()
    states = {}
    for fn, slot in (("HMAC1hddReset", 0), ("HMAC2hddReset", 1)):
        body = text[text.index(f"int {fn}("):]
        body = body[:body.index("\n}")]
        for case in re.finditer(r"case\s+(\d+):(.*?)break;", body, re.S):
            words = [int(v, 16) for v in re.findall(r"Intermediate_Hash\[\d\]\s*=\s*(0x[0-9a-fA-F]+)", case.group(2))]
            if len(words) != 5:
                sys.exit(f"unexpected Cromwell key state layout in {fn}, case {case.group(1)}")
            states.setdefault(int(case.group(1)), [None, None])[slot] = words
    out = [states[v][0] + states[v][1] for v in sorted(states) if None not in states[v]]
    if not out:
        sys.exit("no EEPROM key states found in the Cromwell sources")
    return out


# The certificate key every retail console's boot loader hands to the kernel (spec/stock/01 §1). The kernel's one use for it: each title's save-signature,
# alternate-signature and System Link keys (spec/stock/05 §7), so saves and System Link work with stock consoles. Carried for interoperability only
# (dmca_compliance.md §6, Legal Basis §1.1).
CERTIFICATE_KEY = bytes.fromhex("5c0733ae0401f7e8ba7993fdcd2f1fe0")


def key_block(states):
    """Handed to KernelEntry with arg0 = 'OXOS': no EEPROM key (16 zero bytes), the certificate key, then 'OXBK',
    the state count and the states (spec/stock/01 §1, §5)."""
    block = bytes(16) + CERTIFICATE_KEY + struct.pack("<II", 0x4B42584F, len(states))
    for s in states:
        block += struct.pack("<10I", *s)
    return block


def build_open(a):
    import zlib
    xcodes, loader, reset = (open(p, "rb").read() for p in (a.xcodes, a.loader, a.reset))
    # A universal image's X-codes (boot/universal_layout.h) also hold the 1.6 program at 0x6200, after the key block: the file is UNIVERSAL_END long, empty
    # from 0x1000 up to the 1.6 program (the 2BL, the payload header, the version record and the key block go there), and the kernel stream follows it.
    universal = len(xcodes) > OPEN_LOADER
    if (universal and len(xcodes) != UNIVERSAL_END) or len(loader) > OPEN_PAYLOAD - OPEN_LOADER or len(reset) != 0x200:
        sys.exit(f"open image parts do not fit: x-codes {len(xcodes):#x}, 2BL {len(loader):#x}, reset {len(reset):#x}")
    if universal and any(xcodes[OPEN_LOADER:UNIVERSAL_XCODES_16]):
        sys.exit("universal x-codes: bytes between 0x1000 and the 1.6 program")
    pe = open(a.kernel, "rb").read()
    data_end = OPEN_RESET
    image, data_init = flatten(pe, lambda n: OPEN_FLASH + ((data_end - n) & ~0xF), a.kernel_modules)
    if a.flat_kernel:
        open(a.flat_kernel, "wb").write(image)
    dstart = (data_end - len(data_init)) & ~0xF
    keys = key_block(cromwell_key_states(a.cromwell))
    packer = zlib.compressobj(9, zlib.DEFLATED, -15)
    packed = packer.compress(image) + packer.flush()
    kstart = (OPEN_KEYS + len(keys) + 0xF) & ~0xF
    if universal:
        if kstart > UNIVERSAL_XCODES_16:
            sys.exit(f"universal image: the key block ends at {kstart:#x}, past the 1.6 X-codes at {UNIVERSAL_XCODES_16:#x}")
        kstart = UNIVERSAL_END
    large = a.size == "1M-large-kernel"
    room = LARGE_KERNEL_BANKS * BANK if large else dstart - kstart
    if len(packed) > room:
        sys.exit(f"kernel too large for the open image: {len(packed):#x} bytes packed, {room:#x} available")
    kernel_offset = (LARGE_KERNEL_BANK - BOOT_BANK) * BANK & 0xFFFFFFFF if large else kstart
    kend = kstart if large else kstart + len(packed)  # the end of what the boot bank holds below its free space

    bank = bytearray(b"\xff" * BANK)
    # The X-codes: a universal file's two programs only (0x0000-0x0FFF and from the 1.6 program on); the rest of the bank stays erased flash (0xFF) as in
    # any image, under the 2BL, payload header and key block that follow.
    bank[:OPEN_LOADER] = xcodes[:OPEN_LOADER]
    if universal:
        bank[UNIVERSAL_XCODES_16:UNIVERSAL_END] = xcodes[UNIVERSAL_XCODES_16:]
    bank[OPEN_LOADER:OPEN_LOADER + len(loader)] = loader
    bank[OPEN_PAYLOAD:OPEN_PAYLOAD + 24] = struct.pack("<6I", 0x504B584F, kernel_offset, len(packed), len(image), OPEN_KEYS, len(keys))
    version = a.version_text.encode("ascii")
    if len(version) > 15:
        sys.exit(f"version text too long for the version record: {a.version_text!r}")
    kernel_stamp = struct.unpack_from("<I", pe, struct.unpack_from("<I", pe, 0x3C)[0] + 8)[0]
    bank[OPEN_VERSION:OPEN_VERSION + 32] = struct.pack("<I16sIII", 0x564B584F, version, kernel_stamp, 0, 0)
    bank[OPEN_KEYS:OPEN_KEYS + len(keys)] = keys
    if not large:
        bank[kstart:kend] = packed
    bank[dstart:dstart + len(data_init)] = data_init
    bank[OPEN_RESET:] = reset

    splash, splash_full, free = "", None, room - len(packed)
    struct.pack_into("<II", bank, OPEN_PAYLOAD + 24, 0, 0)
    if a.splash:
        splash_full, size = splash_bank(a.splash)
        sstart = (dstart - size) & ~0xF
        if sstart >= kend:  # a copy in the boot bank's free space, below the .data initializer
            bank[sstart:sstart + size] = splash_full[:size]
            struct.pack_into("<II", bank, OPEN_PAYLOAD + 24, sstart, size)
            if not large:
                free = sstart - kend
            splash = f"; splash in the boot bank at {sstart:#x}"
        elif a.size == "256K":
            sys.exit(f"no room for the splash in a 256 KiB image: {size:#x} bytes, {free:#x} free")
        else:
            print(f"warning: the splash ({size:#x} bytes) does not fit in the boot bank ({free:#x} free): " "only the 1 MiB image's bank 1 has it")

    if a.size == "256K":
        out = bytes(bank)
    else:
        banks = [bytes(bank)] * 4
        if large:
            stream = packed + b"\xff" * (room - len(packed))
            struct.pack_into("<I", bank, OPEN_PAYLOAD + 4, LARGE_KERNEL_BANK * BANK)
            banks[0] = bytes(bank)
            banks[LARGE_KERNEL_BANK:BOOT_BANK] = [stream[i:i + BANK] for i in range(0, room, BANK)]
        elif splash_full:
            banks[SPLASH_BANK] = splash_full
            splash += f" and bank {SPLASH_BANK}"
        out = b"".join(banks)
    open(a.out, "wb").write(out)
    print(f"{a.out}: {len(out):#x} bytes, open image; kernel image {len(image):#x} -> deflate {len(packed):#x} at "
          f"{LARGE_KERNEL_BANK * BANK if large else kstart:#x}, {len(keys) // 4 - 10} key-state words, free {free:#x}{splash}")


# --- Command line
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--base")
    ap.add_argument("--mcpx-rom")
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--open", action="store_true", help="build the open image (no Microsoft parts)")
    ap.add_argument("--xcodes")
    ap.add_argument("--loader")
    ap.add_argument("--reset")
    ap.add_argument("--cromwell", help="XboxDev/cromwell source tree (EEPROM key states)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--flat-kernel")
    ap.add_argument("--kernel-modules", help="the kernel modules (tools/link_kernel_modules.py), " "appended to the kernel image")
    ap.add_argument("--splash", help="boot splash SVG: flash bank 1 of a 1 MiB image, and (open image) a copy in " "each boot bank when it fits")
    ap.add_argument("--size", choices=("256K", "1M", "1M-large-kernel"), default="1M",
                    help="open image size (default 1M; 1M-large-kernel: 512 KiB for the kernel)")
    ap.add_argument("--version-text", default="DEV", help="the open image's version record: 0.6.7, 0.6.7+s (serial build), DEV")
    a = ap.parse_args()
    if a.open:
        if not (a.xcodes and a.loader and a.reset and a.cromwell):
            sys.exit("--open needs --xcodes, --loader, --reset and --cromwell")
        return build_open(a)
    if not (a.base and a.mcpx_rom):
        sys.exit("--base and --mcpx-rom are required (or --open)")

    raw = open(a.base, "rb").read()
    bank = bytearray(raw[:BANK])
    rom = open(a.mcpx_rom, "rb").read()[-0x200:]
    mcpx_key = rom[0x1A5:0x1B5]
    bl = bytearray(rc4(mcpx_key, bank[OFF_2BL:OFF_2BL + LEN_2BL]))
    if u32(bl, 0x5FE4) != BLDR_MAGIC or u32(bl, BLDR_PARAMS + 8) != BLDR_MAGIC:
        sys.exit("base image is not an MCPX 1.0 BIOS with a recognised 2BL (or wrong MCPX ROM)")
    disable_kernel_patcher(bl)
    _old_dsz, itsz = struct.unpack_from("<II", bl, BLDR_PARAMS)
    kkey = bytes(bl[BLDR_KEYS + 32:BLDR_KEYS + 48])

    pe = open(a.kernel, "rb").read()
    image, data_init = flatten(pe, lambda n: FLASH_BASE + OFF_2BL - n, a.kernel_modules)
    if a.flat_kernel:
        open(a.flat_kernel, "wb").write(image)

    kernel = rc4(kkey, lzx_stream(image))
    dsz, ksz = len(data_init), len(kernel)
    dstart = OFF_2BL - dsz
    kstart = dstart - ksz
    if kstart < itsz:
        sys.exit(f"kernel too large: needs {ksz + dsz:#x} bytes, {OFF_2BL - itsz:#x} available")

    bank[itsz:OFF_2BL] = bytes(OFF_2BL - itsz)
    bank[kstart:dstart] = kernel
    bank[dstart:OFF_2BL] = data_init

    inner = hashlib.sha1(kkey + struct.pack("<I", ksz) + kernel + struct.pack("<I", dsz) + data_init + struct.pack("<I", itsz) + bytes(bank[:itsz])).digest()
    struct.pack_into("<I", bl, BLDR_PARAMS, dsz)
    struct.pack_into("<I", bl, BLDR_PARAMS + 12, ksz)
    bl[BLDR_PARAMS + 16:BLDR_PARAMS + 36] = hashlib.sha1(kkey + inner).digest()
    bank[OFF_2BL:OFF_2BL + LEN_2BL] = rc4(mcpx_key, bytes(bl))

    banks = [bytes(bank)] * (len(raw) // BANK)
    splash = ""
    if a.splash:
        if len(banks) > SPLASH_BANK + 1:
            banks[SPLASH_BANK], size = splash_bank(a.splash)
            splash = f"; splash in bank {SPLASH_BANK} ({size:#x} bytes)"
        else:
            print(f"warning: {len(raw):#x}-byte image has no spare bank for the splash; not included")
    out = b"".join(banks)
    open(a.out, "wb").write(out)
    print(f"{a.out}: {len(out):#x} bytes; kernel image {len(image):#x} -> stream {ksz:#x} at {kstart:#x}, "
          f".data init {dsz:#x} at {dstart:#x}, free {kstart - itsz:#x}{splash}")


if __name__ == "__main__":
    main()
