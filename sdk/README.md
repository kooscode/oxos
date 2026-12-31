<p align="center">
  <a href="https://discord.gg/8zApSbvTpZ"><img src="https://raw.githubusercontent.com/kooscode/oxos/dev-main/docs/discord_oxos_xodk.png" width="112" alt="OXOS and XODK"></a>
  <br><b><a href="https://discord.gg/8zApSbvTpZ">Join the OXOS and XODK Discord server</a></b>
</p>

# OXOS kernel extension SDK

Builds kernel extensions (`.xos` files, small DLLs) for the OXOS kernel, in C++ or C.
- The kernel loads them from `C:\OXOS\extensions\` before every title, as `C:\OXOS\oxos_extensions.ini` lists them.
- MIT licence: your extension may use any licence; open source is preferred.
- The full rules: `spec/oxos_internal/34_kernel_extensions.md` in the OXOS repository.

## 1. What you need
LLVM's `clang` and `lld-link` and GNU make. Not nxdk. OXOS builds and checks the SDK with LLVM 21 (21.1.8, Ubuntu 26.04's own clang); 18 or newer works.

| System | Install |
|---|---|
| Linux | `apt install clang lld make` (Ubuntu 26.04: LLVM 21) |
| macOS | `brew install llvm lld`; `make` from the Xcode command-line tools |
| Windows | LLVM from its installer; `scoop install make` or `choco install make` |

## 2. Get the SDK
- **A release:** unpack `oxos_sdk_vX.Y.Z.zip` (next to `oxos_vX.Y.Z.zip`) into `oxos_sdk/`. Run the same release's kernel on the console.
- **The OXOS repository** (needs `python3`): `make -C sdk` builds `build/sdk/oxos_sdk/` and the examples (`build/sdk/examples/NAME/`);
  `make -C sdk VERSION=X.Y.Z` also makes `build/sdk/oxos_sdk_vX.Y.Z.zip`.

## 3. Build an example
```sh
cd oxos_sdk/examples/example_run_loop
make                                   # example_run_loop.xos, here
make LLVM=C:/LLVM/bin                  # Windows, when clang is not on the PATH
```

| Example | Shows |
|---|---|
| [`example_run_loop`](examples/example_run_loop) | `ExtensionRunLoop`: work while a title runs, timed with the millisecond count; a number setting |
| [`example_kernel_hook`](examples/example_kernel_hook) | a hook on `NtOpenFile` using a setting at every call; log lines in `ExtensionStart` and `ExtensionTerminate` |
| [`example_title_event`](examples/example_title_event) | a title event, the state page, a setting and a data section, kernel functions by name: a greeting per title, the LED orange for one title |
| [`example_toast`](examples/example_toast) | a toast (`oxos_toast_enqueue`) from hooks on `NtOpenFile` and `NtCreateFile`: "Saving: savegame.dat" |

## 4. Write your own
1. Copy the closest example into a folder of your own and rename it.
2. Set its `Makefile`:
   ```make
   NAME := my_extension
   SOURCES := my_extension.cpp
   include path/to/oxos_sdk/oxos_extension.mk
   ```
3. The smallest extension:
   ```cpp
   #include <oxos_sdk.h>

   static BOOLEAN ExtensionStart(void);

   OXOS_DEFINE_EXTENSION(.Name = "my_extension", .Version = "1.0.0", .Start = ExtensionStart);

   static BOOLEAN ExtensionStart(void) {
       oxos_log("Hello from launch %lu.", oxos_launch_number());
       return TRUE; // stay loaded (FALSE: unload)
   }
   ```

## 5. Install it
1. Copy the `.xos` to `C:\OXOS\extensions\` (the OXOS File Manager, or FTP).
2. List it in `C:\OXOS\oxos_extensions.ini` (the SDK's root has a sample listing the examples):
   ```ini
   [example_run_loop]
   extension = example_run_loop.xos
   enabled = yes
   logging_enabled = yes
   ```
   **It loads only with `enabled = yes`.** Extensions load top to bottom.
3. Its settings and data go in `C:\OXOS\extensions\NAME.ini` (below).
4. Start any title: the extension loads before it and every launch after. Holding **B** at boot starts without any extension.

**Logging:** `oxos_log` lines go to `C:\OXOS\log\extensions.log` (`extensions_1.log` after 10 MB) and a debug kernel's serial port, **only with
`logging_enabled = yes`**. Without it the extension logs nothing; no code is needed for it.

### Settings and data: `NAME.ini`
```ini
; SETTINGS: the keys at the top, before the first [section].
buttons = back black
format = png

