# 34. Kernel extensions (OXOS's own)

Status: **implemented, released in v0.4.7b (2026-11-15).** In the kernel: the loader (linked on its own, run from a disk cache, §8.1), hooks, events, Start,
RunLoop and Terminate, state pages, safe mode, the runtime exports for extensions (§9.1), and the SDK's C base with its tests (§9, §9.3: `make -C kernel
test_extensions`). Not yet: `oxos_resolve_path` (§5.1), naming a crashed extension on the error screen (§3.4), the OXOS features as extensions (§10).
Sections marked *open* are decisions still to make.

A kernel extension is a DLL, file type `.xos`, that the kernel loads from the hard disk before each title and runs in kernel mode, with the kernel's own rights.
It can watch and change what titles ask of the kernel (hooks on kernel functions), act when titles start and end (events), run its own thread while a title
runs, and keep a page of state from one title to the next. The model is a Linux loadable kernel module: a file, an init and an exit function, a version check,
and the kernel's exported functions as its API.

Background used here: the call tracer's thunk wrapping (spec/oxos_internal/01 §2), the quick reboot and persisted memory (spec/stock/02 §1, spec/stock/09,
`kernel/src/arch/quick_reboot.S`), the title launch (spec/stock/05), X at boot (spec/oxos_internal/32), launch redirects and the shared ini reader
(spec/oxos_internal/33, 25 §3.1).

## 1. Terms
| Term | Meaning |
|---|---|
| extension | one `.xos` file, loaded into the kernel |
| launch | the start of one title: a cold boot's title or dashboard, or a title started through the launch data page after a quick reboot |
| generation | the number of launches since the cold boot (1 = the cold boot's title) |
| chain | the extensions hooking one kernel function, in `oxos_extensions.ini` order, ending at the kernel's own function (§7.1) |
| state page | one 4 KB page per extension that keeps its contents across launches (§6) |
| SDK | the header (with its inline helpers), import library and build files extensions are made with (§9) |

## 2. Linux, side by side
| Linux module | OXOS kernel extension |
|---|---|
| `foo.ko` in `/lib/modules/…` | `foo.xos` in `C:\OXOS\extensions\` |
| `/etc/modules-load.d`, `modprobe.d` options | `C:\OXOS\oxos_extensions.ini`: which extensions load, their order, their settings (§3.1) |
| `insmod` / `rmmod` | `enabled = yes` / `no` (or add / remove the section) in `oxos_extensions.ini`; counts from the next launch |
| `module_init` / `module_exit` | `ExtensionStart` / `ExtensionTerminate` (§4) |
| module parameters | settings at the top of the extension's own `NAME.ini`, read with `oxos_setting("key")` (§3.1) |
| `MODULE_LICENSE`, `MODULE_AUTHOR`, `MODULE_DESCRIPTION` | none: the descriptor has only a name and a version (§4.1, §11) |
| vermagic (refuses a module built for another kernel) | `ApiVersion` in the descriptor (§4.2) |
| `EXPORT_SYMBOL` symbols | the `oxoskrnl.exe` exports (332 functions, 34 variables), declared in `oxos_kernel.h`, called by name (§7.1) |
| `kthread_run`, a kernel timer | `ExtensionRunLoop`, called about every millisecond by the kernel's one loop thread (§4.3) |
| `printk` / `dmesg` | `oxos_log`, written to `C:\OXOS\log\extensions.log` and the debug serial port (§5.1) |
| kprobes / ftrace on syscalls | hooks on kernel functions, as titles call them (§7.1) |
| `init=/bin/sh`, `modprobe.blacklist` | hold **B** at boot: safe mode, no extensions (§3.3) |
| kbuild | the SDK's `oxos_extension.mk` (§9) |

The main difference: Linux keeps a module loaded until it is removed. OXOS **reloads every extension from the disk at each launch**, because a quick reboot
restarts the kernel (§3.2). Only the state page carries over.

## 3. Loading

### 3.1 `oxos_extensions.ini`: which extensions, in which order
**Without `C:\OXOS\oxos_extensions.ini`, no extension is loaded**, whatever is in the folder; as with launch redirects and the patch file, nothing
happens without the file (decided 2026-11-13).

- **The file:** `C:\OXOS\oxos_extensions.ini` (`\Device\Harddisk0\Partition2\OXOS\oxos_extensions.ini`; `/C/OXOS/oxos_extensions.ini` on an exFAT disk), text,
  at most 64 KB, read with the ini reader the other OXOS files use (`shared/ini_file/ini_file.cpp`, the same format rules: sections, `key = value`, `;` and
  `#` comments, LF or CR LF).
- **The extensions:** `C:\OXOS\extensions\` (`/C/OXOS/extensions/` on exFAT). Only files named in the ini are read; other files in the folder are ignored, so an
  extension can keep its data next to it.

```ini
; Extensions load top to bottom. The first one sees a title's calls first (the outermost hook); its
; oxos_next calls go to the next one down, and the last one's to the OXOS kernel (§7.1).

; C:\OXOS\extensions\savewatch.xos
[savewatch]
extension = savewatch.xos
enabled = yes

; kept in the list, not loaded (enabled = no, or no enabled line at all)
[cheats]
extension = cheats.xos
enabled = no

