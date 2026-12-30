// oxos_usb's register trap (spec/oxos_internal/50 §5). The kernel maps the device range 0xF8000000-0xFFBFFFFF with 4 MB uncached large pages; the trapped
// page's large page (PDE 0x3FB for the OHCI registers, which it shares with AC'97 and the NIC) is replaced by a page table of 4 KB pages that map the same
// physical pages, the trapped one left not present. A title's access to it then page-faults into Handle: an access of a form the decoder knows
// (shared/x86_access) is emulated through Read and Write; any other instruction runs once over the step page, which holds the registers as Read gives
// them (the trap flag set, interrupts off); at the debug trap after it a write goes to Write and the page is taken away again. Page tables are reached
// through the processor's self map (PTEs at 0xC0000000, PDEs at 0xC0300000).
#include "register_trap.h"
#include <x86_access/x86_access.h>

using namespace oxos::x86_access;

namespace register_trap {

namespace {

constexpr ULONG PAGE_BYTES = 0x1000, LARGE_PAGE_BYTES = 0x400000;
constexpr ULONG DEVICE_FIRST = 0xF8000000, DEVICE_END = 0xFFC00000; // the device range the kernel maps with uncached large pages
constexpr ULONG PTE_PRESENT = 0x01, PTE_WRITE = 0x02, PTE_PWT = 0x08, PTE_PCD = 0x10;
constexpr ULONG DEVICE_PTE_BITS = PTE_PRESENT | PTE_WRITE | PTE_PWT | PTE_PCD;
constexpr ULONG VECTOR_DEBUG = 1, VECTOR_PAGE_FAULT = 14;
constexpr ULONG EFLAGS_TF = 0x100, EFLAGS_IF = 0x200;
constexpr ULONG DR6_SINGLE_STEP = 0x4000;
constexpr ULONG FAULT_WRITE = 0x02; // a page fault's error code: the access was a write

ULONG Page;            // the trapped page's physical (and linear: the device range is identity mapped) address; 0 while none is trapped
READ ReadAccess;       // the owner's Read and Write
WRITE WriteAccess;
ULONG LargePage;       // the 4 MB large page that holds it
ULONG SavedPde;        // that large page's PDE, put back by Untrap
PULONG PageTable;      // the page table that replaces it (1024 PTEs, the trapped one not present), in kept memory
PVOID Alias;           // the extension's mapping of the trapped page
PVOID Window;          // a mapped page whose PTE the physical copies point at any RAM page
ULONG WindowPte;       // that PTE as MmMapIoSpace made it, put back by Untrap
PULONG StepPage;       // the step page: its first STEP_BYTES are free for the registers' values; null: unknown instructions run over the real page
ULONG StepOffset;      // the register the stepped access faulted on
bool StepPending;      // an access is being stepped
bool StepWrites;       // it writes, over the step page
ULONG StepSavedEFlags; // the stopped code's TF and IF, put back after the step

volatile ULONG *PteOf(ULONG Va) {
    return (volatile ULONG *)(0xC0000000 + ((Va >> 12) << 2));
}

volatile ULONG *PdeOf(ULONG Va) {
    return (volatile ULONG *)(0xC0300000 + ((Va >> 22) << 2));
}

void InvalidatePage(ULONG Va) {
    __asm__ volatile("invlpg (%0)" ::"r"(Va) : "memory");
}

ULONG DisableInterrupts() {
    ULONG flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags)::"memory");
    return flags;
}

void RestoreInterrupts(ULONG Flags) {
    if (Flags & EFLAGS_IF)
        __asm__ volatile("sti" ::: "memory");
}

// Every translation of the large page dropped: its 4 KB entries one by one, then the whole TLB (a large page's entry may be cached as one).
void FlushLargePage() {
    for (ULONG va = LargePage; va - LargePage < LARGE_PAGE_BYTES; va += PAGE_BYTES) {
        InvalidatePage(va);
    }
    __asm__ volatile("movl %%cr3, %%eax; movl %%eax, %%cr3" ::: "eax", "memory");
}

ULONG TrappedIndex() {
    return (Page - LargePage) >> 12;
}

uint32_t ReadTrapped(uint32_t Address, uint32_t Size, void *) {
    return ReadAccess(Address - Page, Size);
}

