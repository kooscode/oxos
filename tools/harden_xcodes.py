#!/usr/bin/env python3
"""Add write checks to the X-code program of a built X-code bank (boot/xcodes.S -> xcodes.bin), relocating jumps.

On the 1.4 test console the GPU ignores some of the X-codes' writes (spec/oxos_internal/27): the first ones when it leaves reset after the MCPX has started the
X-codes (on some warm reboots all of them), and single writes on cold boots. The memory interface and DRAM controller settings have to hold before the X-codes
initialise the DRAM, so:
- after the first write to NV2A 0x10B0 (the 1.0-1.5 or the 1.6 value): until it reads back the value written, write it again. While the GPU is not taking writes
  it reads its power-on value (0x76086673), or, when the GPU does not claim its registers yet, whatever the LPC bus returns (the writes then show up on the
  modchip's bus). xemu reads 0x10B0 as 0: a 0 together with xemu's GPU id (PMC 0x0 = 0x02A000A3) also ends the wait. The usual single retry follows;
- after each write to the memory interface (0x10B0-0x10E8), the DRAM controller set-up (0x100328-0x100338, 0x100410) and the refresh enable (0x100210 bit 31),
  read it back and, if it differs, write it once more.
The program is decoded from bank offset 0x80 to its END, checks are inserted after the writes, and every goto/ifgoto is moved to its original target. The rest
of the bank (header, pad calibration table) is kept.

usage: harden_xcodes.py IN.bin OUT.bin"""
import struct, sys

START = 0x80                     # program start; it must end before the pad calibration table (header 0x7C)
WAIT_REGISTER = 0x0F0010B0
WAIT_VALUES = (0x07633461, 0x01000010)  # the first 0x10B0 write: 1.0-1.5 (Cromwell), 1.6 (boot/xcodes_1_6.inc)
XEMU_ID_REGISTER, XEMU_ID = 0x0F000000, 0x02A000A3   # PMC boot id; xemu reads 0x10B0 as 0
CHECKED = {
    0x0F0010B0: ~0, 0x0F0010B4: ~0, 0x0F0010B8: ~0, 0x0F0010BC: ~0, 0x0F0010C4: ~0, 0x0F0010C8: ~0,
    0x0F0010CC: ~0, 0x0F0010D4: ~0, 0x0F0010D8: ~0, 0x0F0010DC: ~0, 0x0F0010E8: ~0,
    0x0F100328: ~0, 0x0F10032C: ~0, 0x0F100330: ~0, 0x0F100338: ~0, 0x0F100410: ~0,
    0x0F100210: 0x80000000,
}
PEEK, POKE, AND_OR, IFGOTO, GOTO, END = 0x02, 0x03, 0x06, 0x08, 0x09, 0xEE


SECOND_START, SECOND_END = 0x6200, 0x7100  # universal images: the 1.6 program, up to its pad table (boot/universal_layout.h)
RESET_ENTRY = 0x12B  # boot/universal_layout.h XK_RESET_XCODES: where boot/reset.S starts (Cromwell's program)


def decode(bank, start):
    """The X-codes from start to its END: [op, a, v, old offset]."""
    ops, off = [], start
    while True:
        op, a, v = struct.unpack_from("<BII", bank, off)
        ops.append([op, a, v, off])
        off += 9
        if op == END:
            return ops, off