; any other key is a setting for this extension (the older place: settings belong in netlog.ini, below)
[netlog]
extension = netlog.xos
enabled = yes
host = 192.168.1.10
port = 9000
```

Comments go on lines of their own: as in the other OXOS ini files, a value is the rest of its line, so a `;` after a value would be part of it
(spec/oxos_internal/33 §1).

- **Sections:** one per extension, loaded **in the file's order**. The name in the brackets is the user's: it is shown in the serial log and on the error
  screen. The extension's own descriptor `Name` (§4.1) decides which state page it gets (§6), so renaming a section keeps the state.
- **`extension =`** (required): the `.xos` file's name in the extensions folder (no path, no subfolders).
- **`enabled = yes`** (required to load it; user, 2026-11-15): an extension is off unless its section says `enabled = yes`. Missing, `no` or anything else
  (counted as a line not understood) leaves it off, so an extension never loads by accident and can be switched off without deleting it or its settings.
- **`logging_enabled = yes`** (user, 2026-11-16: per extension, the user's choice; 2026-11-17: off means off, the serial port too, and off unless turned
  on): its `oxos_log` lines go where the extension's log target says. Missing, `no` or anything else: the extension logs nothing, neither
  `C:\OXOS\log\extensions.log` nor the debug serial port, whatever it asked with `oxos_set_log_target`. The extension does nothing for it (§5.1): it is
  passed on as one of its settings, and the kernel and the SDK apply it.
- **Settings and data: the extension's own file, `C:\OXOS\extensions\NAME.ini`, next to `NAME.xos`** (the same name; implemented 2026-11-15, user: "less
  crowded root"). It holds two kinds of things, read two ways:

  | | Where in `NAME.ini` | Read | Limits | From |
  |---|---|---|---|---|
  | **Settings** | the keys at the top, before the first `[section]` | by the loader, into memory, when the extension loads | at most 32, values up to 255 characters, one-word keys | `oxos_setting()`, anywhere, hooks included |
  | **Data** | the `[sections]` after the settings | from the disk, one section each time it is asked for; the rest of the file is never in memory | none (the file up to 1 MB for its settings to be read) | `oxos_ini_section()`, only where the disk may be read (not in hooks) |

  The loader reads `NAME.ini` whole (at most 1 MB) before the title loads, keeps the settings and frees the rest at once (`extensions::LoadSettings`,
  `ini_file::ParseOwnSettings`). Settings still in the extension's section of `oxos_extensions.ini`, the older place, are used for the keys `NAME.ini` does not
  set, so setups from before keep working; `oxos_extensions.ini` itself only needs `extension =` and `enabled =`.
- **Errors**, as in the other ini files: a line that cannot be read is skipped and counted; a section without `extension =`, a file that is missing or is not a
  valid `.xos`, a second section naming the same file: skipped and logged. The other sections still load.
- **Limits:** at most 8 extensions loaded; each file at most 256 KB; all loaded images together at most 512 KB. A section past a limit is skipped and logged.

### 3.2 When
At **every launch**, after the disk is mounted and before the title is chosen and loaded:
- cold boot: before the disc, the dashboard or a netbooted title (`titles::LaunchAtColdBoot`, `kernel/src/titles/title_loader.cpp`);
- quick reboot: before `titles::LaunchTitle` reads the launch data page, so an extension sees every title start (§7.2).

A quick reboot restores the kernel's `.data`, zeroes its `.bss` and stops every thread (`quick_reboot.S`). The extensions' images, threads, hooks and events are
all gone after it; the kernel reads `oxos_extensions.ini` and the files again and calls each `Start` again. Each launch therefore starts from what is on the
disk: a change to the ini or a file counts from the next launch, and a broken image in memory cannot outlive one title.

Not loaded:
- **The OXOS File Manager** (X at boot, spec/oxos_internal/32): it runs with no extensions, so a broken extension can always be switched off or deleted from it.
- **Safe mode** (§3.3).

### 3.3 Safe mode: B at boot
- Holding **B** during the boot splash, like X for the File Manager (`kernel/src/gamepad/gamepad.cpp` reads the pads between the splash's frames; B is the
  report's analog byte 5, X byte 6), starts the console in safe mode: no extension is loaded at this launch or any launch until the next cold boot.
- The flag is kept in the persisted section (`XK_PERSIST`), so it survives quick reboots and is cleared by a cold boot.
- The serial log says `extensions: safe mode (B at boot): none loaded`.
- X and B together: the File Manager (which loads none anyway).
- Limitation: without an AV pack there is no splash and no button is read (as for X today); the extensions then load. The way out is the same as for any file on
  the disk: FTP from a working title, or the disk on a PC.
- *Planned (user, 2026-11-15; spec/oxos_internal/39 §1.1):* the buttons read with or without the splash, and B becomes **safe boot**: no extensions, none of
  OXOS's ini files (launch redirects included, unlike §10 today) and no OXOS EEPROM settings; the splash shows, and X during it opens the File Manager.

### 3.4 A failing extension
- **Refused by the loader** (bad format, too large, wrong `ApiVersion`, an import other than `oxoskrnl.exe`, a missing kernel ordinal): skipped and logged; the
  others load.
- **`Start` returns FALSE:** the image and its state page are freed, its hooks and events are dropped, the others go on.
- **A crash in extension code** (in `Start`, `RunLoop`, `Terminate`, a hook or an event): the kernel's fatal error screen (spec/oxos_internal/29) names the
  extension (its section name) when the faulting address lies in an extension's image, and says "Hold B at boot to start without extensions". *Open:* also mark
  that extension off for the rest of the boot (a persisted "crashed" list), so the next launch skips it without B.

## 4. The extension's interface
An extension has up to three functions of its own and a descriptor that names them; everything else it does through the SDK's functions (§5.1) and the kernel's
(§7.1). The same code is C17 and C++20: `sdk/include/oxos_sdk.h` is written so (decided 2026-11-14: plain functions and macros, no class).

### 4.1 The descriptor
Each `.xos` exports one data symbol by name, **`oxos_extension`**, an `OXOS_EXTENSION` (at the end of `sdk/include/oxos_sdk.h`, which the kernel includes too,
without `oxos_kernel.h`). `OXOS_DEFINE_EXTENSION(...)` writes it, after the extension's functions are declared:

```c
static BOOLEAN ExtensionStart(void);
static void ExtensionRunLoop(void);
OXOS_DEFINE_EXTENSION(.Name = "example_run_loop", .Version = "1.0.0", .Start = ExtensionStart, .RunLoop = ExtensionRunLoop);
```

```c
typedef struct OXOS_EXTENSION {
    ULONG Magic;             // 'XOSX'
    ULONG ApiVersion;        // OXOS_API_VERSION of the SDK it was built with (§4.2)
    OXOS_CONTEXT **Context;  // where the kernel puts the launch's context before Start: the SDK's oxos_context (§5)
    const char *Name;        // short name, the key of its state page (§6), e.g. "netlog"
    const char *Version;     // the extension's own version, e.g. "1.2.0"
    ULONG Flags;             // OXOS_RUN_ONCE (§4.3a), or 0
    BOOLEAN (*Start)(void);  // required: before each title; FALSE unloads the extension
    void (*RunLoop)(void);   // optional: again and again while the title runs (§4.3)
    void (*Terminate)(void); // optional: when the title starts another title or the dashboard
} OXOS_EXTENSION;
```

The macro fills `Magic`, `ApiVersion` and `Context`; the extension gives the rest, in this order (C++ wants designated fields in declaration order). The kernel
refuses a descriptor whose `Context` does not point inside the extension's own image.

### 4.2 Versions
- `OXOS_API_VERSION` is `major.minor.patch`, encoded `major << 16 | minor << 8 | patch` (1.4.2 is `0x00010402`). The kernel loads an extension whose major
  equals its own and whose version is at most its own and at least `OXOS_API_OLDEST_VERSION` (1.1.0). SDKs through 1.4 stored `major << 16 | minor`
  (1.4 = `0x00010004`); the kernel reads those as `1.x.0`, so 1.1.0 to 1.4.0 extensions still load.
- Within a major, the API only grows: new functions are added at the end of the context's tables, which carry their own size (§5), and existing ones keep their
  meaning.
- A new major is needed only to change or remove something; extensions are then rebuilt with the new SDK.
- **1.1.0 (2026-12-03):** the export ordinals were regrouped (§9.1), so an extension built with an SDK before 1.1.0 would call the wrong functions. The user
  chose a minor step, not 2.0; `OXOS_API_OLDEST_VERSION` is 1.1.0, so the kernel refuses those extensions (`API_VERSION`, §4.5) and they are rebuilt with the
  new SDK.
- **1.2.0 (2026-12-04):** export 442 `oxos_extension_set_status` and `OXOS_EXTENSION_INFO`'s `StatusText` (§4.5). 1.1.0 extensions still load; a 1.2.0 one
  needs a 1.2.0 kernel.
- **1.3.0 (2026-12-07):** export 416 `oxos_title_pause` (§9.1), for `oxos_igs`'s screenshot (spec 48 §3.5). 1.1.0 and 1.2.0 extensions still load; a 1.3.0 one
  (every extension built with this SDK, `oxos_gdb` included) needs a 1.3.0 kernel.
- **1.4.0 (2026-12-11):** export 417 `oxos_disk_check` (§9.1): a hard disk volume checked for what a power cut leaves, and mended. 1.1.0 to 1.3.0 extensions
  still load; one built with this SDK needs a 1.4.0 kernel.
- **1.4.1 (2026-12-16):** `OXOS_DEBUG_PORT` gains `SetThreadSwitchHook` (spec 51 §2). 1.1.0 to 1.4.0 extensions still load; one built with this SDK needs a
  1.4.1 kernel.
- **1.4.2 (2026-12-30):** exports 418-419 `oxos_code_allocate` and `oxos_code_free` (§8.2, §9.1), for `oxos_trainers`' trainer, and 420
  `oxos_video_switch_upscale`, for `oxos_igs`' `upscale`. 1.1.0 to 1.4.1 extensions
  still load; one built with this SDK needs a 1.4.2 kernel.

### 4.3 The order of calls in one launch
1. The loader reads `oxos_extensions.ini`, loads each enabled extension's image (§8) in order, and fills an `OXOS_CONTEXT` for it (§5).
2. **`Start()`** of each, in order, on the loading thread, before the title is loaded; the kernel has put the context in the extension's `oxos_context` first.
   Here the extension hooks kernel functions (§7.1), registers for events (§7.2) and reads its state page (§6) and settings. It returns `TRUE`, or `FALSE` to be
   unloaded (§3.4). It must return promptly: the title waits for it.
3. After every `Start`, the loader links the chains (§7.1) and is freed (§8.1).
4. **The run loop** starts, whenever an extension is loaded (since 2026-11-23: it also delivers the pads' changes, §7.3, and shows the toasts any extension
   may queue, spec/oxos_internal/36): **one** kernel thread for all extensions, which waits 1 ms, delivers those, calls the `RunLoop()` of each
   extension that has one in `oxos_extensions.ini` order, and starts again. An extension does not choose when it is called and never waits for the kernel: the
   kernel owns the timing and the stop. `RunLoop` is the place for work that would hold up the title in `Start` (a server, a timer, file I/O), a little at a
   time; it keeps its own time with `KeTickCount`. It must return quickly, since every other `RunLoop` waits for it: a call that takes over **500 ms** is logged
   as `extension NAME delayed extension loop by N ms` in `C:\OXOS\log\extensions.log` (the kernel's log files, spec/oxos_internal/35) and on the debug serial
   port. An extension with only hooks and events has no `RunLoop`; the loop thread runs for the pads and toasts all the same.
5. The title runs. Hooks and events are called as the title calls the kernel and as launches happen.
6. **`Terminate()`**, if set, when the title quick-reboots to start another one (`HalReturnToFirmware(2)`), before the kernel's shutdown notifications, on the
   thread that asked for the reboot. The run loop is stopped first: no `RunLoop` is called after the one in progress, which gets up to 500 ms to return when the
   title asked for the reboot at `PASSIVE_LEVEL` (a title rebooting at a raised IRQL cannot wait); one still running then is logged the same way, with the time
   it has taken so far. The state page is already in memory and needs no saving; `Terminate` is for closing files and network connections. *Open:* whether
   `Terminate` runs on a full reset or power-off (it does not today).

### 4.3a Run-once extensions (proposal 2026-11-15, built 2026-12-30)
User, 2026-11-15: "extensions have the ability to run once and exit and free up memory for things like trainers and other usecases where extensions have a
finite lifespan". An extension that only prepares the title (`oxos_trainers.xos`, spec/oxos_internal/37) has nothing to do once the title runs. With
`.Flags = OXOS_RUN_ONCE` in its descriptor the kernel frees its image before the title's first instruction.

| | |
|---|---|
| Its life in one launch | `Start` as for every extension (§4.3 step 2), its title-loading and title-loaded events (§7.2), then the kernel frees its image. Loaded again at the next launch |
| Refused | a descriptor with a `RunLoop` or a `Terminate` (`BAD_IMAGE`, §4.5); a hook (§7.1) and every event but title-loading and title-loaded: `STATUS_NOT_SUPPORTED`, so `oxos_hook` and the `oxos_on_` functions return FALSE. Each would call freed code |
| Freed | the image's pages, and the code window's page table when nothing else is in the window |
| Kept | its state page (§6), what it allocated (`oxos_code_allocate`, pool), its settings (§3.1), its place in the list of loaded extensions |
| Its entry in the list (§4.5) | LOADED, with `Base` null and `ImageSize` 0 |
| Its own duty | no thread, timer, DPC or pointer of its own leads into its image after the title-loaded event |
| An older kernel | does not know the flag and keeps the extension loaded. The API version is the same |

- **The order:** a run-once extension's descriptor is forgotten when its `Start` returns, before the run loop's thread starts, so that thread never meets one
  that goes away. After the title-loaded event the kernel modules (`UnloadRunOnceExtensions`, spec/oxos_internal/43) clear its events, its list entry and its
  image size, then free the pages. gdb's list of libraries (spec/oxos_internal/51) leaves out an extension without an image.
- **The run loop's thread** runs also when every loaded extension is run-once: it reads the pads and shows the toasts.

### 4.4 An extension
The SDK's three examples show the parts one at a time (`sdk/examples`), each named for what it shows, and each logs its start and its end: `example_run_loop` (a
`RunLoop` that keeps time, a number setting), `example_kernel_hook` (a hook on `NtOpenFile`) and `example_title_event` (a title event with user data, the state
page, and kernel functions called by name: for the title its `led_title` setting names, the event notes it and the `RunLoop` turns the front LED orange a second
later with `HalWriteSMBusValue`, after the kernel's green). A whole extension:

```c
#include <oxos_sdk.h>

static BOOLEAN ExtensionStart(void);
static void ExtensionTerminate(void);

OXOS_DEFINE_EXTENSION(.Name = "nodelete", .Version = "1.0.0", .Start = ExtensionStart, .Terminate = ExtensionTerminate);

static LONG Refused; // this title's refused deletes; the title may delete from several threads at once

// A hook: the title's NtDeleteFile calls come here. This one answers them itself, without passing them on.
static NTSTATUS NTAPI RefuseNtDeleteFile(POBJECT_ATTRIBUTES Name) {
    InterlockedIncrement(&Refused);
    return STATUS_ACCESS_DENIED;
}

static BOOLEAN ExtensionStart(void) {
    oxos_log("loaded, launch %lu", oxos_launch_number());
    return oxos_hook(NtDeleteFile, RefuseNtDeleteFile);
}

