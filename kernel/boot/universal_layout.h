// The universal image's boot bank layout (UNIVERSAL=1: one image for consoles 1.0-1.6, spec/oxos_internal/28 §5). Shared by boot/xcodes.S, boot/bl.cpp and
// (as numbers) tools/mkbios.py and tools/harden_xcodes.py.
// - 0x0080: the X-codes: Cromwell's first bus writes (the GPU's registers at 0x0F000000), the GPU revision test, then the 1.0-1.5 program (Cromwell's),
//   the 1.0-1.5 pad table at 0xC90 (header 0x7C), as in a 1.0-1.5 image.
// - 0x1000: the 2BL (up to 0x6000), then the payload header (0x6000), version record (0x6020) and key block (0x6040), as in every image.
// - 0x6200: the 1.6 program (boot/xcodes_1_6.inc), which the test jumps to on a 1.6; its pad table breakpoints at XK_PAD_TABLE_16.
// - XK_UNIVERSAL_END: the kernel stream from here on. Everything that reads an image (the 2BL, netboot, Kernel From Disk of every version) finds the stream
//   through the payload header's offset, so it may start later than in a 1.0-1.5 or 1.6 image (spec/oxos_internal/54 §3).
#pragma once
// The 1.6's NV2A: revision 0xD3 (PMC boot ID, NV2A 0x000000, low byte), measured 2026-12-08 on the 1.6; the 1.4 and the 1.0 debug kit read 0xA3. Its
// high nibble decides: 0xD is a 1.6 (spec/oxos_internal/28 §5.1).
#define XK_GPU_REVISION_16 0xD0
#define XK_XCODES_16 0x6200
// Where our own reset code (boot/reset.S: consoles without a boot ROM, the MCPX X2 debug kits, which are never 1.6) starts the X-codes: Cromwell's program,
// after the 1.6 test (19 X-codes from 0x80, which tools/harden_xcodes.py checks).
#define XK_RESET_XCODES 0x12B
#define XK_PAD_TABLE_16 0x7100
#define XK_UNIVERSAL_END 0x7110
