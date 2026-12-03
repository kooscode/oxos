// SPDX-License-Identifier: MIT
// What the compiler calls for C++ in an extension (spec/oxos_internal/34 §8.3): new and delete on the kernel's pool, and the call an abstract class's empty
// slot makes. In lib/oxos_sdk.lib, one section per function: an extension links only the ones its code needs, and a C extension none.
#include <oxos_sdk.h>

using SizeType = decltype(sizeof(0)); // size_t, which the SDK's headers do not name

// The pool tag of an extension's new: "OXnw" in a pool dump.
static constexpr ULONG NEW_TAG = 0x776E584FUL;
// The bug check when a pure virtual function is called (an abstract class's slot, reached during its construction or destruction): "PURE".
static constexpr ULONG PURE_VIRTUAL_CALL = 0x50555245UL;

void *operator new(SizeType Size) {
    return ExAllocatePoolWithTag(Size ? Size : 1, NEW_TAG); // null when the pool has no room: the compiler checks before constructing (-fcheck-new)
}

void *operator new[](SizeType Size) {
    return operator new(Size);
}

void operator delete(void *Memory) {
    if (Memory)
        ExFreePool(Memory);
}

void operator delete[](void *Memory) {
    operator delete(Memory);
}

void operator delete(void *Memory, SizeType) {
    operator delete(Memory);
}

void operator delete[](void *Memory, SizeType) {
    operator delete(Memory);
}

extern "C" int __cdecl _purecall(void) {
    KeBugCheckEx(PURE_VIRTUAL_CALL, 0, 0, 0, 0);
    return 0;
}