def harden_ops(ops, waited):
    """The program with its checks: [op, a, v, target], target ("old", old offset) for the program's own jumps or ("new", index) for the checks'."""
    new, moved = [], {}
    for op, a, v, off in ops:
        moved[off] = len(new)
        target = None
        if op in (IFGOTO, GOTO):
            rel = v - (1 << 32) if v & 0x80000000 else v
            target = ("old", off + 9 + rel)
        new.append([op, a, v, target])
        if op != POKE or a not in CHECKED:
            continue
        if a == WAIT_REGISTER and v in WAIT_VALUES and not waited.get(v):
            waited[v] = True
            # held: on to the single retry below; 0 with xemu's GPU id: xemu, also on; anything else: write again
            w = len(new) - 1
            new += [[PEEK, a, 0, None], [IFGOTO, v, 9, None], [GOTO, 0, 0, ("new", w + 8)], [IFGOTO, 0, 0, ("new", w)], [PEEK, XEMU_ID_REGISTER, 0, None],
                    [IFGOTO, XEMU_ID, 0, ("new", w)], [GOTO, 0, 0, ("new", w + 8)]]
        mask = CHECKED[a] & 0xFFFFFFFF
        new.append([PEEK, a, 0, None])
        if mask != 0xFFFFFFFF:
            new.append([AND_OR, mask, 0, None])
        # differs: skip the goto and write again; holds: skip the write
        new += [[IFGOTO, v & mask, 9, None], [GOTO, 0, 9, None], [POKE, a, v, None]]
    return new, moved


def harden(bank):
    """Each program region hardened in place: 0x80 up to the pad table (header 0x7C), and in a universal image (a bank longer than 0x1000 with X-codes at
    0x6200) the 1.6 program there. Jumps from one region into the other are moved too."""
    regions = [(START, struct.unpack_from("<I", bank, 0x7C)[0])]
    if len(bank) > SECOND_START and bank[SECOND_START] not in (0, 0xFF):
        regions.append((SECOND_START, SECOND_END))
    if len(regions) == 2:
        # Universal image (boot/xcodes.S): its first 15 X-codes are Cromwell's first 15, which its 1.0-1.5 path skips (it jumps to Cromwell's 16th)
        ops, _ = decode(bank, START)
        cromwell = next(i for i, o in enumerate(ops) if o[0] == GOTO) + 1
        if [o[:3] for o in ops[:15]] != [o[:3] for o in ops[cromwell:cromwell + 15]]:
            sys.exit("harden_xcodes: the universal image's first 15 X-codes are not Cromwell's first 15")
        if START + 9 * cromwell != RESET_ENTRY:
            sys.exit(f"harden_xcodes: Cromwell's program starts at {START + 9 * cromwell:#x}, not at XK_RESET_XCODES {RESET_ENTRY:#x}")
    decoded, waited, moved_all = [], {}, {}
    for start, limit in regions:
        ops, old_end = decode(bank, start)
        if any(bank[old_end:limit]):
            sys.exit(f"harden_xcodes: bytes {old_end:#x}-{limit:#x} after the program at {start:#x} are not free")
        new, moved = harden_ops(ops, waited)
        end = start + 9 * len(new)
        if end > limit:
            sys.exit(f"harden_xcodes: the program at {start:#x} would end at {end:#x}, past {limit:#x}")
        moved_all.update({off: start + 9 * i for off, i in moved.items()})
        decoded.append((start, old_end, ops, new, end))
    for start, old_end, ops, new, end in decoded:
        for op, a, v, target in new:
            if target and target[0] == "old" and target[1] not in moved_all:
                sys.exit(f"harden_xcodes: a jump to {target[1]:#x}, which is not the start of an X-code")
    out = bytearray(bank)
    report = []
    for start, old_end, ops, new, end in decoded:
        for j, (op, a, v, target) in enumerate(new):
            here = start + 9 * j
            if target:
                kind, t = target
                dest = moved_all[t] if kind == "old" else start + 9 * t
                v = (dest - (here + 9)) & 0xFFFFFFFF
            struct.pack_into("<BII", out, here, op, a, v)
        if end < old_end:
            out[end:old_end] = bytes(old_end - end)
        report.append((len(ops), len(new), end))
    return bytes(out), report


def main():
    bank = open(sys.argv[1], "rb").read()
    out, report = harden(bank)
    open(sys.argv[2], "wb").write(out)
    print("harden_xcodes: " + "; ".join(f"{n_old} -> {n_new} X-codes, end {end:#x}" for n_old, n_new, end in report))


if __name__ == "__main__":
    main()