static void ExtensionTerminate(void) {
    oxos_log("refused %ld deletes", Refused);
}
```

### 4.5 The list of extensions: exports 439-441 (2026-11-29)
What a title or an extension can learn about this launch's extensions without reading OXOS's files: XODK Dash lists them and shows the debugger's state
from it (spec/oxos_internal/51 §3.5). Titles find the exports by ordinal; a stock kernel has none, and XODK Dash then reads the ini files itself.
- **`ULONG oxos_extension_count(void)`** (440) and **`BOOLEAN oxos_extension_info(ULONG Index, OXOS_EXTENSION_INFO *Info)`** (441, `oxos_sdk.h` §9):
  cdecl, any IRQL, no locks, cheap enough for every frame. The caller sets `Info->Size`; the kernel fills that many bytes (a later struct only adds fields
  at its end). FALSE for an index past the count or a null `Info`.
- **`void oxos_extension_set_state(const OXOS_CONTEXT *Context, ULONG Mask, ULONG Bits)`** (439), for extensions (`oxos_context`): the `Mask` bits of
  the high 16 bits of its own entry (found by its image base) become those of `Bits`, atomically, at any IRQL, from `Start` on. The kernel's bits stay.
- **The entries**, in this order: each section of `oxos_extensions.ini` the parser accepted (§3.1), then each `.xos` in `C:\OXOS\extensions\` that no
  section names; up to 32. Empty in safe mode (B at boot) and without `oxos_extensions.ini`. Built before the loads (an extension's `Start` can set its
  bits), in one pool block of the entries' size (208 bytes each since API 1.2), which the title's quick reboot frees; the folder is listed once per launch.
- **`void oxos_extension_set_status(const OXOS_CONTEXT *Context, const char *Text)`** (442, API 1.2), for extensions: its own entry's `StatusText`, 63
  characters kept, replaced at each call (NULL or empty clears it); any IRQL. It and `oxos_extension_info` copy with interrupts off (one processor), so a
  reader sees the old line or the new one, never a mix. For dashboards: `oxos_gdb` puts its network address there (spec/oxos_internal/52 §8).

| `OXOS_EXTENSION_INFO` | |
|---|---|
| `Size` | set by the caller |
| `Name[32]` | its section in `oxos_extensions.ini`; for a file no section names, its file name without `.xos` |
| `File[64]` | its file in `C:\OXOS\extensions\` |
| `Version[24]` | its descriptor's version once its image was mapped (LOADED, and FAILED after the mapping), else empty |
| `State` | the bits below (low 16) and the extension's own (high 16, its spec) |
| `Reason`, `Status` | FAILED: why (below); `Status` the read's NTSTATUS for NOT_READ |
| `Base`, `ImageSize` | LOADED: its image; null and 0 once a run-once extension's is freed (§4.3a) |
| `StatusText[64]` | API 1.2: the extension's own status line (export 442), else empty; a 1.1 kernel fills 144 bytes and leaves it as the caller had it |

| Bit (low 16: the kernel's) | Value | Set when |
|---|---|---|
| `OXOS_EXTENSION_INSTALLED` | 0x0001 | its file is in the folder |
| `OXOS_EXTENSION_LISTED` | 0x0002 | a section of `oxos_extensions.ini` names it |
| `OXOS_EXTENSION_ENABLED` | 0x0004 | that section says `enabled = yes` |
| `OXOS_EXTENSION_LOADED` | 0x0008 | it runs for this title, or ran once for it (`Start` returned TRUE) |
| `OXOS_EXTENSION_FAILED` | 0x0010 | enabled but not loaded: `Reason` |
| (reserved) | 0x0020-0x8000 | 0 |

| `Reason` (FAILED) | Why (the loader's log line says the same) |
|---|---|
| `NOT_READ` (1) | the file could not be read (`Status`, e.g. not found: then INSTALLED is clear too) |
| `BAD_IMAGE` (2) | not a valid `.xos` image, no `oxos_extension` descriptor, a damaged one, or a run-once extension with a `RunLoop` or a `Terminate` (§4.3a) |
| `NO_MEMORY` (3) | no memory for its image or its state page |
| `TOO_LARGE` (4) | the loaded images together would pass 512 KB |
| `API_VERSION` (5) | built for another kernel API version: an SDK newer than the kernel, or one before `OXOS_API_OLDEST_VERSION` (§4.2) |
| `START_FALSE` (6) | its `Start` returned FALSE: it declined (its own log says why); its own bits are cleared |

The high 16 bits belong to each extension, documented in its own spec: `oxos_gdb.xos` in spec/oxos_internal/51 §3.5.
**Checked by** `make test_extensions` (extension_test's RunLoop: itself LOADED with its version and image, failload's START_FALSE, badversion's and oldversion's
API_VERSION, the switched-off section LISTED but not ENABLED, unlisted.xos INSTALLED only, a short `Size` filled no further, bad indexes refused, its own bits
set and kept) and `make test_gdb_extension` / `test_gdb_network` (the test title finds oxos_gdb LOADED with OXOS_GDB_ATTACHED while gdb is attached).

## 5. The context
The kernel fills an `OXOS_CONTEXT` for each extension at each launch, in pool memory that stays valid until the title ends, and puts its address in the
extension's `oxos_context` (through the descriptor, §4.1) before `Start`. Extension code never touches it, and `oxos_sdk.h` declares it only as an opaque type:
the SDK's functions (§5.1) read it. Its layout is in `sdk/src/oxos_extension_context.h`, shared by the kernel and the SDK's library and not shipped. Everything
an extension knows about the kernel, beyond the `oxoskrnl.exe` exports, comes through it; kernel addresses found some other way change with every build.

```c
struct OXOS_CONTEXT {
    ULONG Size;                  // sizeof(OXOS_CONTEXT) of the kernel that filled it
    ULONG ApiVersion;            // the kernel's OXOS_API_VERSION
    const char *KernelVersion;   // e.g. "0.4.7"                                         oxos_kernel_version()
    ULONG Generation;            // launches since the cold boot: 1 = the cold boot's title  oxos_launch_number()
    ULONG BootFlags;             // OXOS_BOOT_COLD or OXOS_BOOT_QUICK (the memory size: Kernel->MemoryPages)

    // This extension
    const char *SectionName;      // its section in oxos_extensions.ini: oxos_log's "[name]"
    const OXOS_SETTING *Settings; // its settings: the top of NAME.ini, then its section's keys (§3.1)  oxos_setting()
    ULONG SettingCount;
    PVOID ImageBase;              // where it is loaded this launch (a different address each launch is possible)
    ULONG ImageSize;
    PVOID State;                  // its state page (§6): 4096 bytes, never null         oxos_state()