; DATA: the [sections] after the settings.
[4D530064]
Infinite Ammo = yes
Never Die = no
```

| | **Settings** | **Data** |
|---|---|---|
| Where | the keys before the first `[section]` | the `[sections]` after them |
| Read | once, into memory, when the extension loads | from the disk, one section per call |
| Functions | `oxos_setting("buttons")`, `oxos_setting_number("interval", 10)` | `oxos_ini_section("4D530064", keys, count)`, `oxos_ini_value(keys, count, "Infinite Ammo")`, `oxos_ini_free(keys)` |
| Called from | anywhere, **hooks included** | `ExtensionStart`, `ExtensionRunLoop`, `ExtensionTerminate`, title events; **never a hook** |
| Limits | 32 settings, values up to 255 characters, one-word keys | none (the file up to 1 MB); keys may have spaces |
| For | a few options: a button, a format, an interval | lists: a section per game, per cheat |

- Read data once (`ExtensionStart` or a title event) and keep what you need: each `oxos_ini_section` reads the file again.
- Settings in the extension's section of `oxos_extensions.ini` (the older way) still work for keys `NAME.ini` does not set.

## 6. What an extension can use
Each part is explained where `include/oxos_sdk.h` declares it.

| For | Use |
|---|---|
| Its functions | `ExtensionStart` (before each title: settings, hooks, events; TRUE to stay), `ExtensionRunLoop` (over and over while the title runs), `ExtensionTerminate` (the title starts another) |
| Logging | `oxos_log(Format, ...)`, `oxos_set_log_target` |
| Settings and launches | `oxos_setting("key")`, `oxos_setting_number("key", Default)`, `oxos_launch_number()`, `oxos_kernel_version()`, `oxos_title_path()` |
| Data | `oxos_ini_section("section", keys, count)`, `oxos_ini_value(keys, count, "key")`, `oxos_ini_free(keys)`; `oxos_ini_sections(names, count)` (C++) |
| State page | `oxos_state()`: 4 KB kept from launch to launch until a cold boot (zero at first, and for a new `Version`) |
| Files and folders | `oxos_file_read`, `oxos_file_write`, `oxos_file_open`, `oxos_file_create`, `oxos_file_delete`, `oxos_file_rename`, `oxos_file_exists`, `oxos_file_list`; `oxos_directory_create`, `oxos_directory_delete`, `oxos_directory_rename`, `oxos_directory_exists`, `oxos_directory_list`; `oxos_list_free` |
| Hooks | `oxos_hook(NtOpenFile, My_NtOpenFile)`, `oxos_next(NtOpenFile)(...)` (in `ExtensionStart`) |
| Title events | `oxos_on_title_loading`, `oxos_on_title_loaded`, `oxos_on_title_exiting` (in `ExtensionStart`); `oxos_title_redirect` starts another XBE instead |
| Toasts | `oxos_toast_enqueue` (any IRQL, hooks too; never waits), `oxos_toast_enqueue_wait`, `oxos_toast("...")`, `oxos_on_toast` (C++; `examples/example_toast`); the default place and colours follow the user's `[toasts]` settings |
| Pads, launches, resets | `oxos_on_pad_changed`, `oxos_pad_state`, `oxos_pad_report` (a virtual USB controller's report); `oxos_title_launch` (an XBE or the dashboard), `oxos_console_reset`, `oxos_title_pause` (hold the title still a moment) (C++; used by `oxos_igs` and `oxos_usb`) |
| Debuggers | `oxos_debug_port()`: attach a debugger to the kernel's traps, or register a debug transport for `oxos_gdb.xos`; polled, interrupts off (`oxos_sdk.h` §9); its `SetThreadSwitchHook` calls a hook at every context switch (API 1.4.1); `oxos_trap_handler` (sees page faults and debug traps first); for a crash dump, `oxos_bug_check_status` (the bug-check screen's status lines) and `oxos_file_sectors` (a file's sectors on the disk) |
| Disk check | `oxos_disk_check(Volume, Options, Report)`: checks a hard disk volume after a power cut, repairs it with `OXOS_DISK_CHECK_REPAIR` (API 1.4.0; spec/oxos_internal/61) |
| Run once | `.Flags = OXOS_RUN_ONCE` in the descriptor: the kernel frees the extension's image before the title starts; its state page and what it allocated stay. No `RunLoop`, `Terminate` or hooks, and only the title-loading and title-loaded events (spec oxos_internal/34 §4.3a; used by `oxos_trainers`) |
| Code of its own | `oxos_code_allocate(Bytes)`, `oxos_code_free(Code, Bytes)`: memory code can run from, for code read from a file (API 1.4.2; used by `oxos_trainers`) |
| Extension list | `oxos_extension_count()`, `oxos_extension_info()`: every extension of this launch with its state bits; `oxos_extension_set_state()` sets your own (high 16) bits, `oxos_extension_set_status()` your status line |
| The C library | `strlen`, `strcmp`, `strcasecmp`, `strchr`, `strstr`, `strlcpy`, `snprintf`, `strtoul`, `memcpy`, `memset`, `toupper`, `isdigit`, ... |
| The kernel | every Xbox kernel function by name, as `include/oxos_kernel.h` declares it (`NtReadFile`, `KeTickCount`, `HalWriteSMBusValue`, ...) |

## 7. Things to know
- **API version:** this SDK builds for API 1.4.2 (`OXOS_API_VERSION`). A kernel loads extensions built for API 1.1.0 up to its own version.
- **Each launch starts afresh:** extensions are reloaded before each title, so globals start over. Only the state page carries over.
- **`ExtensionRunLoop` returns quickly:** one thread calls every extension's, about every millisecond. Do a little per call, time it with `KeTickCount`; a call
  over 500 ms is logged.
- **Hooks see only the title's calls**, not the kernel's (nor `oxos_file_*`). A hook has the kernel function's arguments, passes the call on with `oxos_next`,
  and may run on several of the title's threads at once (`InterlockedIncrement`).
- **The `Rtl*` functions** are for hooking; your own code uses the C library.
- **No floating point, MMX or SSE:** the kernel does not save those registers for extensions (the build rules turn them off).
- **Crash dumps:** with crash dumps on (`save_crash_dump = yes` for `oxos_gdb`), a crash saves the console's memory, and `tools/oxos_crash_dump.py
  report --symbols FOLDER` in the OXOS repository reads it back to your extension's source lines when `FOLDER` has `NAME.dwarf.elf`. Build with
  `make OXOS_OBJCOPY=llvm-objcopy OXOS_GNU_OBJCOPY=objcopy` (both on the PATH) for it: `NAME.dwarf.elf` beside `NAME.xos`, which is the same link without
  the debug information (and with frame pointers, so backtraces get through your functions).
- **C++:** classes, virtual functions and `new`/`delete` work (`new` takes the kernel's pool and gives `nullptr` when it is full: check it; free what you
  allocate before your title ends). No exceptions, RTTI or static constructors. Large local arrays work, but kernel stacks are small: keep big buffers in pool
  memory or globals.

## In the SDK
| File | Contents |
|---|---|
| `include/oxos_sdk.h` | what an extension includes: the descriptor, the SDK's functions, the title events |
| `include/oxos_kernel.h` | the Xbox kernel's functions and the C library (generated from the kernel) |
| `lib/oxos_sdk.lib` | the one library: the SDK's functions, C functions the kernel lacks, C++'s `new` and `delete`, the kernel's import library |
| `oxos_extension.mk` | the build rules (the flags, for your own build) |
| `oxos_extensions.ini` | a sample listing the examples, for `C:\OXOS\` |
| `examples/` | the four examples, each with its `NAME.ini` |
 **The SDK's source** (`sdk/` in the OXOS repository): the headers, `src/oxos_sdk.cpp` (with `src/oxos_extension_context.h`, shared with the kernel, not
shipped), `src/oxos_cpp_support.cpp` (C++'s `new`, `delete` and pure virtual call), and what `tools/gen_oxos_sdk.py` generates from the kernel
(`include/oxos_kernel.h`, `src/oxoskrnl.def`, `src/oxos_c_library.cpp`,
`src/kernel_table_check.c`). The examples are built only from the package, so what ships is what is tested.
