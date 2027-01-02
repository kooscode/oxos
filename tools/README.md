# Tools
Python scripts for the PC (the `kernel/Makefile` targets call them; details in each one's `--help`) and XODK console apps (`make -C kernel <name>`).

## Running and debugging in xemu
| Tool | Does |
|---|---|
| `run.py` | boots a BIOS in xemu, optionally with a disc (`make run`). Options: `--state`, `--serial`, `--qmp`, `--memory 128`, `--hd`, `--avpack`, `--encoder`, `--trace-map`, `--gdb PORT` |
| `xemu_screenshot.py` | boots a BIOS, presses buttons, saves 640x480 PNGs, with nobody at the PC: `--steps wait:30,shot,DOWN:3,shot` (held together: `BLACK+WHITE`, `LT+RT+BACK+BLACK@3.5`), `--put`, `--serial FILE`, `--avpack hdtv` |
| `oxos_crash_dump.py` | a console's crash dump (`C:\OXOS\crash\`, spec oxos_internal/53): `info`, `core -o` (an ELF core for gdb), `report --symbols ZIP_OR_BUILD --source CHECKOUT` (the cause, every frame with source lines and variables, every thread) |
| `make_debug_symbols.py` | a release's debug symbols zip (`make release`): every kernel's and shipped extension's DWARF, the dump reader, its README |
| `reproducible_zip.py` | packs a release's zips: the same files give the same bytes on every build |
| `make_xemu_disk.py` | a release's ready-to-boot xemu disk (`make release`): an 8 GB exFAT qcow2 with the release's `C:\OXOS`, booting into XODK Dash or the disc loaded in xemu, the boot video off (for XODK's `xodk xemu setup`) |
| `trace.py` | the title's last kernel calls, from a running xemu (`make print_trace_dump`) or a saved dump (`--load`); `--last`, `--only`, `--hide`, `--all`, `--thread` |
| `debug_app.py` | an app's debug build (XODK: `make XODK_DEBUG=yes`, its `build/debug`) in xemu, paused for gdb; `--stop` closes it |
| `debug_console.py` | the same on a console of the Modxo rig: netboot, power cycle, gdb on `localhost:2159`. `--console SERIAL`, `--release` (with `oxos_gdb.xos`), `--remove`, `--mcpx16` (the older 1.6-only build; every image runs on a 1.6 now), `--stop`, `--check` |
| `gdb_bridge.py` | gdb to the console's debugger over a serial port (xemu's, or a USB serial adapter); the log in the terminal |
| `oxos_deploy.py` | F5 over the network: an app's `xbox/` to `E:\oxos_dev\NAME\` through the console's FTP server, then started waiting for gdb (`--no-wait`: just started; spec/oxos_internal/52 §7) |
| `vscode/` | `launch.json`, `tasks.json`, `settings.json` for an XODK app's `.vscode/` ([`kernel/README.md`](../kernel/README.md), "Debugging with gdb or VS Code") |
| `sdl_screen/` | the SDL3 text screen, buttons and shutdown before a launch of the test titles and the launchers (`OXOS_APP_TEXT_SCREEN := yes` in their Makefile builds it in); OXOS's apps draw with XODK's widgets instead |
| `title_launcher/` | console app: lists and starts the images, game folders and XBEs in `F:\games`, `F:\titles`, `F:\Applications` |
| `disk_report/` | console app: reads the hard disk's sectors and structures, lists the kernel's partitions and mounts, and writes `OXOS_disk_report.zip` for diagnosing a disk OXOS does not mount (`make -C kernel disk_report`) |
| `mkcci/` | ISO to CCI: `make -C tools/mkcci`, then `build/tools/mkcci/mkcci IN.iso OUT [--split]` (checks what it wrote) |
| `vsplash/` | previews the boot splash scene: `build/tools/vsplash/vsplash SCENE.bin OUT` |
| `xbe_launcher/` | starts the XBE in its disc's `launch.txt` as a dashboard does (`make run_xbe XBE=...`) |
| `fbshot.py` | saves what the kernel drew (the scan-out surface) as a PNG, no window needed |
| `qmphmp.py` | HMP commands to a running xemu over QMP, with `sleep:N` steps |
| `gen_trainers_ini.py` | writes `oxos_trainers.ini` from the trainer pack (spec/oxos_internal/37) |
| `regression.py` | `make regression` ([`tests/README.md`](../tests/README.md), "Regression run") |
| `fetch.py` | downloads a file and keeps it only if its SHA-256 matches |
| `xemu.toml.example` | an example xemu configuration, for running xemu by hand |

## Real consoles
| Tool | Does |
|---|---|
| `netboot/` | boots kernels (and a title) served by the PC ([README](netboot/README.md)) |
| `modxo/` | the Modxo rig: COM1 and POST log, power button, reflashing ([README](modxo/README.md)) |
| `statedump/` | prints the CPU, chipset and GPU state a kernel leaves (`make STATEDUMP=1`; [README](statedump/README.md)) |
| `mcpx_dump/` | dumps a console's MCPX boot ROM over the network ([README](mcpx_dump/README.md)) |

## Building the BIOS and test titles
| Tool | Does |
|---|---|
| `mkbios.py` | packs the kernel and splash into a BIOS image (`--open`, the default; `--base` your own BIOS's layout) |
| `harden_xcodes.py` | adds write checks to the X-codes (spec/oxos_internal/27) |
| `svg_splash.py` | an SVG to the splash scene, or to a C++ header for an app (spec/oxos_internal/00 §1.1) |
| `lzx.py` | the LZX compressor for the kernel stream |
| `gen_def.py` | the kernel's export `.def` from `kernel/exports.txt` |
| `gen_oxos_sdk.py` | the SDK's kernel header, import library and C library from the kernel (`make -C kernel test_extensions` runs it) |
| `link_kernel_modules.py` | links `kernel/modules/` at 0xB0000000 against the kernel (spec/oxos_internal/43) |
| `check_c_library_use.py` | after every link: fails when OXOS code calls an `Rtl*` string function instead of the C library |
| `gen_av_tables.py` | the video encoder tables from the encoder specs; `--out FILE`, `--check FILE` |
| `gen_status_errors.py` | `RtlNtStatusToDosError`'s two tables (the pinned pairs, resident, and the full table in the kernel modules) from the stock kernel's answers in `tests/conformance_title/stock_status_to_error.txt` (spec/oxos_internal/59) |
| `make_kernel_symbols.py` | after every link: `oxoskrnl.elf`, the kernel's symbols for gdb (spec/oxos_internal/51 §7.1) |
| `check_kernel_layout.py` | after every link: fails when resident code uses boot-only symbols, or `.data` outgrows its copy (spec/oxos_internal/18 §5) |
| `mkucode.py` | the Xbox CPU's microcode from Intel's files |
| `padcal_check.py` | checks the pad calibration against a reference BIOS of your own in Unicorn (spec/stock/21 §3); not part of the build |
| `xodk_app.mk`, `xodk_version.mk`, `xodk_pin.mk` | the build rules every OXOS console app shares, on XODK's pinned release; a new pin builds the apps again |
| `unit_tests.sh` | builds and runs the host unit tests (`--coverage`) |
| `mkxbe.py` | a PE at 0x10000 to an XBE (the kernel test title) |
| `sign_xbe.py` | signs an XBE with the homebrew key, through XboxDev/xbedump at its pinned commit (`make -C kernel xbedump`); the release's `oxos_vX.Y.Z.xbe` is signed with it |

The tests' own helpers (`boot_test.py`, `mkxiso.py`, `qcow2.py`, ...) are in `tests/`.
