// One x86 instruction that reads or writes memory, emulated against a register file: what oxos_usb's register trap does when a title touches the USB
// controller's registers, which it took away from titles (spec/oxos_internal/50 §5).
//
// The forms: those the XDK's USB library (spec/stock/32 §6.10) and a clang-built title (§12.3) use on the OHCI registers, and their 8- and 16-bit siblings:
// mov to and from memory (also moffs), mov of an immediate, movzx/movsx from memory, test, and the ALU forms add/or/and/sub/xor/cmp with a register or an
// immediate, memory as source or destination. 32-bit addressing only (ModRM, SIB, 8- and 32-bit displacements); the operand-size prefix, the flat segment
// prefixes and lock are accepted. Anything else (push from memory, string instructions, fs/gs, 16-bit addressing) is UNSUPPORTED: the caller then runs the
// instruction itself (the trap's single step). It makes no kernel calls, so the host unit tests run it unchanged (tests/unit/test_x86_access.cpp).
#pragma once
#include <c_library.h> // uint8_t, uint32_t, size_t: from the SDK in an extension, else the standard headers

namespace oxos::x86_access {

// The general registers in the encoding's order, the flags and the instruction pointer.
struct X86_REGISTERS {
    uint32_t General[8]; // EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI
    uint32_t EFlags;     // CF, PF, AF, ZF, SF and OF change as the instruction would change them
    uint32_t Eip;        // the instruction's address; past it once emulated
};

// The trapped range: Read returns Size bytes (1, 2 or 4) at linear Address, Write stores them.
struct X86_MEMORY {
    uint32_t (*Read)(uint32_t Address, uint32_t Size, void *Context);
    void (*Write)(uint32_t Address, uint32_t Size, uint32_t Value, void *Context);
    void *Context;
};

enum class X86_EMULATION {
    DONE,        // emulated: registers, flags and Eip updated
    UNSUPPORTED, // not a form this emulates: nothing changed
    OUTSIDE,     // a supported form whose memory operand is not wholly inside [First, Last]: nothing changed
};

// Emulates the instruction at Code (15 bytes readable) if it is one supported memory access whose operand lies inside [First, Last].
X86_EMULATION EmulateAccess(const uint8_t *Code, X86_REGISTERS &Registers, uint32_t First, uint32_t Last, const X86_MEMORY &Memory);

} // namespace oxos::x86_access
