// A page of an extension's own taken away, for the trap handlers of extension_test and chain (export 413, spec/oxos_internal/50 §4.1): an access to it faults,
// the extension's handler puts the page back, and the access runs again.
#pragma once
#include <oxos_sdk.h>

struct TRAP_PAGE {
    volatile ULONG *Page; // a mapping of its own, so its page table entry can change; null before Take
    ULONG Entry;          // the page table entry it had
    ULONG Caught;         // faults on it the handler took
    ULONG Declined;       // traps the handler saw and left to the others

    volatile ULONG &PageTableEntry() const {
        return *(volatile ULONG *)(0xC0000000UL + ((ULONG)Page >> 12 << 2));
    }

    void SetEntry(ULONG Value) const {
        PageTableEntry() = Value;
        __asm__ volatile("invlpg (%0)" ::"r"(Page) : "memory");
    }

    // Maps a page that holds Value and registers the handler. The page and its mapping go with the title.
    NTSTATUS Take(ULONG Value) {
        PVOID memory = MmAllocateContiguousMemory(4096);
        Page = memory ? (volatile ULONG *)MmMapIoSpace(MmGetPhysicalAddress(memory), 4096, PAGE_READWRITE) : nullptr;
        if (!Page)
            return (NTSTATUS)0xC0000017; // STATUS_NO_MEMORY
        *Page = Value;
        Entry = PageTableEntry();
        return oxos_trap_handler(Handle, this);
    }

    // Reads the page while it is away: its value when the handler, and no other, took that one fault.
    ULONG ReadAway() {
        ULONG before = Caught;
        SetEntry(0);
        ULONG value = *Page;
        return Caught == before + 1 ? value : 0;
    }

    static BOOLEAN Handle(OXOS_TRAP_FRAME *Frame, void *Context) {
        auto trap = (TRAP_PAGE *)Context;
        ULONG address;
        __asm__ volatile("movl %%cr2, %0" : "=r"(address));
        if (Frame->Vector != 14 || address - (ULONG)trap->Page >= 4096) {
            trap->Declined++;
            return FALSE;
        }
        trap->Caught++;
        trap->SetEntry(trap->Entry);
        return TRUE;
    }
};