    const OXOS_API *Api;            // the loader's functions (§5.1): only during Start, null afterwards
    const OXOS_KERNEL_INFO *Kernel; // read-only facts about the console and the title (§5.2)
    ULONG LogTarget;                // where oxos_log writes                              oxos_set_log_target()
    const char *INIPath;            // its own C:\OXOS\extensions\NAME.ini (\Device\... path)   oxos_ini_section()
};
```

### 5.1 Functions
**The SDK's** (`sdk/include/oxos_sdk.h`, in `lib/oxos_sdk.lib`, built on the kernel's exports), with C names, so C and C++ extensions call the same ones:

| Function | What it does |
|---|---|
| `oxos_log(Format, ...)` | one line, as printf formats it, prefixed with the extension's section name, to where the log target says: the kernel's debug log (the serial port of a `SERIAL=1` kernel; a release kernel keeps nothing of it), `C:\OXOS\log\extensions.log` (spec/oxos_internal/35; at `PASSIVE_LEVEL` only), or both. The kernel adds the name and sends it on (export 438, §9.1). Only with `logging_enabled = yes` in the extension's section (§3.1); without it nothing at all: the loader starts the target empty, and the SDK's `oxos_log` returns before writing (the export itself does not read settings: resident code costs title memory, and a check there cost a page) |
| `oxos_set_log_target(Target)` | where `oxos_log` writes from then on: `OXOS_LOG_SERIAL`, `OXOS_LOG_FILE` or both; at any time. The kernel starts each extension with `logging_enabled = yes` at both (user, 2026-11-14: a release kernel has no serial output, so the serial half costs nothing there, and a debug or trace kernel prints the lines too), and at neither without it, which a target set here does not overrule |
| `oxos_setting(Key)` | the value of the setting `Key` (any case), or null: the top of the extension's own `NAME.ini`, then its section in `oxos_extensions.ini` (§3.1). In memory: any time, hooks included. The kernel owns the text, valid until the title ends |
| `oxos_setting_number(Key, Default)` | the value of `Key` as a whole decimal number, or `Default` when it is missing or does not start with a digit (user, 2026-11-14: extensions should not each parse digits) |
| `oxos_ini_section(Section, Keys, Count)`, `oxos_ini_value(Keys, Count, Key)`, `oxos_ini_free(Keys)` | data (§3.1): one `[Section]` of the extension's own `NAME.ini` (any case), read from the disk at this call, 4 KB at a time, so the file never sits in memory: an array of its keys and values (keys may have spaces) in one block `oxos_ini_free` frees; `STATUS_OBJECT_NAME_NOT_FOUND` without the file or the section; `STATUS_INVALID_DEVICE_STATE` above `PASSIVE_LEVEL` (never from a hook). C++ only, as `oxos_file_list` |
| `oxos_ini_sections(Names, Count)` | the names of the `NAME.ini`'s sections, in the file's order, read the same way, as `oxos_file_list` gives names (`oxos_list_free`): for an extension whose sections the user names (spec/oxos_internal/48's shortcuts). C++ only |
| `oxos_launch_number()`, `oxos_kernel_version()`, `oxos_title_path()` | launches since the cold boot (1 = the cold boot's title); the kernel's version; the running title's XBE as a `\Device\` path (`Kernel->TitlePath`, §5.2), null before the title-loaded event |
| `oxos_state()` | the state page (§6): never null, all zero at the first launch and when the extension's `Version` changes |
| `oxos_file_read(Path, Buffer, BufferSize, &Size)`, `oxos_file_write(Path, Data, Size)` | a whole file into the extension's buffer (too small: `STATUS_BUFFER_TOO_SMALL`, `Size` says how large it is), or written (created or replaced) |
| `oxos_file_open`, `oxos_file_create`, `oxos_file_delete` | the kernel's own `io::OpenFile`, `io::CreateFile`, `io::DeleteFile`, exported as they are at 402-404 (`kernel/exports.txt`'s `kernel_symbol` column names them; 405 is `io::RenameFile`, for the SDK's renames). A handle is read and written with `NtReadFile`/`NtWriteFile` and closed with `NtClose` |
| `oxos_file_rename`, `oxos_file_exists`, `oxos_directory_create`, `oxos_directory_delete`, `oxos_directory_rename`, `oxos_directory_exists` | the SDK's, on those: by path (user, 2026-11-14: `oxos_file_*` and `oxos_directory_*` names). Every one of these opens inside the kernel: no extension's hook sees it (§7.1) |
| `oxos_file_list(Folder, Names, Count)`, `oxos_directory_list(...)`, `oxos_list_free(Names)` | the names of a folder's files, or of its folders: an array of `Count` names (`char **`, a null after the last) in one block of pool memory, which `oxos_list_free` frees (user, 2026-11-14: the usual array-and-count pattern, not callbacks; C++ references, `char **&` and `uint32_t &`, so C extensions do without them). On `NtQueryDirectoryFile`, read twice: counting, then copying |
| `oxos_hook(Function, Hook)`, `oxos_next(Function)` | hooks a kernel function, named as `oxos_kernel.h` declares it, and passes a call on (§7.1); in `ExtensionStart` only |
| `oxos_on_title_loading`, `oxos_on_title_loaded`, `oxos_on_title_exiting` `(Callback, UserData)` | registers for an event (§7.2), each with its own typed callback; in `ExtensionStart` only |
| `oxos_resolve_path(DosPath, Buffer, BufferSize)` | *planned:* `E:\Apps\x.xbe` to `\Device\Harddisk0\Partition1\Apps\x.xbe`, the kernel's drive table (spec/oxos_internal/33 §1) |

**The loader's (`OXOS_API`)**, which the SDK's hook and event functions call: a table of `NTAPI` function pointers, starting with its own `Size`. They belong to
the loader (§8.1), which is gone once every `Start` has returned, so they work **only during `Start`**: the kernel clears `Context->Api` before it frees the
loader, and the SDK's functions then return FALSE.

| Function | What it does |
|---|---|
| `HookFunction(Context, Function, Hook)` | hook the kernel function at `Function` as titles call it (§7.1) |
| `RegisterEvent(Context, Event, Callback, UserData)` | be called at a launch event (§7.2) |

**The kernel's own functions:** every `oxoskrnl.exe` export, declared in `sdk/include/oxos_kernel.h` under its own name (`NtCreateFile(...)`), with the
prototype the kernel declares (§9.2). The memory functions and the compiler's helpers are the kernel's too (§9.1).

## 6. The state page
One page, 4096 bytes, per extension, that keeps its contents from one launch to the next until the next cold boot.

- **What survives:** the page is allocated as contiguous memory below 64 KB (§8.2) and persisted (`MmPersistContiguousMemory`, PTE bit 10), so a quick reboot
  takes it back at the same physical address (spec/stock/09; `kernel/src/memory/init.cpp`, the re-adoption loop). The kernel finds the pages again through an
  index page, also persisted, whose address is in the persisted section (`XK_PERSIST`), as `LaunchDataPage` is kept (`kernel/src/titles/title_loader.cpp`).
- **Index page:** a magic number, a checksum over the index, and one entry per extension: its descriptor `Name` and `Version` and its state page's address.
  At a launch the kernel checks the magic and the checksum; if either is wrong (a cold boot, or memory written over), it starts a new, empty index.
- **Which page an extension gets:** the one under its descriptor `Name`. A new name gets a new zeroed page; a page written by another `Version` of the
  extension is zeroed again, since the new build may lay it out differently (the index keeps the version with the name). Every loaded extension has its page:
  when there is no memory for it, the extension is skipped and the serial log says so, so `oxos_state` never returns null (user, 2026-11-14: magic numbers,
  "is new" flags and null checks are the kernel's business, not the extension author's). A page whose extension is not loaded
  at a launch (removed from the ini, `enabled = no`, its start failed, or `oxos_extensions.ini` deleted) is freed then: the loader runs while state pages are
  kept, also without the ini. Only without a loader cache for this kernel (§8.1) do they stay until the next cold boot.
- **Contents:** entirely the extension's; the kernel never reads them. The kernel zeroes the page for a new `Version`, so an extension needs no magic number
  or layout version of its own; it bumps `Version` when it changes what it keeps there.
- **Pointers:** the page keeps bytes, not objects. A pointer into the extension's image, a pool block, a handle, `KEVENT` or thread from a previous launch is
  not valid in the next one (the image may load at another address, and every kernel object is gone).
- **Cold boot:** every state page starts zeroed.
- *Later (not specified yet):* the state page as a cache of a file that the extension flushes to the disk, so state also survives a power-off.

## 7. Hooks and events

### 7.1 Hooks on kernel functions
**Purpose:** to watch and change what titles do. A hook replaces a kernel function **for the title**: the title's call goes to the extension's function, which
decides what happens. `oxos_hook(NtCreateFile, MyNtCreateFile)` in `ExtensionStart` makes one, by the function itself (no numbers); the hook has exactly the
kernel function's arguments, result and calling convention as `oxos_kernel.h` declares them, or it does not compile.

**`oxos_next(Name)` is where the hook passes a call on.** A hook that wants the kernel to do the work calls `oxos_next(Name)(...)` with the (possibly changed)
arguments and returns its (possibly changed) result. A hook that does not call it has answered the call itself.

| A hook can | How |
|---|---|
| watch | log the arguments, `return oxos_next(Name)(...)`, log the result |
| change the input | change the arguments, then call `oxos_next(Name)` |
| change the output | call `oxos_next(Name)`, then change the status, the buffer or the I/O status block |
| replace | not call `oxos_next(Name)`; return its own answer (and do the kernel's job: the I/O status block, the event, the APC) |
| refuse | return an error status without calling `oxos_next(Name)` |

**Chains.** Several extensions may hook one function. The title's call goes to the first in `oxos_extensions.ini` order; its `oxos_next(Name)` goes to the next
one that hooks it; the last one's goes to the kernel:

```
title -> [savewatch] NtCreateFile -> oxos_next -> [netlog] NtCreateFile -> oxos_next -> OXOS kernel NtCreateFile
```

- A hook's call on never comes back to itself or to an extension above it, so a hook cannot loop.
- With one extension, or a function only it hooks, `oxos_next(Name)` is exactly the kernel's function.
- An extension's own calls of a kernel function by its name (from `RunLoop`, events, the SDK's functions, or a hook calling another function) follow the same
  rule: they pass the hooks of the extensions below it, then reach the kernel.

**How the loader does it** (no dispatcher stays in the kernel):
- Each extension imports the kernel's functions from `oxoskrnl.exe` by ordinal (§8). `oxos_kernel.h` declares them as C functions, so a call goes through the
  extension's own import entry.
- `oxos_hook(Name, Hook)` passes `&Name`: the extension's import of the function, which during `Start` still holds the kernel's own address. The loader's
  `HookFunction(Context, Function, Hook)` finds the export at that address and records the hook. The extension never sees an ordinal.
- After every `Start` (§4.3 step 3), the loader links each chain: an extension's import entry for a hooked function is pointed at the next hook below it (or
  left at the kernel's function), and the title's thunk for it (`titles::ResolveKernelThunks`) at the first hook. So the extension's own call of the function,
  which is what `oxos_next(Name)` is, goes on down the chain.
- A hooked call costs one jump (the stub) and one call more than an unhooked one.

**Rules:**
- **Titles only:** only the title's kernel imports are redirected. The kernel's own calls inside itself (reading `oxos_settings.ini`, the I/O manager
  calling a driver) are never hooked.
- **When:** hooks are made in `Start`, before the title's thunks are resolved, and hold for that whole title. A hook made later is refused. Nothing needs to be
  unhooked: the next launch starts without hooks.
- **The kernel function's prototype and calling convention:** `stdcall` (`NTAPI`), or `fastcall` (`FASTCALL`) where `kernel/exports.txt` lists it, as
  `oxos_kernel.h` declares it; `oxos_hook` refuses any other type at compile time.
- **The kernel function's rules:** a hook runs on the title's thread, at the IRQL the title called at, and may run on several threads at once (shared data needs
  a lock or atomic operations, such as `InterlockedIncrement`). A hook on a function titles call at `DISPATCH_LEVEL` (`KeSetEvent`, `KeInsertQueueDpc`, ...)
  must not wait or call anything that does.
- **Not hookable** (`oxos_hook` returns FALSE; `HookFunction` returns `STATUS_NOT_SUPPORTED`): the 34 data exports (`KeTickCount`, `LaunchDataPage`, ...: an
  extension reads or writes them directly); `KeGetCurrentIrql`, `KfRaiseIrql`, `KfLowerIrql`, `KeRaiseIrqlToDpcLevel` (called at every IRQL, in titles'
  interrupt paths); `HalReturnToFirmware` (use the title-exiting event); OXOS's runtime exports for extensions, 367-399, and the log line, 438 (§9.1: titles
  never import them).
- **Kernel internals that are not exports** (`titles::LaunchTitle`, the exFAT driver, the scheduler) are not hookable; extensions reach them through events
  (§7.2) and the kernel facts (§5.2). *Later, if a use needs it:* hooks that also catch the kernel's own calls, as a separate API (patching the function's first
  instructions, with a generated trampoline).
- **The call tracer** (`TRACE_IMPORTS`, a debug build) wraps the title's thunk outside the first hook, so it records the title's calls as the title made them.

### 7.2 Events
Registered in `ExtensionStart` with `oxos_on_title_loading`, `oxos_on_title_loaded` or `oxos_on_title_exiting` (`Callback`, `UserData`); each callback gets the
event's data, typed, and the `UserData` it was registered with. Called in `oxos_extensions.ini` order.

| Event | When | The callback gets | It may |
|---|---|---|---|
| title loading (`OXOS_TITLE_LOADING`) | before the XBE is loaded: after the launch redirects (spec/oxos_internal/33) | the XBE's path, the launch data page (type, title ID of the launching title, its data), the launch kind (cold boot, launch data page, dashboard return) | read them; for a launch through the launch data page, start another XBE in its place (`oxos_title_redirect`, below) |
| title loaded (`OXOS_TITLE_LOADED`) | the XBE is loaded and its thunks resolved, before its entry point | the title ID, name (plain text: the kernel turns the certificate's UTF-16 into 41 bytes of ASCII, others as `?`; user, 2026-11-14), certificate, XBE header, base | read or patch the title's image (as `oxos_title_patches.xos` does, §10) |
| title exiting (`OXOS_TITLE_EXITING`) | the title calls `HalReturnToFirmware(2)` to start another XBE or the dashboard; the title is still in memory | the launch data page the title wrote | read it, or change the next launch |
| pad changed (event 4, `oxos_on_pad_changed`) | a pad's buttons changed (§7.3), on the run loop | the pad's state | act on a combination (spec/oxos_internal/48) |
| toast (event 5, `oxos_on_toast`) | one of the extension's own toasts showed, hid or was dropped (spec/oxos_internal/36 §5), on the run loop | the toast's id and what happened | act while its toast is up (spec/oxos_internal/36 §4) |

**Redirecting a launch (`oxos_title_redirect`, kernel 0.4.10):** in the title-loading event of a launch through the launch data page (a title or a dashboard
started the XBE), an extension may name another XBE to start in its place. The kernel does not load the asked-for XBE, and loads the target as a launch
redirect's (spec/oxos_internal/33 §3): its own folder as D:, the launch data page unchanged (its `LaunchPath` still names what was asked for), and the
title-loading event for the target too, which cannot be redirected again. If the target does not load, the asked-for XBE is loaded. The first extension (in
load order) that redirects wins. The disc the console starts without a launch data page (at power-on, or after a quick reboot without one) can be redirected too
(kernel 0.4.10b); the dashboard, a netbooted title and a launch redirect's target cannot (`Target` is null).
`OXOS_TITLE_LOADING` carries `Target` and `TargetSize` for it (kernels before 0.4.10 leave them out: `Size` is smaller, and `oxos_title_redirect` returns
FALSE). First user: Universal Trainers (spec/oxos_internal/37), which starts its menu in place of a game that has a trainer.

*Open:* events for the disk (mounted, formatted) and the network (link up). The controllers: §7.3.

### 7.3 Pads, title launches and resets (2026-11-23)
For in-game shortcuts and toast actions (user, 2026-11-23: extensions "listen and respond to usb events ... and launch titles if they want"). Built
2026-11-23 for spec/oxos_internal/48: exports 408, 406 and 407, `oxos_pad_state`, `oxos_title_launch` and `oxos_console_reset`, are the kernel's own
`hardware::usb::GetPadState`, `titles::SwitchTitle` and `hardware::chipset::ResetConsole` (cdecl, as 402-405; `kernel/exports.txt`'s `kernel_symbol`);
`oxos_on_pad_changed` is event 4 (`OXOS_EVENT_PAD_CHANGED`, §7.2).

**The pads' state** comes from the USB host controllers' done lists (spec 22 §9.2), for every title however it was built:
```cpp
typedef struct _OXOS_PAD_STATE {
    ULONG Port;       // 0-3: the pad, in the order the kernel first saw each pad's reports (the done lists do not say which port it is in)
    ULONG Buttons;    // OXOS_PAD_* bits: the digital buttons (as XInput's wButtons) and the analog buttons held past half way (A B X Y BLACK WHITE LT RT)
    UCHAR Analog[8];  // the analog buttons A B X Y BLACK WHITE LT RT, 0-255
    SHORT ThumbLX, ThumbLY, ThumbRX, ThumbRY;
} OXOS_PAD_STATE;

