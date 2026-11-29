# Shared code

Code that more than one part of OXOS builds in: the kernel, the apps ([`../apps/`](../apps/)), the kernel extensions
([`../kernel/extensions/`](../kernel/extensions/)), the host tools ([`../tools/`](../tools/)) and the unit tests ([`../tests/unit/`](../tests/unit/)). Only
code, never an app or an extension: each part adds `-I shared` (`OXOS_KERNEL` defined in kernel builds) and builds the files it uses.

| Folder | What it is | Built into |
|---|---|---|
| [`ini_file/`](ini_file/) | the ini reader and the parsers of `oxos_settings.ini`, `oxos_extensions.ini` and extensions' own ini files, launch redirects, `oxos_title_patches.ini` | the kernel's modules, `oxos_boot_video.xbe`, the unit tests |
| [`graphics/`](graphics/) | the vector renderer (the boot splash, the trainer menu's logo) | the kernel (boot-only), `oxos_trainers.xbe`, `tools/vsplash`, the unit tests |
| [`video_player/`](video_player/) | the `.mpg` player: libmpeg2, minimp3, AC'97 sound; `video_player.mk` (spec oxos/38 §4) | **apps only** (nxdk): `oxos_boot_video.xbe`; the reader also `tests/video_decode_title` |
| [`gdb_stub/`](gdb_stub/) | the GDB remote stub and its serial and network transports (spec oxos/51, 52) | `GDB=1` kernels, `oxos_gdb.xos` (`OXOS_EXTENSION_BUILD`: the SDK's C library) |
| [`network/`](network/) | the network stack: the card, IPv4 with ARP, ping and DHCP, TCP, mDNS; the caller passes memory, MAC address and clock (`network_stack.h`, spec oxos/31 §2) | the kernel (boot-only, the File Manager), `oxos_gdb.xos`, the 2BL's netboot (`network_card.h` only) |
| [`c_library.h`](c_library.h) | the C library the code here calls: the kernel's in the kernel and extensions, the real one elsewhere | everything here |

Rules (`docs/cpp_style.md` §2):
- **Builds everywhere:** no kernel calls, no memory allocation (the caller passes buffers), standard types (`uint32_t`, `size_t`, `bool`), the C library only
  through `c_library.h`. Except `video_player/` (FPU, MMX, SSE, nxdk: apps only). The kernel builds the folders in `kernel/Makefile`'s `KERNEL_SHARED_DIRS`.
- **Names:** a namespace per folder under `oxos::` (`oxos::ini_file`, `oxos::graphics`); no `XK_` / `XE_` prefixes.
- **Costs the kernel nothing:** it builds these files as its own (`-Oz`, boot-only code under `OXOS_KERNEL`).
