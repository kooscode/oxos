# OXOS v@VERSION@ debug symbols

What a crash dump from a console running OXOS v@VERSION@ is read with: the debug information of every kernel in the release and of the extensions it ships,
and the tool that reads a dump. Users never need this zip; whoever reads their crash dumps does.

## What is in it

| | |
|---|---|
| `oxos_crash_dump.py` | the dump reader (Python 3; `report` also needs gdb: `gdb-multiarch` on Linux) |
| `kernels/bios_v@VERSION@/` | the kernel of `bios_v@VERSION@.bin` and `bios_v@VERSION@_256k.bin`, with its kernel modules: `*.dwarf.elf` (source lines and variables, for gdb) and the link maps |
| `kernels/bios_1.6_v@VERSION@/` | the 1.6 console's kernel |
| `kernels/bios_v@VERSION@_serial/`, `kernels/bios_1.6_v@VERSION@_serial/` | the kernels of the serial debug BIOS images |
| `extensions/NAME.dwarf.elf` | the extensions OXOS ships |
| `symbols.json` | which kernel is which: each one's PE time stamp, which every crash dump records |

## 1. Getting a crash dump (the user)

1. Turn the debugger on: `enabled = yes` under `[oxos_gdb]` in `C:\OXOS\oxos_extensions.ini`, and `save_crash_dump = yes` in
   `C:\OXOS\extensions\oxos_gdb.ini`. Every title's start then keeps a file the size of the console's memory ready in `C:\OXOS\crash\`.
2. Reproduce the crash. The screen says `DO NOT POWER OFF` / `Saving Crash Dump : 45%` for a few seconds, then
   `SAFE TO POWER OFF` / `Crash dump saved - please submit GitHub Issue`.
3. Turn the console off and on. The next start says `Crash Dump Available!` and keeps the dump as
   `C:\OXOS\crash\oxos_crash_dump_2026-12-04_06-03-31.crash`, named after the crash's date and time (the console's clock, UTC; five are kept). Every
   `.crash` file there is a dump; `oxos_next_crash_dump.reserved` is the space kept for the next one. Copy the dump to the PC, for example with XODK Dash's
   FTP server (`C:\OXOS\apps\xodk_dash.xbe`).
4. Zip it (64 MB of memory zips to about 12 MB) and attach it to a GitHub issue with what was running and what happened.

Without the debugger the screen says `SAFE TO POWER OFF` / `Take a photo and submit a GitHub Issue`: a photo of the screen holds the bug check, its
parameters, the title and the version.

## 2. Reading it (the developer)

```sh
git clone https://github.com/kooscode/oxos && cd oxos && git checkout v@VERSION@     # the source the release was built from
unzip oxos_v@VERSION@_debug_symbols.zip
python3 oxos_v@VERSION@_debug_symbols/oxos_crash_dump.py report oxos_crash_dump_2026-12-04_06-03-31.crash \
    --symbols oxos_v@VERSION@_debug_symbols --source . -o report.txt
```

The report:

| Section | |
|---|---|
| the summary | the kernel (by its time stamp: the right BIOS image is found by itself), when, the title, and the cause in words: the bug check by name; for an exception what it was, where (image and offset) and what it touched (`access violation at 0x80022def (oxoskrnl+0x12def), a write to 0x00000010`) |
| the crashing thread | every frame: function, arguments, file and line, and its local variables |
| the source at the crash | the lines around it, from `--source` |
| the instructions, the registers | from the crashing instruction on; the registers as the crash left them |
| every thread | each thread's backtrace (state, priority), the crashing one marked; frames in a title without symbols as `title+offset` |

More:
- `info DUMP`: the dump's header alone (no symbols needed).
- `core DUMP -o dump.core`: an ELF core, for gdb by hand: `gdb-multiarch -ex "set osabi GNU/Linux" kernels/IMAGE/oxoskrnl.dwarf.elf -ex "core-file dump.core"`,
  then `add-symbol-file extensions/NAME.dwarf.elf -o OFFSET` for each extension (OFFSET: its base in `info DUMP`, less 0x10000000), `info threads`,
  `thread N`, `bt full`, `frame N`, `info locals`, `print`, `x`: the whole of the console's memory is in the dump.
- An extension that is not OXOS's: `--symbols FOLDER` with its `NAME.dwarf.elf` (an extension built in the OXOS repository) or its `NAME.xos` (names only).
- A title's own symbols: `--title-symbols TITLE.elf`.
- A kernel built by hand: `--symbols build/kernel/release` (any build folder with `oxoskrnl.exe` and `oxoskrnl.dwarf.elf`).

## How the pieces fit

- The kernel is built with its debug information and linked once; the BIOS holds a copy of that link with the debug information stripped, so the
  addresses in `oxoskrnl.dwarf.elf` are the running kernel's. The same for the kernel modules and the extensions.
- A crash dump records the kernel's PE time stamp; `symbols.json` names the kernel each time stamp belongs to. A dump from another build finds no symbols here
  (the report says which kernels the zip holds).
- The debug information names the source files under `/oxos/`, the repository's root; `--source` maps that to the checkout.
- What has no source lines: the kernel's assembly (`KiThreadStartup`, the interrupt entries: names only), and titles without their own symbols.
- The dump is all of the console's memory at the crash, as it was: nothing is left out.