BOOLEAN oxos_on_pad_changed(void (*Callback)(const OXOS_PAD_STATE &State, void *UserData), void *UserData); // each change of a pad's Buttons
BOOLEAN oxos_pad_state(ULONG Port, OXOS_PAD_STATE &State);                                                   // the last report of that pad
NTSTATUS oxos_title_launch(const char *Path);  // stop the title and start Path (a \Device\ path, as the SDK's file functions); null: the dashboard
NTSTATUS oxos_console_reset(ULONG Kind);       // OXOS_RESET_COLD: power off and on through the SMC; OXOS_RESET_WARM: the console's reset
```
- **Where the callback runs:** the reports arrive at the controllers' interrupt level; the kernel only records the new state there and calls the extensions'
  callbacks on the run-loop thread (§4.3), at passive level, in `oxos_extensions.ini` order, once per change of `Buttons` (not per report). A pad's first
  report counts as a change. The run loop starts when an extension registers for the pads, even without an `ExtensionRunLoop`.
- **`oxos_title_launch`** does spec 22 §9.3's steps: suspends every thread of the title, writes the launch data page with `Path` (empty for the dashboard),
  and quick-reboots; the extensions' title-exiting event (§7.2) runs first. At passive level only (the run loop, an extension's thread); from a hook it
  returns `STATUS_INVALID_DEVICE_STATE`. The first launch or reset asked for wins; later ones return `STATUS_DEVICE_BUSY`. A path that does not exist:
  `STATUS_OBJECT_NAME_NOT_FOUND`; one of 360 characters or more (what the title loader reads of the launch path): `STATUS_INVALID_PARAMETER`.
- **`oxos_console_reset`**: the in-game reset's power cycle (spec 22 §6) or the SMC's reset (spec 22 §7); they do not return.

## 8. The `.xos` file and the loader
- **PE32, i386, a DLL** (`IMAGE_FILE_DLL`), with a base relocation table: the kernel places the image where it finds memory and applies the relocations.
  Sections are mapped as the headers say; all of them are writable and executable (the CPU has no NX).
- **Imports:** only from `oxoskrnl.exe`, by ordinal, the same table titles use, resolved against the kernel's own export directory as
  `titles::ResolveKernelThunks` does for titles, then linked into the chains (§7.1). An import from any other DLL, or by name, refuses the file.
- **Exports:** `oxos_extension` by name (§4.1). Other exports are ignored. *Open:* extensions calling each other.
- **No entry point is called:** the kernel uses the descriptor, not `DllMain` (built with `/NOENTRY`).
- **No CRT, no TLS, no C++ exceptions or RTTI, no static constructors** in the first version. The SDK builds with these off (§9); the loader refuses an image
  with a TLS directory. What C++ does need, the SDK gives (§8.3).
- **Memory:** the image is loaded into the code window (§8.2), not persisted (a quick reboot frees it). Its globals start from the file's
  values at each launch.

### 8.1 What extensions cost titles
Every loaded image, pool block, thread stack and state page is memory a title does not get. Without `oxos_extensions.ini`, or with no enabled section, titles
keep exactly the memory they had (the parity rule, spec/oxos_internal/18): the loader runs, finds nothing to load, and allocates nothing (the index page is only
created for the first extension). With extensions, titles lose their size, and a title that needs nearly all of its 64 MB can fail to start. The serial log
reports each extension's image size after its start; *open:* its pool, threads and state page too, and showing it in the File Manager.

What stays while the title runs, and what the loader gives back before it starts (2026-12-27):
| Memory | Kept | Given back |
|---|---|---|
| The image (code window, §8.2) | up to the end of the page its relocation table starts in | the pages after it: the table is the image's last section (the SDK's link order) and is not read again once applied; an image whose table is not last keeps every page |
| The hooks (§7.1) | a pool block of the registered hooks' size; none when no extension registered one | the table of `XK_EXTENSION_HOOKS_MAX` (256) entries the extensions fill while they start, one page |
| An extension's settings (§3.1) | a pool block of its settings' count, and their texts | the lists the loader parses them from |
| The loader's own lists (the list file's text, its parsed sections, the import slots) | nothing | all of it |
| One page table for the code window, the run loop's 16 KB stack, the state index page and one state page per extension (§6) | all | at a quick reboot |

Measured on a 64 MB console with a title at its menu (free pages, each extension alone against none; `oxos_igs` 1.1.3, `oxos_usb` 1.0.2, `oxos_gdb` 1.2.3):
`oxos_igs` 13 pages (its image 5), `oxos_usb` 20 (image 10, 2 for its USB buffers), `oxos_gdb` 59 (image 32, 11 more of its own, 8 for its network
buffers); the three together 78. About 8 of each figure are paid once however many extensions load: the stack (4), the pool blocks (1), the page table (1)
and the state index page with the first state page (2).

`oxos_trainers` alone (2026-12-30, 64 MB in xemu, test_memory's title: 16 213 pages without extensions):
| | No trainer on | A trainer on |
|---|---|---|
| Before | 16 203 | 16 202 |
| Run-once (§4.3a), the trainer in its state page (spec/oxos_internal/37 §3a) | 16 207 | 16 207 |

The 6 pages left are the run loop's stack (4), the state index page and its own state page. Next to another extension it costs its state page only: with
`oxos_igs` on, 16 200 pages, and 16 199 with `oxos_trainers` and a trainer on as well (16 195 before). The SDK's library is compiled with a section per function since
the same day, so an extension links only the SDK functions it calls: one page less for `oxos_usb` and `oxos_gdb`.

### 8.3 C++ in an extension (2026-12-03)
What the compiler calls by itself for C++ and for large functions, found by building a test file with the SDK's flags (user, 2026-12-03: needed, but in the SDK,
not as kernel exports, so titles pay nothing):
| The compiler's call | When | The SDK |
|---|---|---|
| `__chkstk` | a function whose locals pass 4 KB (a stack probe, page by page) | built with `-mno-stack-arg-probe`: no probe and no call; kernel stacks are always in memory, so nothing needs probing |
| `operator new`, `new[]`, `delete`, `delete[]` (sized and not) | `new` and `delete`, and any class with a virtual destructor (its deleting destructor), even never called | `src/oxos_cpp_support.cpp`: the kernel's pool (`ExAllocatePoolWithTag`, tag `OXnw`; `ExFreePool`); `new` gives null when the pool has no room, and the SDK builds C++ with `-fcheck-new`, so the compiler checks before constructing |
| `_purecall` | an abstract class's empty slot (its vtable, reached during construction or destruction) | the same file: bug check `0x50555245` ("PURE"), a programming error |

The library holds each in its own section, so an extension links only what its code needs, and a C extension nothing. An extension's pool blocks are its own:
what it does not free before its title ends stays allocated (§8.1). **Checked by** `make test_extensions`: extension_test makes an abstract class's object with
`new`, calls it, deletes it, and links a function with a 5 KB frame.

### 8.2 Where their memory lies: where the stock kernel keeps its own (2026-11-25)
What the kernel or an extension keeps while a title runs must never be where a title claims memory. Titles claim it in two ways: from the top (one 32 MB
Direct3D block that must end at page 0x3FDF) and, some, a fixed physical range low down (Halo 2: 0x61000-0x3144FFF, spec/stock/09 §8).
The stock kernel keeps nothing in either: its image ends below 0x61000, and its pool and stack pages are ordinary pages that a contiguous request moves away
(spec/stock/09 §8; OXOS's allocator does the same, `AllocateContiguousPages` and `RelocatePage`). So, in OXOS:

| What | Where | Why there |
|---|---|---|
| The extensions' images (§8) | the **code window** (`memory::AllocateCodePages`, 0xBFC00000-0xBFFFFFFF, one page table emptied at every boot): single pages, movable | code must run below the code segment's limit (0xBFFFFFFF, spec/stock/23 §6.4), so not system memory (0xD0000000); movable, as the stock kernel's pool |
| Code an extension reads from a file (a trainer, spec/oxos_internal/37) | the code window too: `oxos_code_allocate(Bytes)`, `oxos_code_free` (exports 418-419, 2026-12-30) | its code runs. `oxos_trainers` uses it for a trainer too large for its state page. Until then the trainer had a 64 KB buffer in `oxos_trainers.xos`'s image, taken from every title |
| Their state pages and the index page (§6), persisted | contiguous, **below 64 KB** (under the kernel, as the stock kernel puts the launch data page), else below 0x61000 | persisted pages cannot move; no title claims either range |
| The toasts' pictures (spec/oxos_internal/36 §6) | contiguous, **below 0x61000** (`OXOS_KEPT_MEMORY_HIGHEST`, 0x00060FFF: the stock kernel's image end): 8 pages reserved at each launch before the title loads, a larger picture from free pages there when it shows; none: no toast | the GPU reads them by physical address, so they cannot move |
| A dashboard's saved display (spec/stock/28 §9) | contiguous, the lowest free run from 0x61000 | as the stock kernel's, just after its image; titles that claim the range free it first |
| The LaunchDataPage (spec/stock/28 §3) | below the kernel, as on the stock kernel; when the state pages and the kernel's page tables fill that memory, below 0x61000. The kernel's own (the dashboard's launch, `oxos_title_launch`, the sound recovery's relaunch) are made there (free pages only); a title's own (XLaunchNewImage makes it anywhere: at the top of memory) is moved there first thing after the quick reboot that brings it, before the extensions load and the next title loads, and again (left where it is) before the title runs (2026-12-04) | left at the top, persisted, it splits the top 32 MB a title's Direct3D takes. Until 2026-12-04 the move came only just before the title ran, after the extensions' TITLE_LOADED: test_extensions caught the page at 0x3FDF now and then (2 runs in about 17). Proven with a kernel holding that window open 300 ms: 4 of 4 runs caught it, the page the test title's relaunch made, which the kernel reused for the dashboard; with the move after the quick reboot, 4 of 4 passed and so did 12 ordinary runs |

**Never a title's pages:** what the kernel takes contiguously before the title is loaded (the state pages, the toast reserve) may move the kernel's own pages
out of its way, as a stock contiguous request does; once the title's image is loaded (the saved display's move, a toast that shows) it takes free pages only
(`memory::AllocateKeptMemory`, `BeforeTitle`): the stock kernel moves no page of a running title, and a title can rely on that (a buffer it hands a device
by physical address).
| What an extension keeps of its own | `MmAllocateSystemMemory` (movable), or `OXOS_KEPT_MEMORY_HIGHEST` when the hardware reads it | `oxos_sdk.h` |

**The order pages are given out (2026-11-30):** the memory below 0x61000 is kept for what must lie there, contiguous memory the hardware reads while a title
runs (a toast's picture, the debugger's network buffers):
- the kernel's page tables, which cannot be moved, take the lowest free pages, out of the way of titles' claims;
- its other single pages (stacks, pool, file cache, system memory: pages a title's contiguous request moves) take a page above 0x61000 first
  (`RemovePageAboveKept`), as on the stock kernel, whose image fills the memory below;
- just before a title's image loads (`memory::QueueKeptPagesLast`, every launch) the free pages below 0x61000 move to the tails of their lists, and while
  the title runs a page freed there goes to the tail too: the title's pages come from above them.
The number of free pages is the same (test_memory). Serial builds log the free pages below 0x61000 at each image load (`mm: the title's image loads: N free
pages below 0x61000, the longest run M`).
- **Seen with:** the 1.6, the boot video then the XBL dashboard at 720p: its video-mode toast was dropped ("toasts: 1 dropped: no memory for its picture").
  At the dashboard's image load 1 page was free below 0x61000: the kernel's file cache (11 pages), system memory, a stack and the pool filled the rest
  around the kernel's image, the debugger's network buffers and the state pages. With the order above: 16 free, the longest run 10, and the toast shows.
- **Checked:** the 1.6 as above; test_memory (16 212 pages given to a title, as before), test, test_extensions, test_iso, test_controller,
  test_boot_video, test_fatx_layouts, test_upload.

**Why (2026-11-24 and 25):**
- *From the top (debug kit, 2026-11-24):* a retail title (XDK Direct3D) takes one 32 MB write-combined block (`MmAllocateContiguousMemoryEx(0x2000000, 0,
  0x7FFFFFF, 0x1000, 0x404)`) for its push buffer and resources. On a stock kernel it ends at the top of contiguous memory (page 0x3FDF), so it starts on a
  64 KB boundary (0x01FE0000). Its push buffer's wrap-around jump goes to the block's start rounded down to 64 KB: with the extensions' images at the top
  (0x3FD3-0x3FDB) the block started at 0x01FD2000, the jump went to 0x01FD0000, 8 KB below it, and the GPU fetched garbage (PFIFO DMA pusher errors); the
  title stopped at its own breakpoint 10 seconds in. Found by a bisect: the title ran until the kernel modules (spec 43, v0.4.13) changed the order of the
  pages taken before the title. Ruled out: the toasts, the video mode, 128 MB, the sound codec, the run loop, the hooks, the state pages' persistence.
- *A fixed range (1.6, 2026-11-25):* the first fix kept those pages contiguous below 16 MB. A title that claims 0x61000-0x3144FFF
  (`MmAllocateContiguousMemoryEx(0x30E4000, 0x61000, 0x3144FFF, 0, 4)`) then failed (the extension image at pages 0xFFD-0xFFF, the state and index pages at
  0xDA3-0xDA4, all present), went on without checking, and faulted clearing the range (0x1E at its first write, 0x82D47000). With the images in the code
  window and the persisted pages below 64 KB it runs.
- *Not a title's pages (1.6, 2026-11-25):* a build that took the toast picture below 0x61000 the way a title's contiguous request does moved the pages a
  running title had there (the title's own pages are handed out bottom-up, so they fill that memory first): the trainer menu stopped with 0x1E at a heap read
  2 s after its start, as its first toast showed. Free pages only after the title is loaded, and a reserve taken before: it runs, with its toasts.
- *Not system memory:* the images were first moved to `MmAllocateSystemMemory`; the console stopped with a #GP at the first call into an extension, since
  0xD0000000 is past the code segment's limit (xemu does not check segment limits, so the tests passed).

**Checked by:** `make test_extensions` (spec §9.3): no persisted page from 0x61 to 0x3FDF and every state page below 0x61000 at the last title; serial builds
log any page no request can move in that range just before a title is entered (`mm: unmovable page`, `memory::CountUnmovablePagesForTitle`).

**The loader is not resident: it is a kernel module** (decided 2026-11-13 as a loader of its own; one of the kernel modules since 2026-11-17,
spec/oxos_internal/43):
- **Built with the other modules.** The loader's sources (`kernel/modules/extension_loader.cpp`, `extension_parser.cpp`; `shared/ini_file/extensions_ini.cpp`;
  `oxos_extensions.ini`, PE loading, relocation, import binding, chains, the state-page index, `HookFunction`, `RegisterEvent`) are compiled like the kernel
  and linked into the kernel modules' image at 0xB0000000 against this kernel's addresses (`tools/link_kernel_modules.py`); the loader calls the kernel
  directly. Its function is `extensions::LoadListedExtensions`, in the modules' table.
- **In the kernel image and cached on the disk** as the modules are (spec 43 §2): appended in the boot-only pages; written to
  `C:\OXOS\cache\oxos_kernel.cache` at every cold boot. The kernel creates `C:\OXOS\cache` (the kernel's own caches) and `C:\OXOS\extensions` at every
  cold boot, before it writes the cache (`diagnostics::CreateOXOSFolders`, with `C:\OXOS` and `C:\OXOS\log`; user, 2026-11-14), so extensions copied there
  later load at the next launch without a cold boot first.
- **Run at every launch** (the cold boot's too): `extensions::LoadExtensions` (resident, `extension_runtime.cpp`) calls the loader through the modules' table
  when `oxos_extensions.ini` exists (or the last launch's state pages are kept), not in safe mode. The modules are mapped for the launch and freed before the
  title starts (spec 43 §3). No modules (no cache, or one from another kernel): no extensions at that launch (logged).
- **Not from the flash.** Reading the flash while the kernel runs coincided with RAM bits changing on the Modxo console (2026-10-28, `kernel/boot/bl.cpp`), and
  some modchips hide themselves after the boot; a copy kept in RAM instead would cost about as much as the resident loader. So the flash is not read after the
  boot, and the image is not compressed (nothing extra goes into the flash).
- **Netboot:** the image the 2BL downloads holds the modules like a flashed one; the cold boot writes the cache.
- **Resident in the kernel** stays what runs while the title runs (`extension_runtime.cpp`: the hooked imports, the three events, the end of a title, the run
  loop thread). To keep every page titles had, the cold boot's launch choice and the netboot title's installation moved to the boot-only pages when the loader
  left the kernel (spec/oxos_internal/18 §2). Checked: the memory test title starts with 15 960 free pages (xemu, 64 MB), as before kernel extensions.

## 9. The SDK: building an extension
Extension writers do not need nxdk. nxdk's runtime (its C library, `winapi`, heaps, threads, SDL) is made for a title: it allocates title memory, sets up
title-only state, and is torn down at the quick reboot. None of it is safe in the kernel. An extension needs much less, and what it needs is the kernel's.

- **One API for C and C++** (decided 2026-11-14): plain functions and macros, every header valid C17 and C++20. Nothing an extension writes depends on the
  context or the loader's tables; the SDK keeps those (§5).
- **Windows, macOS and Linux alike:** an extension needs only LLVM's `clang` and `lld-link` (18 or newer) and GNU make. The library comes prebuilt, and the
  build rules run no other command, so they work from `cmd.exe`, PowerShell, bash or zsh. No CMake (decided 2026-11-13).
- **The same bytes everywhere:** objects without time stamps and `/Brepro` links, so a source builds the same `.xos` on any system.
- **Its own repository later:** `sdk/` is self-contained (it never reads the kernel's sources; what it takes from them is generated into it and committed), so
  it can move to its own repository as it is; the kernel then takes `oxos_sdk.h` and `src/oxos_extension_context.h` from it (decided 2026-11-13: later).

**What a release ships: `oxos_sdk_vX.Y.Z.zip`** (MIT, §11), next to `oxos_vX.Y.Z.zip`; `make -C kernel release VERSION=X.Y.Z` makes it with `sdk/Makefile`:

```
oxos_sdk/
  include/oxos_sdk.h      what an extension includes, C and C++: its descriptor, the SDK's functions (§5.1), the title events' data
  include/oxos_kernel.h   the Xbox kernel: every function an extension can call or hook, with its types (§9.2)
  lib/oxos_sdk.lib        the one library: the SDK's functions and the kernel's import library
  oxos_extension.mk       the build rules (optional for a build of one's own)
  examples/example_run_loop, example_kernel_hook, example_title_event
  README.md, LICENSE
```

**The SDK's source, `sdk/` in this repository** (the kernel's SDK; its files keep the `oxos_` names):

| Part | Contents |
|---|---|
| `include/oxos_sdk.h` | what an extension includes, written for its author: what an extension is, the descriptor macro, the SDK's functions in groups (logging; settings, the launch and the state page; files; hooks; title events and their data), and at the end the descriptor structure the macro needs. The kernel includes it too (without `oxos_kernel.h`: `OXOS_SDK_IN_KERNEL`), so the descriptor and the events' data have one definition |
| `include/oxos_kernel.h` | **generated** (§9.2): the base NT types and every kernel function, with the types its prototype needs |
| `src/oxos_extension_context.h` | the context the kernel fills (`OXOS_CONTEXT`), the loader's functions (`OXOS_API`), the settings and kernel facts, the event numbers: shared by the kernel and the SDK's library, not shipped |
| `src/oxos_sdk.cpp` | the SDK's functions of §5.1 (C names), built into `lib/oxos_sdk.lib` |
| `src/oxoskrnl.def` | **generated**: every `oxoskrnl.exe` export by ordinal; the import library is made from it (`lld-link /lib /def:`) |
| `src/kernel_table_check.c` | **generated**: the address of every function of `oxos_kernel.h`; the SDK's build links it against the import library, so a prototype that does not match its export fails there |
| `src/oxos_c_library.cpp` | **generated**: the kernel's `runtime/c_library_extensions.cpp`, the C functions the kernel does not have itself (§9.1), built into `lib/oxos_sdk.lib` one section per function, so an extension links only those it calls |
| `oxos_extension.mk` | the build rules extensions include (below); they take the library from the package's `lib/`, so extensions are built only with the SDK as it ships, never from its source |
| `Makefile`, `make_sdk_package.py` | build the SDK as it ships into `build/sdk/oxos_sdk/` (the library, the headers, the rest copied), check the kernel table, then build each example from that package, as a user builds it, into `build/sdk/examples/NAME/`, and with `VERSION` the zip; for the SDK's maintainers (a POSIX shell and Python) |
| `oxos_extensions.ini` | a sample of the list that turns extensions on and sets their load order (§3.1), listing the examples: copied to the package's root, for `C:\OXOS\` |
| `examples/example_run_loop`, `example_kernel_hook`, `example_title_event` | the examples to start from, each named for what it shows, in C++ (like all of OXOS; C extensions are supported, not shown), each with its Makefile, its own settings file (`NAME.ini`: settings at the top, data in `[sections]`, §3.1) and a README |

Nothing built is committed: the library exists only in `build/sdk/` and the release zip.

### 9.1 What the kernel provides
Extensions call the kernel for everything a freestanding program needs, as Linux modules and Windows drivers do; the SDK carries only the C functions the
kernel does not use itself (below). The Xbox kernel never exported these (titles link their own C library) and its table ends at 366, so OXOS exports them at
ordinals of its own. Titles never import 367-399 and the log line (438); those cannot be hooked (§7.1).

**The layout (2026-12-03, user):** each group has its own range and room to grow, without gaps that cost memory (the export table is one 4-byte entry per
ordinal up to the highest, used or not, and resident: titles read it):

| Ordinals | Group | Grows |
|---|---|---|
| 1-366 | the Xbox kernel's | — |
| 367-382 | the C library | up, into 383-389 |
| 383-389 | spare | — |
| 390-399 | the compiler's 64-bit helpers | down, into 389-383 |
| 400-420 | OXOS's own functions: the disk tools (400-401), files, titles and reset, pads, toasts, debugging, crash dumps (414-415), the title's pause (416), the disk check (417), memory for code (418-419), the upscale switch (420) | up, into 421-437 |
| 421-437 | spare | — |
| 438-442 | OXOS's extension functions: the log line, the extension's state and status line, the extension list | up |
| 443-444 | spare | — |
| 445 | OXOS's version text, for titles (data) | — |
| 446- | OXOS's next functions | at the end, costing only what they use |

400, 401, 440 and 441 keep the ordinals they had before 1.1: XODK Dash calls them by ordinal (`sdk/tools/xodk_dash/console_status.hpp`, `extensions.cpp` in
XODK). The others moved in 1.1 (§4.2); before it the C library and the helpers sat at 402-428, interleaved with OXOS's functions. An export titles look up by
ordinal gets an ordinal no earlier release used (v0.6.0-v0.6.4 used 400-444): on an older kernel it is simply missing, never another function (445, 2026-12-04).

| Ordinals | Exports | Why |
|---|---|---|
| 367-371 | `memcpy`, `memset`, `memmove`, `memcmp`, `memchr` (`cdecl`) | the compiler calls the first four for copies and zeroing, even with `-fno-builtin` |
| 372-382 | `strlen`, `strnlen`, `strcmp`, `strncmp`, `strcasecmp`, `strncasecmp`, `strlcpy`, `toupper`, `isdigit`, `snprintf`, `vsnprintf` (`cdecl`) | the C library OXOS's own code uses (`kernel/src/runtime/c_library.h`, user, 2026-11-14: "a small C runtime in the kernel, used by the kernel and by extensions alike", not the Xbox kernel's `Rtl*` functions, which are for titles). The C functions the kernel does not use itself (`strchr`, `strrchr`, `strstr`, `strlcat`, `strtol`, `strtoul`, `atoi`, `tolower`, `isspace`, `isalpha`, `isalnum`) are in `runtime/c_library_extensions.cpp`, which the SDK's library carries (`src/oxos_c_library.cpp`, generated) instead of the kernel, so the resident kernel keeps stock's size; `oxos_kernel.h` declares both groups alike. One moves into the kernel only when the kernel itself needs it (user, 2026-12-03: `tolower` not until then) |
| 390-399 | `_allmul`, `_alldiv`, `_aulldiv`, `_allrem`, `_aullrem`, `_alldvrm`, `_aulldvrm`, `_allshl`, `_allshr`, `_aullshr` (`compiler`) | not C library: the compiler's 64-bit multiply, divide, remainder and shift helpers for the `i386-pc-win32` target (a 32-bit CPU has no such instructions), each with its own register convention (`kernel/src/arch/int64.S`) |
| 400-401 | `oxos_disk_format`, `oxos_disk_delete_partitions` (`stdcall`) | `storage::FormatHardDisk` and `storage::DeleteHardDiskPartitions`, for the dashboard's tools (spec/oxos_internal/30 §1); `oxos_kernel.h` does not declare them for extensions |
| 402-405 | `oxos_file_open`, `oxos_file_create`, `oxos_file_delete` and the SDK's renames' `oxos_handle_rename` (`cdecl`) | the kernel's own `io::OpenFile`, `io::CreateFile`, `io::DeleteFile` and `io::RenameFile`, exported as they are (user, 2026-11-14: the kernel's code unchanged). The SDK's other file and folder functions (§5.1) are built on them |
| 406-413 | `oxos_title_launch`, `oxos_console_reset` (§7.3), `oxos_pad_state`, `oxos_pad_report` (§7.3, spec/oxos_internal/50 §4.2), `oxos_toast_enqueue`, `oxos_toast_enqueue_wait` (spec/oxos_internal/36), `oxos_debug_port` (spec/oxos_internal/51), `oxos_trap_handler` (spec/oxos_internal/50 §4.1) (`cdecl`) | the kernel's own functions, as above |
| 414-415 | `oxos_bug_check_status`, `oxos_file_sectors` (`cdecl`) | for crash dumps: the bug-check screen's last two lines (`user_interface::ShowBugCheckStatus`), an open file's sectors on the disk (`filesystems::GetFileSectors`) |
| 416 | `oxos_title_pause(Pause)` (`cdecl`, API 1.3.0, 2026-12-07) | `titles::PauseTitle`: the running title's threads suspended (as a launch suspends them, spec 22 §9.3; it returns after 50 ms) or resumed, not the caller's; for `oxos_igs`'s screenshot (spec 48 §3.5). Passive level only. Kernels after 0.6.8: the display lock held from the pause to the resume, so a mode change and the screenshot wait for each other |
| 417 | `oxos_disk_check(Volume, Options, Report)` (`cdecl`, API 1.4.0, 2026-12-11) | `storage::CheckHardDiskVolume`: the disk check module's check of one hard disk volume, mapped for the call. Passive level only. A later spec has the check itself and the report; apps call it by this ordinal. |
| 418-419 | `oxos_code_allocate(Bytes)`, `oxos_code_free(Code, Bytes)` (`cdecl`, API 1.4.2, 2026-12-30) | `memory::AllocateCodePages` and `memory::FreeCodePages`: pages in the code window (§8.2) for code an extension reads from a file, as `oxos_trainers` does a trainer; not freed, they go at the title's quick reboot |
| 420 | `oxos_video_switch_upscale()` (`cdecl`, API 1.4.2, 2027-01-01) | `hardware::video::SwitchUpscale`: the title shown the next way, for `oxos_igs` (spec/oxos_internal/62 §4). Passive level only |
| 438 | `oxos_extension_log(Context, Text)` (`stdcall`) | `extensions::WriteExtensionLog`: one line of `oxos_log`, `[SECTION] Text`, to where `Context->LogTarget` says: the debug log (`diagnostics::LogLine`) and/or `C:\OXOS\log\extensions.log` (spec/oxos_internal/35); extensions name no file, so they cannot write outside it. The SDK's own: `oxos_kernel.h` leaves it out |
| 439-441 | `oxos_extension_set_state`, `oxos_extension_count`, `oxos_extension_info` (`cdecl`) | the extension list (§4.5) |
| 442 | `oxos_extension_set_status(Context, Text)` (`cdecl`, API 1.2) | `extensions::SetExtensionStatus`: the calling extension's status line in its list entry (§4.5) |
| 445 | `oxos_version_text` (data, 2026-12-04) | `extensions::KernelVersionText`: OXOS's version as text, `0.6.5`, `0.6.5+s` from a serial build, `0.6.5+kfd` / `0.6.5+kfds` from the disk (spec 54 §7), `DEV` from a local one; for titles (by ordinal: the export's address is the text). Extensions get the same text from `oxos_kernel_version()` |

`kernel/exports.txt` names each OXOS function by its C++ name (`xk::io::OpenFile`) in its `kernel_symbol` column; `tools/gen_def.py` finds the one symbol the
kernel's objects define for it (none, or an overload, stops the build). The kernel exports by ordinal only (no names), so every export costs the resident kernel
4 bytes in its table, whatever its name; the C library and helpers cost nothing more (the kernel has them anyway), and `memcmp`.

### 9.2 The kernel function table (`oxos_kernel.h`)
`tools/gen_oxos_sdk.py` generates `sdk/include/oxos_kernel.h`, `sdk/src/oxoskrnl.def` and `sdk/src/kernel_table_check.c` from the kernel's own sources, so the
SDK and the kernel cannot disagree; `make -C kernel test_extensions` regenerates them, and they are committed with the change that changes them.

- **Prototypes:** each exported function as the kernel declares it (its `XBAPI` declarations and definitions in `kernel/src`; for the few written in assembly,
  the prototype in the comment above them), with the calling convention of `kernel/exports.txt`. All 330 function exports below 400 and OXOS's own 400-401.
- **Types:** the base NT types and the structures a file call takes (`OBJECT_ATTRIBUTES`, `IO_STATUS_BLOCK`, `UNICODE_STRING`, ...) are written out; the
  kernel's callback types (`PKDEFERRED_ROUTINE`, ...) are copied from its headers; kinds and counts passed by value (`EVENT_TYPE`, `KPRIORITY`, ...) are 32-bit
  integers; every other kernel object (`KTHREAD`, `IRP`, `DEVICE_OBJECT`, ...) is an opaque structure the functions take pointers to.
- **No ordinals:** the header names functions only; `oxos_hook` finds a function by its address (§7.1).
- **Checked:** `kernel_table_check.c` takes every function's address; the SDK's build links it against the import library, so a prototype whose arguments do not
  add up to its export's size (`_Name@N`) fails the build.

**Build:** GNU make with the SDK's rules; `clang` and `lld-link` from the `PATH`, or from the folder `LLVM=` names:

```make
# examples/example_run_loop/Makefile
NAME := example_run_loop
SOURCES := example_run_loop.cpp
include ../../oxos_extension.mk
# oxos_extension.mk: clang --target=i386-pc-win32 -march=pentium -mno-sse -mno-mmx -mno-80387 -ffreestanding
#                    -nostdinc -fno-builtin -O2 -std=c17 (.c) or -std=c++20 -fno-exceptions -fno-rtti (.cpp) ...
#                    (no floating point or SIMD: the kernel does not save those registers for extensions);
#                    lld-link /DLL /DRIVER /NOENTRY /NODEFAULTLIB /OUT:example_run_loop.xos ... oxos_sdk.lib
```

The output folder (`OXOS_OUT`, default the current one) must exist; the rules create no folders, so they need no shell commands. Sources are in the Makefile's
folder; their objects go to the output folder, named after the extension.

**Install:** copy `example_run_loop.xos` to `C:\OXOS\extensions\` (File Manager or FTP) and add it to `C:\OXOS\oxos_extensions.ini`:

```ini
[example_run_loop]
extension = example_run_loop.xos
interval = 10
```

It runs from the next launch.

### 9.3 Test extensions
`tests/extensions/`, built with the SDK as it ships; `make -C kernel test_extensions` (`tests/boot_test.py --extensions`) puts them, the SDK's three examples
and an `oxos_extensions.ini` on the test disk and runs `test_relaunch`'s title through a cold boot and two quick reboots. The extensions record what the kernel
did in their state pages; the test reads those back through `extensions::LoadedExtensions` (the offsets are checked at compile time in
`src/extensions/extension_state.h`), and the log lines in `C:\OXOS\log\extensions.log` from the disk.

**`extension_test.xos`:**

| It does | It proves |
|---|---|
| `ExtensionStart`: at the first launch (an all-zero state page) writes its magic, which the test finds it by; counts its starts and keeps `oxos_launch_number()` | the state page survives quick reboots: 3 starts, launch 3, never a mismatch |
| hooks `NtOpenFile` and counts the title's calls, passing each on with `oxos_next` | the title's calls go through the hook, and the title still works |
| registers the three events, each with its own counter as `UserData`, and counts them | a loading and a loaded title per launch, an exit per quick reboot |
| `ExtensionRunLoop`: one `NtOpenFile` of its own at its first call, then counts its calls, and any after `ExtensionTerminate` | `RunLoop` is called while the title runs and never after `Terminate`; its own call passes only the extensions below it |
| `ExtensionTerminate` counts | `Terminate` at each quick reboot |
| `oxos_setting("Answer")` is `42`; `oxos_file_read` finds its own `.xos` too large for 2 bytes; at the first launch a folder in `C:\OXOS` with a file and a folder in it, created, written, read, listed, renamed and deleted | settings, the SDK's file and folder functions, the kernel imports |
| `oxos_setting("own")` is `file` and `oxos_setting("both")` comes from its own `extension_test.ini`, not its `oxos_extensions.ini` section; at the first launch `oxos_ini_section` reads `[Halo 2 cheats]` (keys with spaces) past 300 sections of padding in a 28 KB `extension_test.ini`, finds no `[not there]`, and data keys are no settings | settings from the extension's own ini win over its section; data read on demand, one section at a time |

**Companions:**
- `chain.xos`, listed after `extension_test`: hooks the same `NtOpenFile` and counts: the title's calls (through extension_test's hook, then this one) and
  extension_test's own from `RunLoop` (this one only). Both register a trap handler (export 413, spec/oxos_internal/50 §4.1) for a page of their own taken away:
  each gets its own page's faults, and chain's still does once extension_test has removed its own.
- `plain_c.xos`, written in C: counts its starts and loaded titles and reads its setting, so the SDK's header, macros and functions work without C++; checks a
  struct copy, `memset`, `memcmp` and signed and unsigned 64-bit division and remainder at each start, which the compiler turns into calls to the kernel's
  exports 367-370 and 390-399 (§9.1).
- The SDK's three examples, built from the package, so they keep building and working: `example_run_loop` (with `interval = 1`: "1 s into this title.",
  and how long each title ran at its end), `example_kernel_hook` (its start line at every launch, in `extensions.log` and on the serial port: `oxos_log`'s
  default; its `NtOpenFile` count and end line at each title's end), `example_title_event` (its state page counts the launches; each title's name, and the one
  before it; with `led_title` naming the test title in another case, its "the LED is orange" line).
- `run_once.xos`, listed before `slow_loop`: a run-once extension (§4.3a). It tries a hook, a pad event and a title-exiting event, which must all be refused, and
  counts its title-loading and title-loaded events in its state page. At the last launch its image and `oxos_trainers`' are freed, and no other's.
- `run_once_loop.xos`: a run-once extension with a `RunLoop`: refused.
- `slow_loop.xos`, listed last: its first `RunLoop` call after the cold boot takes 600 ms. `C:\OXOS\log\extensions.log` must then hold exactly one line,
  `extension slow_loop delayed extension loop by N ms` with 500 < N < 2000, and the loop must go on calling `RunLoop` in the later launches. The cold boot's
  test title may end before the 600 ms are up, so the line comes either from the call's return or from the end of the title (both paths of §4.3).
- `failload.xos`, listed before `chain`, which takes its index: hooks `NtOpenFile` and registers a trap handler, then returns FALSE from its start: unloaded,
  both dropped (a title call or a page fault through them would run freed memory), its state page freed.
- `badversion.xos`: built for the next major API version: refused.
- `oldversion.xos`: built for API 1.0, before the export ordinals moved (§4.2): refused.
- `disabled.xos` (`enabled = no`), `notenabled.xos` (a copy of `chain.xos`, no `enabled =` line) and `unlisted.xos` (in the folder, not in the list): none loads.

*Not yet automated:* safe mode (B at the splash), an extension that crashes (the error screen naming it, §3.4), and state pages freed when `oxos_extensions.ini`
is deleted between launches (§6). Without `oxos_extensions.ini` nothing loads: `make test_memory` checks that titles keep 15 960 free pages.

## 10. OXOS features as extensions
Decided 2026-11-13. What runs only for some users, or only on development consoles, leaves the kernel and becomes an extension; what must always work stays in
the kernel.

**Stays in the kernel:** launch redirects (spec/oxos_internal/33: guaranteed to work with only `oxos_settings.ini`, also in safe mode), as a kernel module
since 2026-11-17 (spec/oxos_internal/43), with the ini reader; the trainer hook instruction (spec/oxos_internal/23: dashboards search the kernel
image for it); the in-game reset; the title compatibility answers (spec/oxos_internal/25 §1-2: games need them to run at all); virtual discs; the error screens;
the File Manager (the way out of a broken extension).
**Changed 2026-11-23 (user):** the in-game reset leaves the kernel. Its shortcuts become an extension, in-game shortcuts (`oxos_igs.xos`, its own spec), on
§7.3's pads; the kernel keeps the pads' state and one last-resort combination of its own, so a broken extension list still has a way out.

**Names (decided 2026-11-13; the ini's place 2026-11-15):** every extension OXOS provides is `C:\OXOS\extensions\oxos_NAME.xos`, its section in
`oxos_extensions.ini` is `[oxos_NAME]`, and its settings and data file is `C:\OXOS\extensions\oxos_NAME.ini`, next to it (§3.1). Extensions from others use any
other name; the `oxos_` prefix is OXOS's. Kernel features keep their files (`oxos_settings.ini`, `oxos_title_patches.ini`).

| Feature | Today | As an extension | Needs from §5/§7 |
|---|---|---|---|
| **Title patches** (`oxos_title_patches.ini`, spec/oxos_internal/25 §3) | ~~an extension~~: **a kernel module** since 2026-11-17 (`kernel/modules/title_patcher.cpp`, spec/oxos_internal/43): out of the resident kernel without an extension's costs (always on, no listing); writing the records into sections stays resident | — | — |
| **Netbooted title** (`title_netboot.cpp`, spec/oxos_internal/09 §7) | boot-only code since the loader left the kernel (2026-11-13): no resident cost, nothing to move | — | — |
| **Call tracer** (`title_tracer.cpp`, `trace.S`, spec/oxos_internal/01) | a separate kernel build, `TRACE_IMPORTS=1/2` | `oxos_tracer.xos`, listed first in `oxos_extensions.ini` so it sees the title's calls first; release kernels can be traced | `oxos_hook` with its own assembly stubs for every hookable ordinal (the stubs keep the registers and jump to `Next`); its ring outside the memory manager at a fixed physical address with 128 MB, as `TRACE_IMPORTS=2` does |

- **Netboot packages carry extensions:** a development console should not need a prepared disk. `netboot.py` adds `.xos` files to the title package
  (`--extension FILE`, and `oxos_nettitle.xos` by itself with `--title`); the loader loads the package's extensions first, in the order given, in addition to
  `oxos_extensions.ini` and also without it. Only a netbooted kernel does this.
- **Consequences, accepted:** the kernel's tracer builds (`TRACE_IMPORTS`) are retired once `oxos_tracer.xos` records the same.
- **Memory:** title patches, launch redirects, the dashboard order and the kernel settings left the resident kernel as kernel modules instead (2026-11-17,
  spec/oxos_internal/43: about 4 KB), without needing an extension.

### 10.1 Proposed extensions (not decided)
- **GDB remote debugging:** **implemented 2026-11-27** as `oxos_gdb.xos` (`kernel/extensions/oxos_gdb/`, its own spec): the kernel's debug port
  (the exception callbacks this proposal asked for: every trap first, the unhandled exception, the bug check, the clock's break-in poll, the title's start,
  the debug text; `oxos_sdk.h` §9), the serial port first, and a debug transport another extension registers (the network, later).
- **Screenshots (`screenshot.xos`)**: a controller combination saves the screen the console shows as a file on the disk.
  - Needs: the pads' changes (§7.3, `oxos_on_pad_changed`), for every title.
  - The event only sets a flag; the next `RunLoop` reads the front buffer (its address, pitch and format from the GPU's display registers) and writes a BMP or
    PNG to `E:\Screenshots\` a part per call, so the loop is never held up, while the title goes on.
- Others: a network log of a title's file and network calls, cheats (memory search and writes, on top of the trainers), save-game redirection or backup, a
  background FTP server for titles that do not use the network.

## 11. Decisions
- **Licence (2026-11-13).** The kernel stays GPL-2.0. The SDK (header, `oxos_sdk.lib`, build files, examples) is open source under the **MIT** licence
  (`sdk/LICENSE`), so an extension built with it may use any licence: open source is preferred, closed source is allowed. (A GPL SDK would make every extension
  that links `oxos_sdk.lib` GPL too, which is why the SDK is not GPL.) The SDK is written for it, not copied from GPL kernel sources.
- **The descriptor has no author, description or licence (2026-11-13):** nothing uses them. It names the extension (its state page) and its version (the log),
  and points at its functions (§4.1).
- **Trust (2026-11-13):** every enabled extension in `oxos_extensions.ini` is loaded and run, with no signing and no confirmation, as XBEs are today. The ways
  out are the File Manager (X) and safe mode (B).
- **`oxos_extensions.ini` is required (2026-11-13):** without it nothing loads; it gives the order (and so the chains), switches and settings (§3.1).
- **Hooks are for titles' calls (2026-11-13):** an extension hooks kernel functions by name, and passes a call on to OXOS (§7.1).
- **The loader is linked on its own and run from a cache file on the disk (2026-11-13)**, not from the flash (§8.1).
- **The SDK (2026-11-13):** `sdk/` (named `oxos_sdk/` until 2026-11-14); plain C as the base with C++ on top, so extensions may be written in C; the SDK's own
  code and its example are C++, and `tests/extensions/plain_c.c` is the only C source (2026-11-14). It ships as one header and one prebuilt library
  (`oxos_sdk.h`, `oxos_sdk.lib`) in `oxos_sdk_vX.Y.Z.zip` with each release; GNU make only, on Windows, macOS and Linux; no nxdk; its own repository later (§9).
  The kernel exports `memcpy` and its kin and the compiler's 64-bit helpers, as Windows and Linux kernels do (§9.1). Names: `OXOS_` for types and macros,
  `oxos_` for functions and files, never `Oxos` (docs/cpp_style.md §2).
- **A failed start frees its state page (2026-11-13)** (§3.4).
- **One run loop instead of a thread per extension (2026-11-14):** `Main` on its own thread trusted every extension to watch a stop event; one that did not
  could still be running when its image was freed. Now the kernel's one loop thread calls each `RunLoop` in `oxos_extensions.ini` order, 1 ms apart, and owns
  the timing and the stop; extensions do not choose an interval. A call over 500 ms is logged in `C:\OXOS\log\extensions.log` (§4.3). `StopEvent` and
  `oxos_wait_for_stop` are gone (extensions were not yet in a release, so the API version stayed 1.0).
- **A simpler SDK (2026-11-14, user):** one API for C and C++, without the planned C++ class: an extension writes `ExtensionStart` (TRUE or FALSE),
  `ExtensionRunLoop` and `ExtensionTerminate`, with no arguments, names them in `OXOS_DEFINE_EXTENSION` near the top of its file, and calls the SDK's functions
  without a context (the kernel puts it in the SDK's `oxos_context` through the descriptor). Hooks with `oxos_hook(Name, Hook)` and `oxos_next(Name)`,
  type-checked against the kernel's prototype and found by the function itself, with no ordinals in the SDK; events with typed callbacks and user data. The
  SDK's functions live in `lib/oxos_sdk.lib` (they were inline in the header for a day), and every kernel function is in the generated `oxos_kernel.h`, checked
  at link time (§9.2). Two shipped headers only, `oxos_sdk.h` and `oxos_kernel.h`: the context's layout stays in the SDK's source. Small examples named for
  what they show (example_run_loop, example_kernel_hook, example_title_event) instead of one that did everything; example_start was dropped (user,
  2026-11-14): every example has an `ExtensionStart`. The title-loaded event gives the title's name as plain text, and `oxos_setting_number` reads a number, so
  extensions do neither conversion themselves.

**Open:** a crashed extension's persisted "off" mark (§3.4), `Terminate` on a reset (§4.3), the kernel facts list (§5.2), more events (§7.2), extensions calling
each other (§8), the proposals of §10.1.
