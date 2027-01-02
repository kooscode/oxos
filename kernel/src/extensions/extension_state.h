// What the extension loader (extension_loader.cpp) and the runtime (extension_runtime.cpp) share (spec/oxos_internal/34): the loaded extensions and what they
// registered, and the resident code and state the loader uses.
#pragma once
#include <core/core.h>
#include <runtime/types.h>
#define OXOS_SDK_IN_KERNEL // oxos_sdk.h without oxos_kernel.h: the kernel has its own types
#include <oxos_sdk.h>
#include <oxos_extension_context.h>

// --- The loaded extensions

constexpr ULONG XK_EXTENSIONS_MAX = 16; // extensions loaded at one launch
constexpr ULONG XK_EXTENSION_HOOKS_MAX = 256; // hooks of all extensions together
constexpr ULONG XK_EXTENSION_EVENTS_MAX = 32; // event registrations of all extensions together

// One loaded extension.
struct XK_EXTENSION {
    OXOS_CONTEXT Context; // ImageSize 0: a run-once extension's image, freed (§4.3a)
    const OXOS_EXTENSION *Descriptor; // null for a run-once extension from the end of its Start: it has no function the kernel calls later
};
// tests/boot_test.py reads the state pages through these offsets.
XK_SIZE(OXOS_CONTEXT, 60);
XK_OFFSET(OXOS_CONTEXT, State, 40);
XK_SIZE(XK_EXTENSION, 64);

constexpr ULONG XK_NO_EXTENSION = 0xFFFFFFFF; // XK_EXTENSIONS_STATE::LoopExtension between RunLoop calls

// One hook: Extension's Replacement for the title's calls of Ordinal; *Next is written when the chains are linked.
struct XK_EXTENSION_HOOK {
    ULONG Ordinal;
    ULONG Extension; // index in XkExtensions
    PVOID Replacement;
    PVOID *Next;
};

// One event registration.
struct XK_EXTENSION_EVENT {
    ULONG Event; // OXOS_EVENT_*, or 0: a freed run-once extension's
    ULONG Extension;
    OXOS_EVENT_CALLBACK Callback;
    PVOID UserData;
};

// One extension's trap handler (export 413, spec/oxos_internal/50 §4.1).
struct XK_EXTENSION_TRAP {
    BOOLEAN (*volatile Handler)(OXOS_TRAP_FRAME *Frame, void *Context); // null: it has none. Written after Context: a fault may come between the two.
    void *Context;
};

// The loaded extensions and what they registered, for this launch (pool memory; a quick reboot clears it all).
struct XK_EXTENSIONS_STATE {
    ULONG Count;
    XK_EXTENSION Extensions[XK_EXTENSIONS_MAX]; // at +4 (tests/boot_test.py)
    ULONG HookCount;
    XK_EXTENSION_HOOK *Hooks; // HookCount of them in a pool block of that size (XK_EXTENSION_HOOKS_MAX while the extensions start); null when none
    ULONG EventCount;
    XK_EXTENSION_EVENT Events[XK_EXTENSION_EVENTS_MAX];
    OXOS_KERNEL_INFO Kernel;
    // The run loop (§4.3): its thread, the request that stops it, and the RunLoop call in progress (for the warning when one does not return in time).
    HANDLE LoopThread; // null when no extension has a RunLoop
    KEVENT LoopStop;
    volatile ULONG LoopExtension; // the index of the extension whose RunLoop is running, or XK_NO_EXTENSION
    volatile ULONG LoopCallStart; // KeTickCount when that RunLoop was called
    PKTHREAD LoopThreadObject;    // the run loop's thread: a launch it asks for (a pad callback) must not wait for it to end
    XK_EXTENSION_TRAP Traps[XK_EXTENSIONS_MAX]; // by the extension's index
};
// The extensions this launch knows of (§4.5, exports 440-441): pool memory the loader fills, Count entries; a quick reboot clears it.
struct XK_EXTENSION_LIST {
    ULONG Count;
    OXOS_EXTENSION_INFO Entries[1]; // Count of them
};
constexpr ULONG XK_EXTENSION_LIST_MAX = 32; // listed sections and unlisted files together
// The layout titles read (spec/oxos_internal/34 §4.5): 208 bytes, State at 124, StatusText at 144 (API 1.2; 1.1's entries ended there).
static_assert(sizeof(OXOS_EXTENSION_INFO) == 208 && __builtin_offsetof(OXOS_EXTENSION_INFO, State) == 124 &&
              __builtin_offsetof(OXOS_EXTENSION_INFO, StatusText) == 144);

namespace xk::extensions {
extern XK_EXTENSIONS_STATE *LoadedExtensions; // null when no extension is loaded
extern XK_EXTENSION_LIST *ExtensionList;      // null when none is known (safe mode, no list file)
// Exports 440 and 441: the list's length, and entry Index copied into *Info (up to Info->Size bytes).
ULONG GetExtensionCount();
BOOLEAN GetExtensionInfo(ULONG Index, OXOS_EXTENSION_INFO *Info);
// Export 439: the calling extension's own bits (the high 16) in its list entry, found by its image base.
void SetExtensionState(const OXOS_CONTEXT *Context, ULONG Mask, ULONG Bits);
// Export 442: the calling extension's status line (StatusText) in its list entry, found by its image base; 63 characters kept, NULL or "" clears it.
// It and GetExtensionInfo copy with interrupts off (one processor), so a reader never sees half of each line.
void SetExtensionStatus(const OXOS_CONTEXT *Context, const char *Text);
// Export 438: one line of an extension's oxos_log (extension_runtime.cpp).
void NTAPI WriteExtensionLog(const OXOS_CONTEXT *Context, PCSZ Text);
} // namespace xk::extensions

// --- Resident state and code the loader uses (extension_runtime.cpp)

namespace xk::extensions {
extern XK_PERSIST PVOID StateIndexPage; // the state pages' index (§6), kept across quick reboots
// OXOS's version, "0.6.5" ("0.6.5+s" from a serial build, "0.6.5+kfd" from the disk, "0.6.5+kfds" both, "DEV" from a local one): OXOS_CONTEXT::KernelVersion,
// and export 445 oxos_version_text for titles
extern char KernelVersionText[];
void SetKernelVersionText(bool FromDisk); // at every cold boot (boot-only)
// The run loop thread's routine (§4.3): until LoopStop, waits 1 ms, then calls each extension's RunLoop in oxos_extensions.ini order.
void NTAPI RunLoopThread(PVOID StartRoutine, PVOID StartContext);
} // namespace xk::extensions
