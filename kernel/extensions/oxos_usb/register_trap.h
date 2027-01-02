// oxos_usb's register trap (spec/oxos_internal/50 §5): one page of the device range taken away from titles. Their accesses to it page-fault into the
// extension's trap handler (export oxos_trap_handler), which emulates each through the given Read and Write; the extension itself reaches the real
// registers through a mapping of its own.
#pragma once
#include <oxos_sdk.h>

namespace register_trap {

// What a title's access reads (Size 1, 2 or 4 bytes at Offset in the page) and writes. Called from the page fault, interrupts off.
using READ = ULONG (*)(ULONG Offset, ULONG Size);
using WRITE = void (*)(ULONG Offset, ULONG Size, ULONG Value);

volatile UCHAR *Trap(ULONG Physical, READ Read, WRITE Write); // the page at Physical taken away; its real registers' mapping, or null when it failed
// The page unknown instructions run over in place of the real registers: uncached, its first STEP_BYTES bytes the trap's own. Untrap forgets it.
constexpr ULONG STEP_BYTES = 0x100;
void SetStepPage(PVOID UncachedPage);
void Untrap();                                                // the page given back, everything Trap made freed
bool ReadPhysical(ULONG Physical, void *Buffer, ULONG Bytes); // title memory (RAM below 0xF8000000) to Buffer; after Trap, at any IRQL
bool WritePhysical(ULONG Physical, const void *Buffer, ULONG Bytes);

} // namespace register_trap