void WriteTrapped(uint32_t Address, uint32_t Size, uint32_t Value, void *) {
    WriteAccess(Address - Page, Size, Value);
}

// A page fault on the trapped page: the access emulated, or stepped over the step page.
bool HandleFault(OXOS_TRAP_FRAME &Frame) {
    ULONG cr2;
    __asm__ volatile("movl %%cr2, %0" : "=r"(cr2));
    if (cr2 - Page >= PAGE_BYTES)
        return false;
    X86_REGISTERS registers = {{Frame.Eax, Frame.Ecx, Frame.Edx, Frame.Ebx, (ULONG)(&Frame.EFlags + 1), Frame.Ebp, Frame.Esi, Frame.Edi}, Frame.EFlags,
                               Frame.Eip};
    X86_MEMORY memory = {ReadTrapped, WriteTrapped, nullptr};
    if (EmulateAccess((const uint8_t *)Frame.Eip, registers, Page, Page + PAGE_BYTES - 1, memory) == X86_EMULATION::DONE) {
        Frame.Eax = registers.General[0];
        Frame.Ecx = registers.General[1];
        Frame.Edx = registers.General[2];
        Frame.Ebx = registers.General[3];
        Frame.Ebp = registers.General[5];
        Frame.Esi = registers.General[6];
        Frame.Edi = registers.General[7];
        Frame.EFlags = registers.EFlags;
        Frame.Eip = registers.Eip;
        return true;
    }
    // Not a form the decoder knows (a push from a register, say): the instruction runs once over the registers' values with interrupts off; the debug trap
    // after it takes the page away.
    StepSavedEFlags = Frame.EFlags;
    Frame.EFlags = (Frame.EFlags | EFLAGS_TF) & ~EFLAGS_IF;
    StepOffset = (cr2 - Page) & ~3u;
    bool overValues = StepPage && StepOffset < STEP_BYTES;
    StepWrites = overValues && (Frame.ErrorCode & FAULT_WRITE);
    for (ULONG offset = 0; overValues && offset < STEP_BYTES; offset += 4) {
        StepPage[offset / 4] = ReadAccess(offset, 4);
    }
    PageTable[TrappedIndex()] = (overValues ? MmGetPhysicalAddress(StepPage) : Page) | DEVICE_PTE_BITS;
    InvalidatePage(Page);
    StepPending = true;
    return true;
}

// A debug trap: the end of a stepped access.
bool HandleStep(OXOS_TRAP_FRAME &Frame) {
    if (!StepPending)
        return false;
    ULONG dr6;
    __asm__ volatile("movl %%dr6, %0" : "=r"(dr6));
    if (!(dr6 & DR6_SINGLE_STEP))
        return false;
    __asm__ volatile("movl %0, %%dr6" ::"r"(dr6 & ~DR6_SINGLE_STEP));
    PageTable[TrappedIndex()] = 0;
    InvalidatePage(Page);
    Frame.EFlags = (Frame.EFlags & ~(EFLAGS_TF | EFLAGS_IF)) | (StepSavedEFlags & (EFLAGS_TF | EFLAGS_IF));
    StepPending = false;
    if (StepWrites)
        WriteAccess(StepOffset, 4, StepPage[StepOffset / 4]);
    return true;
}

BOOLEAN Handle(OXOS_TRAP_FRAME *Frame, void *) {
    if (!Page)
        return FALSE;
    if (Frame->Vector == VECTOR_PAGE_FAULT)
        return HandleFault(*Frame);
    return Frame->Vector == VECTOR_DEBUG && HandleStep(*Frame);
}

// Bytes between Buffer and RAM at Physical, page by page through the window, with interrupts off: titles keep their USB descriptors and buffers in their
// own memory, which the kernel's view of RAM at 0x80000000 does not map.
bool CopyPhysical(ULONG Physical, void *Buffer, ULONG Bytes, bool Write) {
    if (!Window || Physical >= DEVICE_FIRST || Bytes > DEVICE_FIRST - Physical)
        return false;
    auto buffer = (PUCHAR)Buffer;
    ULONG flags = DisableInterrupts();
    volatile ULONG *pte = PteOf((ULONG)Window);
    while (Bytes) {
        ULONG offset = Physical & (PAGE_BYTES - 1), chunk = PAGE_BYTES - offset < Bytes ? PAGE_BYTES - offset : Bytes;
        *pte = (Physical & ~(PAGE_BYTES - 1)) | PTE_PRESENT | PTE_WRITE;
        InvalidatePage((ULONG)Window);
        if (Write)
            memcpy((PUCHAR)Window + offset, buffer, chunk);
        else
            memcpy(buffer, (PUCHAR)Window + offset, chunk);
        buffer += chunk;
        Physical += chunk;
        Bytes -= chunk;
    }
    RestoreInterrupts(flags);
    return true;
}

