# Shared code

Code that more than one part of OXOS builds in: the kernel, the apps ([`../apps/`](../apps/)), the kernel extensions
([`../kernel/extensions/`](../kernel/extensions/)), the host tools ([`../tools/`](../tools/)) and the unit tests ([`../tests/unit/`](../tests/unit/)). Only
code, never an app or an extension: each part adds `-I shared` (`OXOS_KERNEL` defined in kernel builds) and builds the files it uses.

| Folder | What it is | Built into |
|---|---|---|
| [`ini_file/`](ini_file/) | the ini reader and the parsers of `oxos_settings.ini`, `oxos_extensions.ini` and extensions' own ini files, launch redirects, `oxos_title_patches.ini` | the kernel's modules, `oxos_boot_video.xbe`, the unit tests |
| [`graphics/`](graphics/) | the vector renderer (the boot splash, the trainer menu's logo) | the kernel (boot-only), `oxos_trainers.xbe`, `oxos_boot_video.xbe`, `oxos_loader.xbe`, `tools/vsplash`, the unit tests |
| [`gdb_stub/`](gdb_stub/) | the GDB remote stub and its serial and network transports (spec oxos/51, 52) | `GDB=1` kernels, `oxos_gdb.xos` (`OXOS_EXTENSION_BUILD`: the SDK's C library) |
| [`network/`](network/) | the network stack: the card, IPv4 with ARP, ping and DHCP, TCP, mDNS; the caller passes memory, MAC address and clock (`network_stack.h`, spec oxos/31 §2) | the kernel (boot-only, the File Manager), `oxos_gdb.xos`, the 2BL's netboot (`network_card.h` only) |
| [`screen_capture/`](screen_capture/) | what the display shows: the NV2A's scan-out registers decoded, pixels to RGB, a PNG written as it goes (`screen_capture.cpp`, host-tested); the registers' reads and the wait for the GPU (`display_registers.cpp`, console only) | `oxos_gdb.xos` and `GDB=1` kernels (`monitor display`, spec oxos/51 §6.3), `oxos_igs.xos` (screenshots, spec oxos/48 §3.5), the unit tests |
| [`sound_hold/`](sound_hold/) | the title's sound held while the console stands still (the APU's sample counter and the AC'97 outputs stopped, then set going again; header only, console only) | `oxos_igs.xos` (screenshots, spec oxos/48 §3.5), `oxos_gdb.xos` and `GDB=1` kernels (every stop, spec oxos/51 §6) |
| [`boot_display/`](boot_display/) | the mode word of OXOS's boot screens for the AV pack, video standard and video flags (header-only; the caller reads the settings) | the kernel (the splash, the error screens), `oxos_loader.xbe` |
| [`inflate/`](inflate/) | inflate (RFC 1951) for an OXOS image's kernel stream (header-only) | the 2BL, the kernel (boot-only, Kernel From Disk), `oxos_loader.xbe`, the unit tests |
| [`kernel_handover/`](kernel_handover/) | an OXOS image checked and staged for the hand-over, the trampoline that gives the console to its kernel, the bus masters stopped first, and the audio processor (spec oxos/46 §3a, 54 §3-§4, 55; header-only and one `.S`) | the kernel (Kernel From Disk boot-only; the bus masters and the audio processor also at every quick reboot), `oxos_loader.xbe`, the unit tests |
| [`disk_udma/`](disk_udma/) | the hard disk's UDMA modes: switching the disk and IDE controller, the check read (`disk_udma.cpp`); the Boot Manager's test results (`udma_tests.cpp`) (spec oxos/57) | the kernel's modules, `oxos_boot_manager.xbe`, the unit tests |
| [`x86_access/`](x86_access/) | emulates one x86 memory read or write: `oxos_usb`'s trap on the USB controller's registers (spec oxos/50 §5) | `oxos_usb.xos`, the unit tests |
| [`c_library.h`](c_library.h) | the C library the code here calls: the kernel's in the kernel and extensions, the real one elsewhere | everything here |

Rules (`docs/cpp_style.md` §2):
- **Builds everywhere:** no kernel calls, no memory allocation (the caller passes buffers), standard types (`uint32_t`, `size_t`, `bool`), the C library only
  through `c_library.h`. The kernel builds the folders in `kernel/Makefile`'s `KERNEL_SHARED_DIRS`.
- **Names:** a namespace per folder under `oxos::` (`oxos::ini_file`, `oxos::graphics`); no `XK_` / `XE_` prefixes.
- **Costs the kernel nothing:** it builds these files as its own (`-Oz`, boot-only code under `OXOS_KERNEL`).
