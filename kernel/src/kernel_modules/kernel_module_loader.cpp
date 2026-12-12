// The kernel module loader and unloader (kernel_modules.h, spec/oxos_internal/43): the modules' image mapped at XK_KERNEL_MODULES_BASE for one launch,
// through a temporary page table, and freed before the title starts. Resident: quick reboots load it too, and so do a disk format and a status lookup
// while a title runs; those share one mapping, which the last user unmaps.
#include <core/core.h>
#include <kernel_modules/kernel_modules.h>
#include <diagnostics/diagnostics.h>
#include <io/io.h>
#include <memory/memory.h>
#include <objects/objects.h>
#include <runtime/runtime.h>
#include <titles/titles.h>

namespace xk::kernel_modules {

const XK_KERNEL_MODULES *Modules;

namespace {

constexpr char CACHE_PATH[] = "\\Device\\Harddisk0\\Partition2\\OXOS\\cache\\oxos_kernel.cache";
constexpr ULONG POOL_TAG = 'mkOX';
constexpr ULONG KERNEL_BASE = 0x80010000;
constexpr ULONG PAGE_RW = PTE_PRESENT | PTE_WRITE | PTE_ACCESSED | PTE_DIRTY;

void ReloadCr3() {
    ULONG cr3;
    __asm__ volatile("mov %%cr3, %0\n\tmov %0, %%cr3" : "=r"(cr3)::"memory");
}

// The image's pages and their page table while it is mapped.
PUCHAR ImagePages;
ULONG *ImageTable;
// The users that have the image mapped (a launch, a disk format, status lookups; LoadKernelModules to UnloadKernelModules): the last one out unmaps it.
ULONG ModuleUsers;
// One thread at a time maps or unmaps the image: a synchronization event used as a lock (signalled: free). A release hands it to the thread that
// waited longest, so no thread is kept out by one that takes it again and again. All zeros at every start (a quick reboot too): LockModules makes it
// at the start's first LoadKernelModules, which the boot or the launch calls before any other thread can.
KEVENT ModulesLock;
// The thread that holds ModulesLock, null: none.
PKTHREAD ModulesMapper;

// Frees the image's pages and takes its mapping away.
void FreeImage() {
    if (Modules) {
        *memory::PdeAddress(XK_KERNEL_MODULES_BASE) = 0;
        ReloadCr3();
    }
    Modules = nullptr;
    if (ImageTable)
        MmFreeContiguousMemory(ImageTable);
    if (ImagePages)
        MmFreeContiguousMemory(ImagePages);
    ImageTable = nullptr;
    ImagePages = nullptr;
}

// Takes ModulesLock, behind the threads already waiting for it (PASSIVE_LEVEL only). False when this thread holds it already: a call that came from
// inside the load itself.
bool LockModules() {
    PKTHREAD self = KeGetCurrentThread();
    if (ModulesMapper == self)
        return false;
    if (!ModulesLock.Header.Size)
        KeInitializeEvent(&ModulesLock, SynchronizationEvent, TRUE);
    KeWaitForSingleObject(&ModulesLock, Executive, KernelMode, FALSE, nullptr);
    ModulesMapper = self;
    return true;
}

void UnlockModules() {
    ModulesMapper = nullptr;
    KeSetEvent(&ModulesLock, 0, FALSE);
}

// The kernel's PE TimeDateStamp: the image must have been linked against this build.
ULONG KernelStamp() {
    auto image = (const UCHAR *)KERNEL_BASE;
    return *(const ULONG *)(image + *(const ULONG *)(image + 0x3C) + 8);
}

// The header in the kernel image (its boot-only pages), or null when the image has none.
const XK_KERNEL_MODULES_HEADER *ImageHeader() {
    ULONG rva = *(const ULONG *)(KERNEL_BASE + XK_KERNEL_MODULES_HEADER_FIELD);
    return rva ? (const XK_KERNEL_MODULES_HEADER *)(KERNEL_BASE + rva) : nullptr;
}

bool IsHeaderValid(const XK_KERNEL_MODULES_HEADER *Header, ULONG Bytes) {
    return Header && Bytes >= sizeof(*Header) && Header->Magic == XK_KERNEL_MODULES_MAGIC && Header->Stamp == KernelStamp() &&
           Header->Base == XK_KERNEL_MODULES_BASE && Header->Size <= XK_KERNEL_MODULES_MAX_BYTES && Bytes == sizeof(*Header) + Header->Size &&
           Header->Entry < Header->Size;
}

// Copies the image into contiguous pages, maps them at XK_KERNEL_MODULES_BASE and takes the table from the entry point.
bool MapImage(const XK_KERNEL_MODULES_HEADER *Header) {
    ULONG *pde = memory::PdeAddress(XK_KERNEL_MODULES_BASE);
    ImagePages = (PUCHAR)MmAllocateContiguousMemory(Header->Size);
    ImageTable = (ULONG *)MmAllocateContiguousMemory(PAGE_SIZE);
    if (!ImagePages || !ImageTable || *pde) {
        XK_SERIAL("modules: no memory or address for the kernel modules\n");
        FreeImage();
        return false;
    }
    memcpy(ImagePages, Header + 1, Header->Size);
    memset(ImageTable, 0, PAGE_SIZE);
    for (ULONG at = 0; at < Header->Size; at += PAGE_SIZE)
        ImageTable[at >> PAGE_SHIFT] = MmGetPhysicalAddress(ImagePages + at) | PAGE_RW;
    *pde = MmGetPhysicalAddress(ImageTable) | PAGE_RW;
    ReloadCr3();
    Modules = ((const XK_KERNEL_MODULES *(*)())(XK_KERNEL_MODULES_BASE + Header->Entry))();
    return true;
}

} // namespace

// --- The cache file, written at a cold boot (boot-only: the image it copies is in the boot-only pages)

#pragma code_seg(".xkb")

void WriteKernelModulesCache() {
    const XK_KERNEL_MODULES_HEADER *header = ImageHeader();
    if (!header)
        return;
    // The extension loader's cache before the kernel modules (2026-11-17): it is gone with them.
    io::DeleteFile("\\Device\\Harddisk0\\Partition2\\OXOS\\cache\\oxos_extension_loader.cache");
    HANDLE file;
    // No cache folder (C:\OXOS\cache is made at every cold boot, before this): nothing to write.
    NTSTATUS status = io::CreateFile(CACHE_PATH, GENERIC_WRITE, 0, FILE_OVERWRITE_IF, FILE_NON_DIRECTORY_FILE, &file);
    if (!NT_SUCCESS(status))
        return;
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER at;
    at.QuadPart = 0;
    status = NtWriteFile(file, nullptr, nullptr, nullptr, &iosb, (PVOID)header, sizeof(*header) + header->Size, &at);
    NtClose(file);
}

#pragma code_seg()

// --- Loading and unloading

// The image mapped from the kernel image or the cache file; false: there is none for this kernel, or no memory.
static bool MapModules() {
    // A cold boot: the copy in the kernel image, still in its boot-only pages.
    if (memory::BootPagesPresent()) {
        const XK_KERNEL_MODULES_HEADER *header = ImageHeader();
        if (header && IsHeaderValid(header, sizeof(*header) + header->Size))
            return MapImage(header);
        XK_SERIAL("modules: none in the kernel image\n");
        return false;
    }
    ULONG got;
    NTSTATUS status;
    auto cache = (const XK_KERNEL_MODULES_HEADER *)titles::ReadOXOSFile(CACHE_PATH, sizeof(XK_KERNEL_MODULES_HEADER) + XK_KERNEL_MODULES_MAX_BYTES, POOL_TAG,
                                                                         &got, &status);
    bool loaded = false;
    if (cache && IsHeaderValid(cache, got))
        loaded = MapImage(cache);
    else
        XK_SERIAL("modules: no cache for this kernel (%#lx): launching without the kernel modules\n", status);
    if (cache)
        ExFreePool((PVOID)cache);
    return loaded;
}

bool LoadKernelModules() {
    if (!LockModules())
        return false;
    bool loaded = Modules || MapModules();
    ModuleUsers += loaded;
    UnlockModules();
    return loaded;
}

void UnloadKernelModules() {
    if (!LockModules())
        return;
    if (!--ModuleUsers)
        FreeImage();
    UnlockModules();
}

} // namespace xk::kernel_modules