void FreeAll() {
    if (Window) {
        *PteOf((ULONG)Window) = WindowPte;
        InvalidatePage((ULONG)Window);
        MmUnmapIoSpace(Window, PAGE_BYTES);
        Window = nullptr;
    }
    if (Alias) {
        MmUnmapIoSpace(Alias, PAGE_BYTES);
        Alias = nullptr;
    }
    if (PageTable) {
        MmFreeContiguousMemory(PageTable);
        PageTable = nullptr;
    }
}

} // namespace

volatile UCHAR *Trap(ULONG Physical, READ Read, WRITE Write) {
    if (Page || (Physical & (PAGE_BYTES - 1)) || Physical < DEVICE_FIRST || Physical >= DEVICE_END || !Read || !Write)
        return nullptr;
    // In the kept low memory, where no title claims memory: a page table cannot move while it is in use (spec/oxos_internal/34 §8.2).
    PageTable = (PULONG)MmAllocateContiguousMemoryEx(PAGE_BYTES, 0, OXOS_KEPT_MEMORY_HIGHEST, PAGE_BYTES, PAGE_READWRITE);
    // The alias needs a page table entry of its own: MmMapIoSpace gives an uncached request for the device range its identity address, which is the very
    // page the trap takes away, so the page is mapped as cacheable memory and its entry made uncached here, before any access.
    Alias = MmMapIoSpace(Physical, PAGE_BYTES, PAGE_READWRITE);
    Window = PageTable ? MmMapIoSpace(MmGetPhysicalAddress(PageTable), PAGE_BYTES, PAGE_READWRITE) : nullptr;
    if ((ULONG)Alias == Physical)
        Alias = nullptr; // the identity address after all: not the extension's to unmap
    if (!PageTable || !Alias || !Window) {
        FreeAll();
        return nullptr;
    }
    *PteOf((ULONG)Alias) = Physical | DEVICE_PTE_BITS;
    InvalidatePage((ULONG)Alias);
    WindowPte = *PteOf((ULONG)Window);
    ULONG largePage = Physical & ~(LARGE_PAGE_BYTES - 1);
    for (ULONG i = 0; i < PAGE_BYTES / 4; i++) {
        PageTable[i] = (largePage + (i << 12)) | DEVICE_PTE_BITS;
    }
    PageTable[(Physical - largePage) >> 12] = 0; // the trapped page: not present
    ReadAccess = Read;
    WriteAccess = Write;
    if (!NT_SUCCESS(oxos_trap_handler(Handle, nullptr))) {
        FreeAll();
        return nullptr;
    }
    ULONG flags = DisableInterrupts();
    LargePage = largePage;
    SavedPde = *PdeOf(largePage);
    StepPending = false;
    Page = Physical;
    *PdeOf(largePage) = MmGetPhysicalAddress(PageTable) | PTE_PRESENT | PTE_WRITE;
    FlushLargePage();
    RestoreInterrupts(flags);
    return (volatile UCHAR *)Alias;
}

void Untrap() {
    if (!Page)
        return;
    ULONG flags = DisableInterrupts();
    *PdeOf(LargePage) = SavedPde;
    FlushLargePage();
    Page = 0;
    StepPage = nullptr;
    StepPending = false;
    RestoreInterrupts(flags);
    oxos_trap_handler(nullptr, nullptr);
    FreeAll();
}

void SetStepPage(PVOID UncachedPage) {
    StepPage = (PULONG)UncachedPage;
}

bool ReadPhysical(ULONG Physical, void *Buffer, ULONG Bytes) {
    return CopyPhysical(Physical, Buffer, Bytes, false);
}

bool WritePhysical(ULONG Physical, const void *Buffer, ULONG Bytes) {
    return CopyPhysical(Physical, (void *)Buffer, Bytes, true);
}

} // namespace register_trap
