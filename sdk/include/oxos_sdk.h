// SPDX-License-Identifier: MIT
// OXOS kernel extension SDK: the header an extension includes, in C or C++ (spec/oxos_internal/34). Examples: examples/example_run_loop, example_kernel_hook,
// example_title_event.
//
// An extension is a small DLL (a .xos file in C:\OXOS\extensions\) that the OXOS kernel loads before every title, as C:\OXOS\oxos_extensions.ini lists it.
// It has up to three functions of its own:
//
//   ExtensionStart      before each title: read settings, hook kernel functions, ask for title events. Return TRUE to stay, FALSE to be unloaded.
//                       It must return quickly: the title waits for it.
//   ExtensionRunLoop    optional: called again and again while the title runs, about every millisecond, on one kernel thread that every extension
//                       shares. Do a little work and return.
//   ExtensionTerminate  optional: the title is starting another title or the dashboard. Close files here.
//
// The kernel loads every extension afresh at each launch: global variables start from their initial values every time, and only the state page
// (oxos_state) keeps its contents from one launch to the next.
#pragma once
#ifndef OXOS_SDK_IN_KERNEL
#include <oxos_kernel.h> // the Xbox kernel: every function an extension can call or hook, with its types
#endif

#ifdef __cplusplus
extern "C" {
#endif

// --- 1. Naming the extension and its functions, after declaring them:
//
//   static BOOLEAN ExtensionStart(void);
//   OXOS_DEFINE_EXTENSION(.Name = "my_extension", .Version = "1.0.0", .Start = ExtensionStart);
//
// The fields, in this order: Name (the extension's own name, which picks its state page: keep it across versions), Version (for the log), the optional
// Flags, Start, and the optional RunLoop and Terminate.
//
// .Flags = OXOS_RUN_ONCE: an extension that only prepares the title. The kernel frees its image after the title-loaded event, before the title's first
// instruction, so the title gets that memory; its state page and what it allocated stay. It has Start and the title-loading and title-loaded events, and
// nothing that would call it later: no RunLoop or Terminate (the kernel refuses it), and oxos_hook and the other oxos_on_ functions return FALSE. No thread,
// timer or pointer of its own may lead into its image afterwards. A kernel from before the flag keeps it loaded.
#define OXOS_RUN_ONCE 1UL

#define OXOS_DEFINE_EXTENSION(...) OXOS_DESCRIPTOR(__VA_ARGS__)

// --- 2. Logging

// One line, as printf formats it, after "[name] " (the extension's section in oxos_extensions.ini). It goes to C:\OXOS\log\extensions.log and to the debug
// serial port, which only debug kernels have, and only when the extension's section of oxos_extensions.ini says "logging_enabled = yes" (the user's choice,
// which the extension need not read). Without it, or with no: no line anywhere, whatever oxos_set_log_target asks.
void oxos_log(const char *Format, ...);

#define OXOS_LOG_SERIAL 1
#define OXOS_LOG_FILE 2
void oxos_set_log_target(ULONG Target); // OXOS_LOG_FILE, OXOS_LOG_SERIAL, or both (the default); at any time

// Memory kept while a title runs (spec/oxos_internal/34 §8.2): take it with MmAllocateSystemMemory(Bytes, PAGE_READWRITE) (MmFreeSystemMemory frees it):
// its pages are ones a title's contiguous request may move away, as the stock kernel's own pool pages, so they are never in a title's way. The kernel keeps
// the extensions' images in such pages too. Contiguous memory stays where a title would claim it: at the top of memory, a title's Direct3D block moved off
// its 64 KB boundary drew garbage and stopped; in the middle, a title that claims a fixed range (from 0x61000) found it taken and crashed. Only memory the
// hardware reads by its physical address needs contiguous pages: take them below this address, MmAllocateContiguousMemoryEx(Bytes, 0,
// OXOS_KEPT_MEMORY_HIGHEST, 0, PAGE_READWRITE), where the stock kernel's own image lies (no title claims it); there are only a few dozen pages, shared with
// the kernel's.
#define OXOS_KEPT_MEMORY_HIGHEST 0x00060FFF
#if !defined(PAGE_READWRITE) && !defined(OXOS_SDK_IN_KERNEL)
#define PAGE_READWRITE 0x04 // MmAllocateContiguousMemoryEx's Protect: read and write, cached (the kernel has its own)
#endif

// --- 3. Settings, the launch, the state page
//
// An extension's own file is C:\OXOS\extensions\NAME.ini, next to NAME.xos (the same name). It holds two kinds of things:
//
//   ; SETTINGS: the keys at the top, before the first [section]. Read into memory when the extension loads;
//   ; oxos_setting() returns them at any time, also in hooks. At most 32, values up to 255 characters.
//   buttons = back black
//   format = png
//
//   ; DATA: the [sections] after the settings. Never loaded with the extension: oxos_ini_section() reads one
//   ; section from the disk each time it is called (section 4a). No limit on sections or keys; keys may have spaces.
//   [4D530064]
//   Infinite Ammo = yes
//
// Settings still in the extension's section of oxos_extensions.ini (the older place) are used for the keys NAME.ini does not set.

// The value of the setting Key (any case), or null. The kernel owns the text; the extension never frees it.
const char *oxos_setting(const char *Key);

// The value of the setting Key as a whole number ("interval = 10" gives 10), or Default when it is missing or does not start with a digit.
ULONG oxos_setting_number(const char *Key, ULONG Default);

ULONG oxos_launch_number(void);        // launches since the cold boot: 1 = the cold boot's title
const char *oxos_kernel_version(void); // e.g. "0.6.5" ("0.6.5+s" serial build, "0.6.5+kfd" from disk, "DEV" local); titles: export 445
const char *oxos_title_path(void);     // the running title's XBE (\Device\...), from the title-loaded event on; null before

// The state page: 4 KB that keep their contents from one launch to the next, until the next cold boot. All zero at the first launch, and again when the
// extension's Version changes (a new build may keep other data in it). Never null.
void *oxos_state(void);

// --- 4. Files and folders, by path: a \Device\... path (C:\ is \Device\Harddisk0\Partition2\), any case. Everything here is synchronous, and opens inside
// the kernel: no extension's hook sees these calls (hooks see what titles call).

#ifndef OXOS_SDK_IN_KERNEL // the kernel has its own (io::OpenFile, ...)

// A whole file at once. oxos_file_read reads it into Buffer, its length into *Size; a file larger than BufferSize is not read (STATUS_BUFFER_TOO_SMALL, *Size
// says how large it is).
NTSTATUS oxos_file_read(const char *Path, void *Buffer, ULONG BufferSize, ULONG *Size);
NTSTATUS oxos_file_write(const char *Path, const void *Data, ULONG Size); // creates the file, or replaces it

// Open handles: read and write them with NtReadFile and NtWriteFile, close them with NtClose.
NTSTATUS oxos_file_open(const char *Path, ACCESS_MASK Access, ULONG Share, ULONG Options, HANDLE *File); // Options: FILE_NON_DIRECTORY_FILE, ...
// Creates or opens, as Disposition says (FILE_CREATE, FILE_OPEN_IF, FILE_OVERWRITE_IF, ...); Size, when not 0, is the space a new file starts with.
NTSTATUS oxos_file_create(const char *Path, ACCESS_MASK Access, ULONG Share, ULONG Disposition, ULONG Options, HANDLE *File, ULONGLONG Size);
NTSTATUS oxos_file_delete(const char *Path);

// NewName: a name, which renames it in its own folder, or a whole path on the same drive, which moves it there. An existing NewName is not replaced.
NTSTATUS oxos_file_rename(const char *Path, const char *NewName);
BOOLEAN oxos_file_exists(const char *Path); // a file, not a folder

NTSTATUS oxos_directory_create(const char *Path); // fails when it exists (STATUS_OBJECT_NAME_COLLISION)
NTSTATUS oxos_directory_delete(const char *Path); // an empty folder
NTSTATUS oxos_directory_rename(const char *Path, const char *NewName);
BOOLEAN oxos_directory_exists(const char *Path);

// The names of the files in Folder (oxos_file_list) or of the folders in it (oxos_directory_list): Names gets an array of Count names, each ending in 0.
// Free the array with oxos_list_free when done (one call frees it all):
//
//   char **names;
//   uint32_t count;
//   if (NT_SUCCESS(oxos_file_list(Folder, names, count))) {
//       for (uint32_t i = 0; i < count; i++)
//           oxos_log("%s", names[i]);
//       oxos_list_free(names);
//   }
#ifdef __cplusplus // C++: references (the SDK's header is also plain C, which has none; C extensions do without these two)
NTSTATUS oxos_file_list(const char *Folder, char **&Names, uint32_t &Count);
NTSTATUS oxos_directory_list(const char *Folder, char **&Names, uint32_t &Count);
#endif
void oxos_list_free(char **Names);

#endif

// --- 4a. Data: one [section] of the extension's own NAME.ini, read from the disk when asked
//
// oxos_ini_section reads the file now, from the disk, and keeps only Section (any case): Keys gets an array of Count keys and values, in the file's order,
// in one block of memory that oxos_ini_free frees: the strings oxos_ini_value returns too, so use or copy them first. The rest of the file is never held
// in memory, however large it is. Each call reads the file again, so read a section once (in ExtensionStart or a title event) and keep what you need.
// Only where the disk may be read: ExtensionStart, ExtensionRunLoop, ExtensionTerminate and the title events, never in a hook (STATUS_INVALID_DEVICE_STATE
// above PASSIVE_LEVEL). A key is the text before '=' (spaces allowed), its value the rest of the line. STATUS_OBJECT_NAME_NOT_FOUND when the file or the
// section does not exist.
//
//   OXOS_INI_KEY *keys;
//   uint32_t count;
//   if (NT_SUCCESS(oxos_ini_section("4D530064", keys, count))) {
//       const char *ammo = oxos_ini_value(keys, count, "Infinite Ammo");   // "yes", or null
//       oxos_ini_free(keys);
//   }

#ifndef OXOS_SDK_IN_KERNEL // only extensions use these

// One key of a section, and its value.
typedef struct OXOS_INI_KEY {
    const char *Key;
    const char *Value;
} OXOS_INI_KEY;

#ifdef __cplusplus // C++: references (as oxos_file_list; C extensions do without)
NTSTATUS oxos_ini_section(const char *Section, OXOS_INI_KEY *&Keys, uint32_t &Count);
// The names of the file's sections, in its order, as oxos_file_list gives names (free them with oxos_list_free); none: Count 0. For an extension whose
// sections are the user's to name (each a shortcut, say).
NTSTATUS oxos_ini_sections(char **&Names, uint32_t &Count);
#endif
// The value of Key (any case) among the Count keys oxos_ini_section returned, or null.
const char *oxos_ini_value(const OXOS_INI_KEY *Keys, uint32_t Count, const char *Key);
void oxos_ini_free(OXOS_INI_KEY *Keys);

#endif

// --- 5. Hooks, in ExtensionStart: the title's calls of a kernel function go to the extension's function first
//
//   static NTSTATUS NTAPI My_NtOpenFile(PHANDLE File, ACCESS_MASK Access, POBJECT_ATTRIBUTES Name, PIO_STATUS_BLOCK Iosb, ULONG Share, ULONG Options) {
//       InterlockedIncrement(&Opens);
//       return oxos_next(NtOpenFile)(File, Access, Name, Iosb, Share, Options);
//   }
//   ... in ExtensionStart: oxos_hook(NtOpenFile, My_NtOpenFile);
//
// The hook has exactly the kernel function's arguments, result and calling convention, as oxos_kernel.h declares it; anything else does not compile.
// oxos_next(Function) passes a call on: to the next extension's hook, or to the kernel (an extension's own calls of a kernel function never come back to its
// hooks, so oxos_next(NtOpenFile) is NtOpenFile itself). A hook may also change the arguments or the result, or answer the call itself. It runs on the
// title's threads, possibly several at once: count with InterlockedIncrement, not ++. oxos_hook returns FALSE when the kernel refuses (a function that
// cannot be hooked, such as KeGetCurrentIrql, or one hooked twice).

#define oxos_hook(Function, Hook) oxos_hook_function((PVOID)&Function, (PVOID)OXOS_SAME_TYPE(Function, Hook))
#define oxos_next(Function) Function

// --- 6. Title events, in ExtensionStart: the kernel calls these at each launch, with UserData as the extension passed it

#define OXOS_LAUNCH_COLD_BOOT 1 // OXOS_TITLE_LOADING::LaunchKind: the cold boot's disc, title or dashboard
#define OXOS_LAUNCH_TITLE 2     // after a quick reboot: a title
#define OXOS_LAUNCH_DASHBOARD 3 // after a quick reboot: the dashboard

typedef struct OXOS_TITLE_LOADING { // the kernel is about to load an XBE (each one it tries)
    ULONG Size;
    const char *Path;     // \Device\...\name.xbe
    ULONG LaunchKind;     // OXOS_LAUNCH_*
    PVOID LaunchDataPage; // the launch data page, or null
    char *Target;         // where oxos_title_redirect writes; null when this load cannot be redirected (kernels before 0.4.10 leave both out)
    ULONG TargetSize;
} OXOS_TITLE_LOADING;

typedef struct OXOS_TITLE_LOADED { // the XBE is loaded; it has not started yet
    ULONG Size;
    const char *Path;
    ULONG TitleId;
    ULONG TitleVersion;      // the certificate's version
    const char *TitleName;   // the certificate's name as plain text: 41 bytes, up to 40 characters and a 0 (a character outside ASCII is '?')
    PVOID XbeHeader;         // the image header at 0x00010000
    PVOID Certificate;
} OXOS_TITLE_LOADED;

typedef struct OXOS_TITLE_EXITING { // the title is starting another title or the dashboard; it is still in memory
    ULONG Size;
    PVOID LaunchDataPage; // what the title wrote, or null
} OXOS_TITLE_EXITING;

BOOLEAN oxos_on_title_loading(void (*Callback)(const OXOS_TITLE_LOADING *Title, void *UserData), void *UserData);
BOOLEAN oxos_on_title_loaded(void (*Callback)(const OXOS_TITLE_LOADED *Title, void *UserData), void *UserData);
BOOLEAN oxos_on_title_exiting(void (*Callback)(const OXOS_TITLE_EXITING *Title, void *UserData), void *UserData);

// In the title-loading event: starts the XBE at Path (\Device\...) in place of Title->Path, as a launch redirect does (spec/oxos_internal/33 §3): the target
// gets the launch data page unchanged (its LaunchPath still names what was asked for) and its own folder as D:, and goes through the title-loading event itself
// (it cannot be redirected again). If it does not load, Title->Path is loaded as asked. Only a launch through the launch data page can be redirected (a title
// or a dashboard started Title->Path), or the disc the console starts without one (power-on; not the dashboard, a netbooted title, or a launch redirect's own
// target). FALSE when this one cannot be, when an extension loaded earlier has already redirected it, or when Path is longer than 359 characters.
BOOLEAN oxos_title_redirect(const OXOS_TITLE_LOADING *Title, const char *Path);

// --- 7. Pads, title launches and resets (spec/oxos_internal/34 §7.3)
//
// The pads' state comes from the USB host controllers (spec/oxos_internal/22 §9), for every title however it was built. Buttons: the OXOS_PAD_* bits, the
// analog buttons counting as held past half way.

#define OXOS_PAD_DPAD_UP 0x0001
#define OXOS_PAD_DPAD_DOWN 0x0002
#define OXOS_PAD_DPAD_LEFT 0x0004
#define OXOS_PAD_DPAD_RIGHT 0x0008
#define OXOS_PAD_START 0x0010
#define OXOS_PAD_BACK 0x0020
#define OXOS_PAD_LEFT_THUMB 0x0040 // the left stick pressed
#define OXOS_PAD_RIGHT_THUMB 0x0080
#define OXOS_PAD_A 0x0100
#define OXOS_PAD_B 0x0200
#define OXOS_PAD_X 0x0400
#define OXOS_PAD_Y 0x0800
#define OXOS_PAD_BLACK 0x1000
#define OXOS_PAD_WHITE 0x2000
#define OXOS_PAD_LEFT_TRIGGER 0x4000
#define OXOS_PAD_RIGHT_TRIGGER 0x8000

typedef struct OXOS_PAD_STATE {
    ULONG Port;      // the pad: 0-3, in the order the kernel first saw each pad's reports (not necessarily the port it is plugged into)
    ULONG Buttons;   // OXOS_PAD_* bits
    UCHAR Analog[8]; // the analog buttons A B X Y BLACK WHITE LT RT, 0-255
    SHORT ThumbLX, ThumbLY, ThumbRX, ThumbRY;
} OXOS_PAD_STATE;

#ifdef __cplusplus // C++: references (as oxos_file_list; C extensions do without)
// Callback runs on the run-loop thread, at passive level, once for each change of a pad's Buttons (not for every report). Register in ExtensionStart.
BOOLEAN oxos_on_pad_changed(void (*Callback)(const OXOS_PAD_STATE &State, void *UserData), void *UserData);
// The last report of pad Port; FALSE when no report of that pad has been seen.
BOOLEAN oxos_pad_state(ULONG Port, OXOS_PAD_STATE &State);
// Export 409: an input report (20 bytes, the original pad's) that an extension's virtual USB controller gave a title, for the pads' state above (in-game
// shortcuts, OXOS_EVENT_PAD_CHANGED): the kernel reads reports from the real controller's interrupts, which a virtual controller replaces. Buffer: the
// physical address of the title's report buffer, which tells pads apart (spec/oxos_internal/50 §4.2).
void oxos_pad_report(ULONG Buffer, const UCHAR *Report);
#endif

#define OXOS_RESET_COLD 1 // power the console off and on (through the SMC): the BIOS, netboot and the disc start again
#define OXOS_RESET_WARM 2 // the console's reset (through the SMC)

// Stops the title (its threads suspended) and starts Path (a \Device\ path, as section 4's); null: the dashboard. At passive level only
// (the run loop, an extension's own thread, a pad callback), never from a hook. Returns only on failure: STATUS_INVALID_DEVICE_STATE (not at passive
// level), STATUS_DEVICE_BUSY (another launch or reset is already under way), STATUS_OBJECT_NAME_NOT_FOUND (no such XBE), STATUS_INVALID_PARAMETER.
NTSTATUS oxos_title_launch(const char *Path);
// Resets the console (OXOS_RESET_COLD or OXOS_RESET_WARM); returns only on failure (STATUS_INVALID_PARAMETER, STATUS_DEVICE_BUSY).
NTSTATUS oxos_console_reset(ULONG Kind);
// API 1.3: holds the running title still (Pause TRUE: its threads suspended, not the caller's; it returns once each has stopped, about 50 ms) or lets it
// go on (FALSE), for a moment's work on what the title shows, as oxos_igs's screenshot (spec/oxos_internal/48 §3.5). Interrupts, DPCs and the kernel's own
// threads go on meanwhile; the title's sound loops what it last queued. At passive level only; STATUS_INVALID_DEVICE_STATE otherwise.
NTSTATUS oxos_title_pause(BOOLEAN Pause);
// API 1.4.2: shows the running title the next way of: its own mode, 720p with side bars, and over the full width with its
// pixels blended, not blended (the nearest one), or doubled across and blended down; kept until the power is off. The first title starts with
// upscale_480p_to_720p of C:\OXOS\oxos_settings.ini. Returns the new one; OXOS_UPSCALE_NONE when the title or the TV has only one. At passive level only.
#define OXOS_UPSCALE_OFF 0
#define OXOS_UPSCALE_NORMAL 1
#define OXOS_UPSCALE_WIDE_BILINEAR 2
#define OXOS_UPSCALE_WIDE_NN 3
#define OXOS_UPSCALE_WIDE_SHARP 4
#define OXOS_UPSCALE_NONE 5
ULONG oxos_video_switch_upscale(void);

// --- 8. Toasts: a short message over the running title (spec/oxos_internal/36)
//
// A box with one or two lines of text, on the GPU's video overlay: the title's own picture is never touched. The kernel queues the toasts of every extension
// (8 at most) and shows them one after the other, each for its time, once the title has set its video mode. The user can switch toasts off ([toasts] in
// C:\OXOS\oxos_settings.ini); every call then returns STATUS_NOT_SUPPORTED. The user also chooses the toasts' colours and where the ones at the usual
// place show.
//
//   OXOS_TOAST toast = {"Saving: savegame.dat", OXOS_TOAST_TOP_RIGHT, 3};
//   if (NT_SUCCESS(oxos_toast_enqueue(toast)))
//       oxos_log("toast %lu queued", toast.ToastId);

typedef enum OXOS_TOAST_PLACE {
    OXOS_TOAST_TOP_LEFT,
    OXOS_TOAST_TOP_CENTRE,
    OXOS_TOAST_TOP_RIGHT,
    OXOS_TOAST_MIDDLE_LEFT,
    OXOS_TOAST_MIDDLE_CENTRE,
    OXOS_TOAST_MIDDLE_RIGHT,
    OXOS_TOAST_BOTTOM_LEFT,
    OXOS_TOAST_BOTTOM_CENTRE, // the usual place: such a toast shows where the user's toast_location says ([toasts] in oxos_settings.ini)
    OXOS_TOAST_BOTTOM_RIGHT,
} OXOS_TOAST_PLACE;

#define OXOS_TOAST_LINE_MAX 42 // characters in one line of a toast: the box then fits between the side margins

typedef struct OXOS_TOAST {
    const char *Text;       // one or two lines ('\n' between them) of printable ASCII, OXOS_TOAST_LINE_MAX characters each; the kernel copies it
    OXOS_TOAST_PLACE Place; // where it shows
    ULONG Seconds;          // how long it stays up, 1 to 30 seconds; 0 means the default (5 seconds)
    ULONG ToastId;          // written by the kernel when the toast is queued (0 when it was not); the id its events carry
} OXOS_TOAST;

typedef enum OXOS_TOAST_EVENT {
    OXOS_TOAST_SHOWN,   // it came up
    OXOS_TOAST_HIDDEN,  // its time is up
    OXOS_TOAST_DROPPED, // it never showed: no memory for its picture, or the title had the overlay on for the toast's whole time
} OXOS_TOAST_EVENT;

#ifdef __cplusplus // C++: references (as oxos_file_list; C extensions do without)
// Queues Toast; never waits: any IRQL up to DISPATCH_LEVEL, hooks included. STATUS_SUCCESS (ToastId set); STATUS_DEVICE_BUSY (the queue is full: try again
// later, or with oxos_toast_enqueue_wait); STATUS_CANCELLED (the title is ending); STATUS_NOT_SUPPORTED (toasts are off); STATUS_INVALID_PARAMETER (the
// text, place or time is wrong).
NTSTATUS oxos_toast_enqueue(OXOS_TOAST &Toast);
// The same, waiting up to TimeoutMs for room in the queue (STATUS_TIMEOUT when there was none). At passive level only (the run loop, an extension's own
// thread, an event callback), never from a hook.
NTSTATUS oxos_toast_enqueue_wait(OXOS_TOAST &Toast, ULONG TimeoutMs);
#endif
// One line, formatted as oxos_log formats it, at the bottom centre for 5 seconds; never waits.
NTSTATUS oxos_toast(const char *Format, ...);
// Callback gets the extension's own toasts' events, on the run-loop thread at passive level. Register in ExtensionStart, once (a second call returns FALSE).
BOOLEAN oxos_on_toast(void (*Callback)(ULONG ToastId, OXOS_TOAST_EVENT Event, void *UserData), void *UserData);

// --- 9. Debuggers and debug transports (spec/oxos_internal/51)
//
// The kernel's debug port: one debugger at a time (OXOS's own is oxos_gdb.xos, the GDB remote stub) gets the processor's traps, the clock's break-in poll,
// the bug check and the titles' debug text, and finds the bytes it talks with in a debug transport: the one an extension registered (a network transport,
// say), else its own. Both are tables of the extension's functions; the kernel forgets them when the extension ends (the title's quick reboot), so each
// extension attaches or registers again in every ExtensionStart. A debugger stops the console inside a trap, with interrupts off: everything it and the
// transport do then is polled, and no kernel function that waits may be called.

// The registers a trap saved, as the kernel's trap entry pushes them: the stopped code's stack pointer is the address after EFlags (no privilege change).
typedef struct OXOS_TRAP_FRAME {
    ULONG Edi, Esi, Ebp, EspIgnored, Ebx, Edx, Ecx, Eax;
    ULONG Vector, ErrorCode; // the processor's exception number (3 = int3, 1 = single step or debug register), its error code or 0
    ULONG Eip, SegCs, EFlags;
} OXOS_TRAP_FRAME;

// Export 413: the extension's trap handler: page faults (vector 14) and debug traps (vector 1) reach it first, before the debugger, with interrupts off; it
// returns TRUE when the trap was its own (the frame, as it changed it, resumes). Each extension may have one (STATUS_DEVICE_BUSY for its second); the kernel
// asks them in load order until one returns TRUE, so a handler returns FALSE, and leaves the frame as it was, for every trap it did not cause. Null removes
// the calling extension's own; the kernel forgets it when the extension ends. Kernels through 0.6.12 have one handler for all extensions: STATUS_DEVICE_BUSY
// there when another extension has it. For an extension that takes a page of device registers away from titles (spec/oxos_internal/50 §4.1, §5).
NTSTATUS oxos_trap_handler(BOOLEAN (*Handler)(OXOS_TRAP_FRAME *Frame, void *Context), void *Context);

// A debug transport: the bytes between the debugger and its host (gdb on a PC). Every function may be called with interrupts off, at any IRQL, from a trap;
// none may wait for an interrupt, a lock or another thread.
typedef struct OXOS_DEBUG_TRANSPORT {
    ULONG Size;                        // sizeof(OXOS_DEBUG_TRANSPORT)
    const char *Name;                  // for the log: "serial", "network"
    BOOLEAN (*ReadByte)(UCHAR *Byte);  // a byte from the host if one has come; never waits
    BOOLEAN (*WriteByte)(UCHAR Byte);  // sends one byte, waiting (bounded) for room; FALSE when it could not
    BOOLEAN (*IsHostPresent)(void);    // whether a host is there to talk to (the link is up); a byte may still be lost
    void (*Flush)(void);               // waits (bounded) until every byte written has left: before a reboot empties the buffers
} OXOS_DEBUG_TRANSPORT;

// A debugger: the kernel calls these, each from the place its comment names. HandleTrap and PollBreakIn run at every trap and every clock tick while it is
// attached: they return at once when the event is not the debugger's. PollBreakIn's InterruptedFrame (eip, cs, eflags) is on the interrupted code's own
// stack (all code runs in ring 0: its esp was InterruptedFrame + 3); below it the IRQ number (-1) and the IRQ entry's pushal frame: eax -2, ecx -3,
// edx -4, ebx -5, ebp -7, esi -8, edi -9.
typedef struct OXOS_DEBUGGER {
    ULONG Size;                                                  // sizeof(OXOS_DEBUGGER)
    BOOLEAN (*HandleTrap)(OXOS_TRAP_FRAME *Frame);               // every processor trap, first: TRUE when it was the debugger's (the frame resumes)
    BOOLEAN (*StopOnUnhandledException)(OXOS_TRAP_FRAME *Frame); // an exception nothing handled: TRUE resumes the frame, FALSE goes on to the bug check
    void (*StopOnBugCheck)(ULONG Code);                          // KeBugCheckEx, before its screen
    void (*WaitAfterBugCheck)(void);                             // after the bug-check screen, again and again: the console never comes back
    void (*PollBreakIn)(PULONG InterruptedFrame);                // the clock interrupt, every millisecond: the interrupted eip, cs, eflags
    void (*TitleLoaded)(const char *Path);                       // the title's XBE is in memory, before its entry point
    BOOLEAN (*PrintDebugText)(const char *Text, ULONG Length);   // a title's DbgPrint or OutputDebugString text: TRUE when the debugger took it
} OXOS_DEBUGGER;

// An image the kernel loaded besides itself and the title (OXOS_DEBUG_PORT ListImages): its PE headers are at Base.
typedef struct OXOS_DEBUG_IMAGE {
    const char *Name; // the kernel modules: "kernel_modules"; an extension: its section in oxos_extensions.ini
    PVOID Base;       // where it is loaded
    ULONG Kind;       // OXOS_DEBUG_IMAGE_KERNEL_MODULES or OXOS_DEBUG_IMAGE_EXTENSION
} OXOS_DEBUG_IMAGE;
#define OXOS_DEBUG_IMAGE_KERNEL_MODULES 1
#define OXOS_DEBUG_IMAGE_EXTENSION 2

// The kernel's side of the debug port: attaching, transports, and what a debugger needs to know about threads that only the kernel can tell. Threads are
// the kernel's KTHREAD addresses.
typedef struct OXOS_DEBUG_PORT {
    ULONG Size; // sizeof(OXOS_DEBUG_PORT) of the kernel that filled it
    // Attaches Debugger (STATUS_DEVICE_BUSY: another one is attached, such as a GDB=1 kernel's own); detaching forgets it (another one's: nothing).
    NTSTATUS (*AttachDebugger)(const OXOS_DEBUGGER *Debugger);
    void (*DetachDebugger)(const OXOS_DEBUGGER *Debugger);
    // Registers Transport for the debugger to use (STATUS_DEVICE_BUSY: one is registered); the registered one, or null.
    NTSTATUS (*RegisterTransport)(const OXOS_DEBUG_TRANSPORT *Transport);
    void (*UnregisterTransport)(const OXOS_DEBUG_TRANSPORT *Transport);
    const OXOS_DEBUG_TRANSPORT *(*Transport)(void);
    // Whether Address can be read without a fault (the page tables).
    BOOLEAN(NTAPI *IsAddressValid)(PVOID Address);
    // The thread running now (null before the scheduler starts); the threads, the idle thread first, Count of them in Threads (up to Max).
    PVOID (*CurrentThread)(void);
    ULONG (*ListThreads)(PVOID *Threads, ULONG Max);
    // A thread that is not running: ebx, esp, ebp, esi, edi, eip, eflags from where it was switched out (Registers in gdb's order, eax to gs; the others 0).
    BOOLEAN (*ReadThreadRegisters)(PVOID Thread, ULONG Registers[16]);
    // A thread's state (0 new, 1 ready, 2 running, 3 standby, 4 ended, 5 waiting) and priority; FALSE when Thread is not one.
    BOOLEAN (*DescribeThread)(PVOID Thread, ULONG *State, LONG *Priority);
    // The thread whose x87/SSE registers are in the processor now (null: none); where another thread's are saved (512 bytes, FXSAVE's layout).
    PVOID (*FloatOwnerThread)(void);
    PVOID (*FloatArea)(PVOID Thread);
    // The images loaded besides the kernel and the title, Count of them in Images (up to Max): the kernel modules while they are mapped (during a
    // launch), then each loaded extension, in oxos_extensions.ini's order.
    ULONG (*ListImages)(OXOS_DEBUG_IMAGE *Images, ULONG Max);
    // Kernels after 0.6.8 (Size covers it): a mode change (AvSetDisplayMode) is under way, so the display's registers may be half set; a debugger stopped
    // there does not read the screen (spec/oxos_internal/51 §6.3).
    BOOLEAN (*IsDisplayModeChanging)(void);
    // API 1.4.1 (Size covers it): the debugger's thread-switch hook, called at every switch just before the context switch with the thread switched out (its
    // state already set: 1 ready, 4 ended, 5 waiting) and the thread switched in; null clears it. It runs at dispatch level inside the scheduler with
    // interrupts off: it must not wait, allocate or call anything that can switch threads (spec/oxos_internal/51 §2, 52 §4.13).
    void (*SetThreadSwitchHook)(void (*Hook)(PVOID Old, PVOID New));
} OXOS_DEBUG_PORT;

// The kernel's debug port (kernels after 0.5.9; an older one has no such export and does not load the extension).
const OXOS_DEBUG_PORT *oxos_debug_port(void);

// For a crash dump (spec/oxos_internal/53), the kernels after 0.6.4:
// Export 414: the bug-check screen's two status lines become Line1 (centred, the title's size) and Line2 (centred; a line of the same length redraws only
// the characters that changed), 45 characters each at most. Before the screen is up (a debugger's StopOnBugCheck): the lines it comes up with instead of
// "SAFE TO POWER OFF" / "Take a photo and submit a GitHub Issue".
void oxos_bug_check_status(const char *Line1, const char *Line2);
// Export 415: an open file's place on the hard disk, as runs of absolute sectors of \Device\Harddisk0\Partition0 (the whole disk), in file order, on its
// FATX and exFAT volumes. STATUS_BUFFER_TOO_SMALL, with *Count the runs needed, when there are more than MaxRuns.
typedef struct OXOS_SECTOR_RUN {
    ULONGLONG FirstSector; // the run's first sector on the disk
    ULONG Sectors;         // how many follow
} OXOS_SECTOR_RUN;
NTSTATUS oxos_file_sectors(HANDLE File, OXOS_SECTOR_RUN *Runs, ULONG MaxRuns, ULONG *Count);

// Export 417: the check of one hard disk volume, and its repair (the disk check, spec/oxos_internal/61). Volume is the volume's device
// ("\\Device\\Harddisk0\\Partition1"); a folder partition of an exFAT disk stands for the whole disk. It returns when the check is done, which takes as
// long as reading every folder of the volume; no file can be read or written meanwhile. At PASSIVE_LEVEL only.
// The report: Size is set by the caller; Entries counts up while the check runs, so another thread can show how far it is.
#define OXOS_DISK_CHECK_FILES 8  // broken files a report names
#define OXOS_DISK_CHECK_PATH 260 // bytes of a named file's path, its ending 0 included
typedef struct OXOS_DISK_CHECK_REPORT {
    ULONG Size;             // sizeof(OXOS_DISK_CHECK_REPORT)
    ULONG Entries;          // files and folders looked at
    ULONG LostClusters;     // clusters marked used that no file or folder owns: a repair frees them
    ULONG SecondNames;      // entries that name a file or folder another entry names (a rename or move a power cut interrupted): a repair removes them
    ULONG UnmarkedClusters; // exFAT: clusters a file owns that the volume does not mark as used: a repair marks them
    ULONG Damage;           // what a repair does not mend unasked (a chain into free space or off the volume, two files in one cluster): while any is left
                            // nothing is freed or removed
    ULONG Repaired;         // 1: a repair was asked for and changed the volume
    ULONG WholeDisk;        // 1: the volume is an exFAT disk's, so this check covered every volume of the disk
    ULONG NotClosed;        // 1: an exFAT disk that was in use when the power went (found so at this power-on) and that no check has mended since
    ULONG BrokenFiles;      // of Damage: files whose chain is broken, which a cut at the break makes whole. The first OXOS_DISK_CHECK_FILES are named
    ULONG Truncated;        // files cut at their break by this call
    ULONG TruncateMask;     // in, with OXOS_DISK_CHECK_TRUNCATE: bit n set = cut Files[n], with Files and FileKeys as the call before left them
    ULONGLONG FileKeys[OXOS_DISK_CHECK_FILES]; // where each named file's entry is: the kernel's own, passed back unchanged with OXOS_DISK_CHECK_TRUNCATE
    // The named files' paths from the volume's root ("\folder\file"; on an exFAT disk they begin with the partition's folder, "\E\..."). A path too long
    // for its place keeps its end, after "..".
    char Files[OXOS_DISK_CHECK_FILES][OXOS_DISK_CHECK_PATH];
} OXOS_DISK_CHECK_REPORT;
#define OXOS_DISK_CHECK_REPAIR 1UL     // Options: mend what the check finds, when it finds no Damage
#define OXOS_DISK_CHECK_STATE_ONLY 2UL // Options: no check: only WholeDisk and NotClosed are filled in
// Options, with OXOS_DISK_CHECK_REPAIR: the files TruncateMask names are cut at their break. A file keeps what is before the break; what its chain led to
// after it is lost. Asked of the user file by file (the disk check app does).
#define OXOS_DISK_CHECK_TRUNCATE 4UL
// Options: the user has been told what a check left. An exFAT disk found in use when the power went (NotClosed) then counts as checked: the next
// power-on does not ask for a check again, and a later check finds the damage as it is.
#define OXOS_DISK_CHECK_ACKNOWLEDGE 8UL
NTSTATUS oxos_disk_check(const char *Volume, ULONG Options, OXOS_DISK_CHECK_REPORT *Report);

// Exports 418-419 (API 1.4.2): memory code runs from, beside the extensions' own images (spec/oxos_internal/34 §8.2): for code an extension reads from a file
// and enters, as oxos_trainers does a trainer. Whole 4 KB pages, Bytes rounded up, not zeroed; NULL when there is no room. Any other memory an extension
// takes cannot run on a console (0xD0000000 and up is past the code segment's limit). oxos_code_free takes a block back: its address, never NULL, and the
// same Bytes; what is not freed goes at the title's quick reboot. DISPATCH_LEVEL at most.
void *oxos_code_allocate(ULONG Bytes);
void oxos_code_free(void *Code, ULONG Bytes);

// Exports 439-441: the extensions this launch knows of (spec/oxos_internal/34 §4.5), for titles (by ordinal) and extensions: each section of
// C:\OXOS\oxos_extensions.ini in its order, then each .xos in C:\OXOS\extensions\ that no section names. Empty in safe mode and without the list file.
// State: the low 16 bits are the kernel's, the same for every extension; the high 16 bits are the extension's own, which it sets while it runs
// (oxos_extension_set_state) and documents in its spec (oxos_gdb: OXOS_GDB_* in spec/oxos_internal/51 §3.5).
#define OXOS_EXTENSION_INSTALLED 0x0001 // its file is in the extensions folder
#define OXOS_EXTENSION_LISTED 0x0002    // a section of oxos_extensions.ini names it
#define OXOS_EXTENSION_ENABLED 0x0004   // its section says enabled = yes
#define OXOS_EXTENSION_LOADED 0x0008    // running for this title, or run once for it (OXOS_RUN_ONCE)
#define OXOS_EXTENSION_FAILED 0x0010    // enabled but not loaded: Reason, Status
#define OXOS_EXTENSION_KERNEL_BITS 0x0000FFFFUL // the kernel's bits (the others are reserved)
#define OXOS_EXTENSION_OWN_BITS 0xFFFF0000UL    // the extension's own bits
#define OXOS_EXTENSION_FAILED_NOT_READ 1      // its file could not be read (Status)
#define OXOS_EXTENSION_FAILED_BAD_IMAGE 2     // not a valid .xos image, or no oxos_extension descriptor, or a damaged one
#define OXOS_EXTENSION_FAILED_NO_MEMORY 3     // no memory for its image or state page
#define OXOS_EXTENSION_FAILED_TOO_LARGE 4     // the loaded images together would pass 512 KB
#define OXOS_EXTENSION_FAILED_API_VERSION 5   // built for another kernel API version (a newer SDK than the kernel, or one before OXOS_API_OLDEST_VERSION)
#define OXOS_EXTENSION_FAILED_START_FALSE 6   // its Start returned FALSE (it declined: its log says why)
typedef struct OXOS_EXTENSION_INFO {
    ULONG Size;        // the caller sets sizeof(OXOS_EXTENSION_INFO); the kernel fills that much
    char Name[32];     // its section in oxos_extensions.ini ("oxos_gdb"); a NOT_LISTED one: its file name without .xos
    char File[64];     // its file in C:\OXOS\extensions\ ("oxos_gdb.xos")
    char Version[24];  // its descriptor's version when it was mapped ("1.1.0"), else empty
    ULONG State;       // OXOS_EXTENSION_* bits (low 16) and the extension's own (high 16)
    ULONG Reason;      // FAILED: OXOS_EXTENSION_FAILED_*; else 0
    NTSTATUS Status;   // FAILED with NOT_READ: the read's status; else 0
    PVOID Base;        // LOADED: where its image is; else null, and once an OXOS_RUN_ONCE extension's image is freed
    ULONG ImageSize;   // LOADED: its image's size in bytes; else 0, as Base
    char StatusText[64]; // API 1.2: its status line (oxos_extension_set_status; oxos_gdb: its address), else empty; an older kernel does not touch it
} OXOS_EXTENSION_INFO;
ULONG oxos_extension_count(void);
// FALSE when Index is not below oxos_extension_count() or Info is null. Any IRQL; cheap enough to call every frame.
BOOLEAN oxos_extension_info(ULONG Index, OXOS_EXTENSION_INFO *Info);
typedef struct OXOS_CONTEXT OXOS_CONTEXT; // this launch's context: the kernel fills it, the SDK's functions read it
// An extension's own state bits: the bits of Mask in its list entry's high 16 bits become those of Bits (atomically; any IRQL). Context: oxos_context.
void oxos_extension_set_state(const OXOS_CONTEXT *Context, ULONG Mask, ULONG Bits);
// Export 442 (API 1.2): an extension's own status line in its list entry (StatusText), for dashboards that list the extensions: a short text (63 characters
// kept), replaced at each call; NULL or "" clears it. Any IRQL; a reader sees the old line or the new one. Context: oxos_context.
void oxos_extension_set_status(const OXOS_CONTEXT *Context, const char *Text);

// --- How the macros above work: nothing here to use

#define OXOS_EXTENSION_MAGIC 0x58534F58UL         // "XOSX"
// The kernel extension API version, major.minor.patch: major << 16 | minor << 8 | patch (1.4.2 = 0x00010402). SDKs through 1.4 stored
// major << 16 | minor (1.4 = 0x00010004); the kernel reads those as 1.x.0 and still loads 1.1.0 to 1.4.0 extensions.
// History: 1.2.0 oxos_extension_set_status (and StatusText), 1.3.0 oxos_title_pause, 1.4.0 oxos_disk_check, 1.4.1 SetThreadSwitchHook,
// 1.4.2 oxos_code_allocate and oxos_code_free
#define OXOS_API_VERSION_MAJOR 1UL
#define OXOS_API_VERSION_MINOR 4UL
#define OXOS_API_VERSION_PATCH 2UL
#define OXOS_API_VERSION ((OXOS_API_VERSION_MAJOR << 16) | (OXOS_API_VERSION_MINOR << 8) | OXOS_API_VERSION_PATCH)
#define OXOS_API_OLDEST_VERSION ((1UL << 16) | (1UL << 8) | 0UL) // the oldest the kernel loads: 1.1.0; 1.0.0 had other export ordinals (spec/oxos_internal/34 §9.1)
#define OXOS_EXTENSION_EXPORT_NAME "oxos_extension" // the descriptor's export


typedef struct OXOS_EXTENSION { // the descriptor OXOS_DEFINE_EXTENSION writes and the kernel reads
    ULONG Magic;
    ULONG ApiVersion;
    OXOS_CONTEXT **Context; // the kernel puts this launch's context here before Start
    const char *Name;
    const char *Version;
    ULONG Flags; // OXOS_RUN_ONCE, or 0
    BOOLEAN (*Start)(void);
    void (*RunLoop)(void);
    void (*Terminate)(void);
} OXOS_EXTENSION;

extern OXOS_CONTEXT *oxos_context;
BOOLEAN oxos_hook_function(PVOID Function, PVOID Hook);

#ifdef __cplusplus
}
#define OXOS_DESCRIPTOR(...)                                                                                                                                 \
    extern "C" __declspec(dllexport) const OXOS_EXTENSION oxos_extension = {                                                                                \
        .Magic = OXOS_EXTENSION_MAGIC, .ApiVersion = OXOS_API_VERSION, .Context = &oxos_context, __VA_ARGS__}
#define OXOS_SAME_TYPE(Function, Hook) static_cast<__typeof__(&Function)>(Hook) // only a hook of the very same type converts
#else
#define OXOS_DESCRIPTOR(...)                                                                                                                                 \
    __declspec(dllexport) const OXOS_EXTENSION oxos_extension = {                                                                                           \
        .Magic = OXOS_EXTENSION_MAGIC, .ApiVersion = OXOS_API_VERSION, .Context = &oxos_context, __VA_ARGS__}
#define OXOS_SAME_TYPE(Function, Hook) (1 ? (Hook) : (__typeof__(&Function))0)
#endif
