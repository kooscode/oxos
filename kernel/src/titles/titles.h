// Title loading and launch (spec/stock/05): the state other subsystems read, the netboot title and the import tracer.
#pragma once
#include <core/core.h>
#include <objects/objects.h>
#include <runtime/types.h>

// The launch state other subsystems read (titles/title_loader.cpp).
XBAPI PVOID LaunchDataPage;             // the page a title passes to the next one it launches (spec/stock/05 §9)
XBAPI OBJECT_STRING XeImageFileName;    // the running title's XBE (\Device\...)

namespace xk::titles {

// An XBE section header (spec/stock/05 §2), as the title loader and the title patcher module (kernel/modules/title_patcher.cpp) read it.
struct XBE_SECTION_HEADER {
    ULONG Flags, VirtualAddress, VirtualSize, PointerToRawData, SizeOfRawData, SectionName;
    ULONG SectionReferenceCount;
    USHORT *HeadSharedPageReferenceCount, *TailSharedPageReferenceCount;
    UCHAR SectionDigest[20];
};
static_assert(sizeof(XBE_SECTION_HEADER) == 0x38);

extern ULONG ConsoleGameRegion;      // the console's game region (from the EEPROM; all regions until it is read)
extern UCHAR TitleDiscAuthenticated; // the disc in the drive passed the DVD authentication
extern UCHAR TitleOnHardDisk;        // the running title was started from the hard disk (not the dashboard)

// Whether a launch through the launch page leaves the disc, so that a mounted disc image is unmounted first (spec/oxos_internal/16 §5): the image asked for
// (Path, the page's path) is neither on the disc (\Device\CdRom0) nor in E:\TDATA, where a disc title keeps its title update (TDATA\<title ID>\$u), which
// still reads the title's data from the disc. Not by title ID: homebrew titles and dashboards often share the nxdk's default one.
inline bool IsLaunchAwayFromDisc(const char *Path) {
    bool onDisc = strncasecmp(Path, "\\Device\\CdRom0", 14) == 0 && (!Path[14] || Path[14] == '\\');
    return !onDisc && strncasecmp(Path, "\\Device\\Harddisk0\\Partition1\\TDATA\\", 35) != 0;
}

void StartTitleLauncher(); // the end of start-up: load and enter the first title
// Boot-only (titles/title_loader.cpp, spec/oxos_internal/18 §2): the cold boot's choice of what to launch, and the OXOS File Manager (spec/oxos_internal/31)
// until a browser launches an XBE that loads (false: no network card).
void LaunchAtColdBoot();
bool ServeFileManager();

// A title delivered by netboot (titles/title_netboot.cpp): read before the bank's pages are reused, launched instead of the disc or dashboard, and its pages
// kept from the memory manager until then.
void ReadNetbootTitle();
bool LaunchNetbootTitle();                        // boot-only: call it only while memory::BootPagesPresent()
bool HasNetbootTitle();                           // boot-only: netboot delivered a title for this cold boot
NTSTATUS LoadImage(PCSZ Path, BOOLEAN Dashboard, char *Target = nullptr); // load an XBE (titles/title_loader.cpp); the caller enters it
// Exported as oxos_title_launch (spec/oxos_internal/34 §7.3): stops the running title (its threads suspended) and starts Path (a \Device\ path to an XBE),
// or the dashboard when Path is null, through the launch data page and a quick reboot. Returns only on failure.
NTSTATUS SwitchTitle(const char *Path);
// Export 416 (oxos_title_pause, API 1.3): Pause suspends the running title's threads, not the caller's, and waits 50 ms for each to stop at a safe point;
// FALSE resumes them. For an extension that holds the title still for a moment (a screenshot, spec/oxos_internal/48 §3.5). PASSIVE_LEVEL only.
NTSTATUS PauseTitle(BOOLEAN Pause);
// A new launch data page the kernel makes (the dashboard's launch, SwitchTitle, the sound recovery's relaunch): low from the start, below the kernel, else
// below the stock kernel's image end, free pages only (a running title's stay put), anywhere only as the last resort; not persisted (the caller does). Null
// without memory (titles/title_loader.cpp).
PVOID AllocateLaunchDataPage();
// A whole file of at most MaxSize bytes, in pool memory the caller frees, with its length in *Got. Null when it does not open (*Status says why:
// STATUS_OBJECT_NAME_NOT_FOUND when it does not exist), is empty or larger, or cannot be read (titles/title_loader.cpp; the kernel's files in C:\OXOS).
char *ReadOXOSFile(PCSZ Path, ULONG MaxSize, ULONG Tag, ULONG *Got, NTSTATUS *Status);
// A file shorter than it says it is.
constexpr NTSTATUS STATUS_FILE_CORRUPT_ERROR = (NTSTATUS)0xC0000102;
// Length bytes of an open file from Offset into Buffer, the count in *Got. Without Got, fewer than Length is STATUS_FILE_CORRUPT_ERROR, unless the user
// allows broken XBEs (titles/title_loader.cpp).
NTSTATUS ReadWholeFile(HANDLE File, PVOID Buffer, ULONG Length, ULONG Offset, ULONG *Got = nullptr);
// The address of the kernel's export Ordinal, or 0 when it has none (titles/title_loader.cpp).
ULONG KernelExportAddress(ULONG Ordinal);
bool IsNetbootTitlePage(ULONG pfn);

// Kernel From Disk (titles/kernel_from_disk.cpp, spec/oxos_internal/54): the flashed kernel hands the console to the OXOS image oxos_settings.ini names; the
// disk kernel takes the record it is handed (KernelEntry's third argument) at its entry.
constexpr ULONG KERNEL_FROM_DISK_HANDED_OVER = 0x80000000; // KernelFromDiskFlags: this kernel was handed the console by a flashed kernel
constexpr ULONG KERNEL_FROM_DISK_BUTTONS_CHECKED = 1;      // the flashed kernel checked X and B (neither was held)
constexpr ULONG KERNEL_FROM_DISK_LOADER = 2;               // the OXOS Loader started this kernel (spec/oxos_internal/55): it acts as the kernel in flash
constexpr ULONG KERNEL_FROM_DISK_STARTED_BY_LOADER = 4;    // the OXOS Loader started OXOS at this power-on: never the stock dashboard (spec 55 §4)
extern volatile ULONG KernelFromDiskFlags;
enum : ULONG { BOOTED_FROM_FLASH = 1, BOOTED_FROM_NETBOOT = 2, BOOTED_FROM_DISK = 3, BOOTED_FROM_LOADER = 4 };
extern ULONG BootedFrom;                  // where this kernel came from at its cold boot: BOOTED_FROM_*
void TakeBootRecords(ULONG Argument);     // kernel entry, cold boot: the hand-over record or the 2BL's boot source
UCHAR *PrepareKernelFromDisk();           // neither X nor B held: the image unpacked, or null
void WriteBootRecord(const UCHAR *Stage); // C:\OXOS\cache\oxos_boot_info.ini; Stage: the image about to get the console
void BootPreparedKernel(UCHAR *Stage);    // neither X nor B held: does not return

} // namespace xk::titles

// The import tracer (titles/title_tracer.cpp, TRACE_IMPORTS builds): its ring of calls, read by the bug check report.
ULONG XkTraceWrap(USHORT ordinal, ULONG target);
constexpr ULONG XK_TRACE_WORDS = 15;    // a ring entry: ordinal, caller, thread, three arguments, result, 32-byte name
constexpr ULONG XK_TRACE_RING = 0x8000; // entries in the ring
constexpr ULONG XK_TRACE_MAX_IMPORTS = 512; // imports that can be traced (a 10-byte stub each)
// TRACE_IMPORTS=2 (128 MB): the ring and the stubs at a fixed physical address near the top of RAM, kept from the memory manager (memory/init.cpp), clear of
// the second GPU instance memory at 0x7FE0000.
constexpr ULONG XK_TRACE_HIGH_PHYSICAL = 0x7C00000;
constexpr ULONG XK_TRACE_HIGH_BYTES = XK_TRACE_RING * XK_TRACE_WORDS * 4 + XK_TRACE_MAX_IMPORTS * 10;
extern "C" volatile ULONG (*XkTraceRing)[XK_TRACE_WORDS];
extern "C" volatile ULONG XkTraceCount;
extern "C" void XkTraceThreadExit(PKTHREAD Thread);
