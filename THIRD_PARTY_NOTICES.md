# Third-party notices

What each release file contains besides OXOS's own code (GPL-2.0, see `LICENSE`, beside this file in the release zip), and the licences of that
material. This file is also inside every `oxos_vX.Y.Z.zip` (from v0.4.9), as the licences below ask of a binary distribution.

| Release file | Third-party material | Section |
|---|---|---|
| `OXOS/bios/bios_*.bin` (in `oxos_vX.Y.Z.zip`) | Intel's CPU microcode; Cromwell's X-codes and EEPROM key states; rmenhal's in-game reset (its button combination, now the kernel's last resort); the interfaces and formats it follows (below); hardware tables | [BIOS images](#bios-images) |
| `OXOS/apps/oxos_boot_manager.xbe`, `oxos_boot_video.xbe`, `oxos_disk_check.xbe`, `OXOS/extensions/oxos_trainers.xbe` (in `oxos_vX.Y.Z.zip`) | XODK's libraries, SDL 3 and what XODK links (`XODK_LICENSES/XODK_THIRD_PARTY.md`); the Boot Manager also Mozilla's root certificates | [The programs built with XODK](#the-programs-built-with-xodk) |
| `OXOS/apps/xodk_dash.xbe` and `.ini` (in `oxos_vX.Y.Z.zip`, from v0.6.0; the FTP server, `oxos_ftp.xbe` before it) | XODK's own program, unchanged | [The programs built with XODK](#the-programs-built-with-xodk) |
| `OXOS/bios/oxos_vX.Y.Z.xbe` (the OXOS Loader) | XODK's libraries, as the other programs; its signature is made by XboxDev/xbedump with the homebrew key | [XboxDev/xbedump](#xboxdevxbedump) |
| `OXOS/trainers/*.etm` (in `oxos_vX.Y.Z.zip`, from v0.4.10) | game trainers by members of the Xbox scene | [Game trainers](#game-trainers-oxostrainers) |
| `OXOS/extensions/oxos_usb.xos` (modern controllers) | none; its Xbox One / Series pad support follows Roasted's OG-AmpJack and the Linux xpad driver, its Xbox 360 pad support the Linux xpad driver | [Modern controllers](#modern-controllers-oxos_usbxos) |
| `OXOS/oxos_title_patches.ini`, `OXOS/oxos_extensions.ini`, `OXOS/extensions/oxos_trainers.xos` and `.ini` | none: OXOS's own | |
| `oxos_sdk_vX.Y.Z.zip` | none: OXOS's own, under the MIT licence (`sdk/LICENSE`) | |

## BIOS images

### Intel CPU microcode

The kernel carries two of Intel's microcode updates for the Xbox's Pentium III (signatures 0x686 and 0x68A, platform 4), unmodified, and loads the matching one
at start-up. They come from [Intel's microcode repository](https://github.com/intel/Intel-Linux-Processor-Microcode-Data-Files) (`intel-ucode/06-08-06` and
`06-08-0a`) and are kept unmodified in this repository in `third_party/intel_ucode/`, with Intel's licence and their source commit. They are not covered by
OXOS's licence. Intel's licence:

```
Copyright (c) 2018-2021 Intel Corporation.
All rights reserved.

Redistribution.

Redistribution and use in binary form, without modification, are permitted,
provided that the following conditions are met:

1.  Redistributions must reproduce the above copyright notice and the
    following disclaimer in the documentation and/or other materials provided
    with the distribution.

2.  Neither the name of Intel Corporation nor the names of its suppliers may
    be used to endorse or promote products derived from this software without
    specific prior written permission.

3.  No reverse engineering, decompilation, or disassembly of this software
    is permitted.


"Binary form" includes any format that is commonly used for electronic
conveyance that is a reversible, bit-exact translation of binary
representation to ASCII or ISO text, for example "uuencode".

DISCLAIMER.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE.
```

Intel does not endorse OXOS.

### XboxDev/cromwell

The X-code table and the EEPROM key states come from [XboxDev/cromwell](https://github.com/XboxDev/cromwell) (GPL-2.0, the same licence as OXOS), at the commit
pinned in `kernel/Makefile`.

### XboxDev/xbedump

`OXOS/bios/oxos_vX.Y.Z.xbe` is signed with the homebrew key by [XboxDev/xbedump](https://github.com/XboxDev/xbedump) (GPL-2.0), built at the commit pinned in
`kernel/Makefile`. XboxDev's xbedump continues the Xbox Linux project's xbedump. It is a build tool: none of its code is in the XBE.

### rmenhal's NKPatcher (in-game reset)

The in-game reset (spec/oxos_internal/22, until 2026-11-23 a hook on `XInputGetState`; now in-game shortcuts, spec/oxos_internal/48, whose default
shortcut and the kernel's last resort keep its LT + RT + BACK + BLACK) follows rmenhal's in-game reset in NKPatcher
(`nkpatcher.asm`, Copyright 2004 rmenhal, GPL-2.0, the same licence as OXOS). A public copy of NKPatcher's source is in
[Rocky5/Xbox-Softmodding-Tool](https://github.com/Rocky5/Xbox-Softmodding-Tool) (`App Sources/NKPatcher/Main NKP11/`).

### Interfaces and formats OXOS follows

OXOS implements these from their published descriptions and the specs written from them; no code of theirs is in OXOS. They are credited here as the original
work each feature builds on:

| Feature | Original work | Licence | Where in OXOS |
|---|---|---|---|
| Virtual disc device (`\Device\CdRom1`) | rmenhal's virtual DVD drive in NKPatcher (`cdromimagedrv.asm`, 2004) | GPL-2.0 | `kernel/src/storage/virtual_disc.cpp`, spec/oxos_internal/16 |
| The extended mount request | Team Resurgent's [Hermes](https://github.com/Team-Resurgent/Hermes) (`src/external.h`) | GPL-3.0 | the same |
| CCI disc images | Team Resurgent's libCCI (`FORMAT.md`) | GPL-2.0 | `kernel/src/storage/virtual_disc.cpp`, `tools/mkcci/`, spec/oxos_internal/16 |
| LBA48, the automatic F:/G: partitions and the PARTINFO table | Paul Bartholomew's (oz_paulb) LBA48 patch (2003) | GPL | `kernel/src/storage/disk_layout.cpp`, spec/oxos_internal/04 and 45 |
| Video encoder detection | Cromwell's `DetectVideoEncoder` (above) | GPL-2.0 | `kernel/src/hardware/video/video.cpp` |
| The SMC power cycle of the in-game reset | xboxdevwiki's SMC ("PIC") page | documentation | `kernel/src/hardware/chipset/smbus.cpp` (`PowerCycle`) |
| The IDE controller's UDMA 3-6 timing bytes (`master_udma`, the Boot Manager's UDMA tab) | Linux's `pata_amd` driver (`drivers/ata/pata_amd.c`, (C) 2005-2006 Red Hat Inc), its timings for the nForce IDE controllers | GPL-2.0-only | `shared/disk_udma/disk_udma.cpp`, spec/oxos_internal/57 §2 |
| 480p titles in 720p by the NV2A's scaler | CrunchBite's [xbox-hd-video-upscaler](https://github.com/CrunchBite/xbox-hd-video-upscaler): the find, and the registers and values in its README | GPL-3.0 | `kernel/src/hardware/video/video.cpp` |
| The names of the scaler's filter bits (0x680880) | Linux's nouveau driver ([`nvreg.h`](https://github.com/torvalds/linux/blob/4282ca8931bb8199f569bb2bb46752b22b6b31f4/drivers/gpu/drm/nouveau/dispnv04/nvreg.h#L399-L407), Copyright 1996-1997 David J. McKay) | MIT | the same |
| Booting a BIOS image kept as a file (Kernel From Disk) | The PhoeniX Project's Phoenix Bios Loader (2003) and rmenhal's PBL Metoo Edition (2004), Xbox-Linux's xbeboot, Cromwell's Xromwell (`boot_xbe/xbeboot.S`), XBlast OS (bennydiamond/lpcmod_os) | GPL-2.0 (Phoenix Bios Loader, Xromwell, XBlast OS), GPL (Metoo, xbeboot) | `kernel/src/titles/kernel_from_disk.cpp`, `shared/kernel_handover/`, `apps/oxos_loader/`, spec/oxos_internal/54 §11, 55 |

EvoX M8+ (the EvoX team) was studied as the reference for LBA48, the extra partitions and the in-game reset (spec/evox/); its behaviour is described there,
and none of its code is in OXOS.

### Modern controllers (`oxos_usb.xos`)

The extension's support for wired Xbox One / Series pads (spec/oxos_internal/50 §8.2) follows **Roasted's
[OG-AmpJack](https://github.com/Roasted-Codes/OG-AmpJack)** (GPL-3.0), the Xbox Series X controller driver for the original Xbox, which showed how to
start such a pad on the console (the power-on frame, the S init, the order they go in), and the Linux xpad driver (GPL-2.0). OXOS's driver was written new
from what they describe and what the pads did on a console; no code of theirs is in OXOS. Thank you, Roasted.

Its support for wired Xbox 360 / XInput pads (spec/oxos_internal/50 §8.5) was contributed by catskull; its protocol facts come from the Linux xpad driver
(GPL-2.0), and no code of it is in OXOS.

### Hardware tables

The video encoder and NV2A memory pad calibration tables are functional hardware constants taken from retail BIOS images; see
[`dmca_compliance.md`](dmca_compliance.md).

## The programs built with XODK

OXOS's console programs are built with [XODK](https://github.com/kooscode/xodk), the Xbox Open Development Kit (MIT), in the version
`make -C kernel xodk` downloads at build time (pinned by version and SHA-256 in `tools/xodk_version.mk`; XODK itself is not in OXOS's repository or release
zip): the boot video player ([`apps/oxos_boot_video`](apps/oxos_boot_video)), the Boot Manager ([`apps/oxos_boot_manager`](apps/oxos_boot_manager)), the disk
check ([`apps/oxos_disk_check`](apps/oxos_disk_check)), the OXOS Loader ([`apps/oxos_loader`](apps/oxos_loader)) and Universal Trainers' menu
([`kernel/extensions/oxos_trainers/app`](kernel/extensions/oxos_trainers/app)). `xodk_dash.xbe` (XODK Dash, the FTP server and debug dashboard, with
`xodk_dash.ini`) is XODK's own program, copied from that download into `OXOS\apps\`. What XODK's programs link (its C and C++ libraries, SDL 3, the
decoders and the rest) is listed in `XODK_LICENSES\XODK_THIRD_PARTY.md`, with XODK's own MIT licence (`XODK_LICENSE`) and every licence text beside
it in `XODK_LICENSES\` (each bundled library's own in `third_party\`), next to this file in the release zip (XODK's `LICENSE`, `THIRD_PARTY.md` and
`LICENSES/`, unchanged).

The OXOS Boot Manager's screen ([`apps/oxos_boot_manager`](apps/oxos_boot_manager), `screen.cpp` and `screen.hpp`) is laid out after XODK Dash's
(Copyright 2026 XODK contributors; MIT, XODK's licence above), so it looks and works as XODK Dash does; the two files keep their licence and copyright
lines. It and the disk check app ([`apps/oxos_disk_check`](apps/oxos_disk_check)) are drawn with XODK's widgets, linked from XODK as its other
libraries are: OXOS holds no copy of XODK's drawing or controller code.

Their text is set in [Vegur](https://dotcolon.net/fonts/vegur/) by dot colon (Sora Sagano), released under CC0 1.0 (public domain): XODK ships the
font's files (`share/fonts`, its notice in `XODK_LICENSES\third_party\vegur.txt`), and each program has the regular and the bold one built in.

`oxos_boot_manager.xbe` carries [Mozilla's root certificates](https://curl.se/docs/caextract.html) as curl publishes them (MPL-2.0,
`XODK_LICENSES\MPL-2.0.txt`), for Live Update's HTTPS: XODK's `share/certificates/mozilla_ca_bundle.pem`, unchanged.

## Game trainers (`OXOS/trainers/`)

From v0.4.10 the release zip holds the trainers of `third_party/xbox_trainers/trainers/` in `OXOS/trainers/`, for Universal Trainers; up to v0.4.9 the
pack was its own `xbox_trainers.zip`.


`third_party/xbox_trainers/` holds 1,084 game trainers (.etm), most from the Internet Archive's "Xbox Original ETM Trainers" collection
(https://archive.org/details/ETMTrainers), 127 from two other trainer packs of the Xbox scene. They are de-duplicated and renamed, with their contents
unmodified (the .xbtf ones unwrapped to the ETM inside). They were written by members of the Xbox scene
(each trainer names its authors) and carry no licence terms; they are not covered by OXOS's licence. An author who wants a trainer removed can open an issue.
Details: `third_party/xbox_trainers/README.md`.
