// Kernel entry from the 2BL (spec/stock/01_boot.md §1):
//   cdecl KernelEntry(arg0, const UCHAR *keys)  -- keys = 16-byte EEPROM key + 16-byte cert key; arg0 = 'OXOS'
//   Kernel From Disk (spec/oxos_internal/54 §4): a flashed OXOS kernel that hands the console over passes a third argument, its record
//   (titles/kernel_from_disk.cpp); from a 2BL that slot is whatever its stack held, so titles::TakeBootRecords checks it before it reads it.
//   from the open image's 2BL, whose key block continues with EEPROM-key HMAC states (spec/stock/01 §5).
// The 2BL's stack lives in memory we are about to wipe, so switch to our own stack first.

#define BOOT_STACK_SIZE 0x3000
// The initialised .data's copy for quick reboots: exactly its size (0x520 on 2026-11-17), as it is resident memory titles count on. Larger .data fails the
// build (tools/check_kernel_layout.py); raise this with it, and check test_memory's free pages.
#define KI_DATA_COPY_SIZE 0x520

    .text
    .globl _KernelEntry
_KernelEntry:
    cli
    // Keep the initialised .data (still untouched here) for quick reboots, so they do not depend on the flash copy (a network-booted kernel's flash bank holds
    // another kernel): DOS-header fields 0x2C (bytes) and 0x34 (start).
    movl 0x8001002C, %ecx
    cmpl $KI_DATA_COPY_SIZE, %ecx
    ja 1f
    movl 0x80010034, %esi
    movl $_KiDataInitCopy, %edi
    cld
    rep movsb
    movl $_KiDataInitCopy, _KiDataInitSource
1:  movl 4(%esp), %edx                          // arg0
    movl 8(%esp), %eax                          // keys
    movl 12(%esp), %ecx                         // a Kernel From Disk hand-over record, or anything
    movl $(_KiBootStack + BOOT_STACK_SIZE - 0x210), %esp   // NPX save area of the idle thread above
    xorl %ebp, %ebp
    pushl %ecx
    pushl %eax
    pushl %edx
    call _KiSystemStartup                       // never returns
1:  hlt
    jmp 1b

// Double-fault and NMI run as hardware task switches (TSS selectors 0x28 / 0x30).
    .globl _KiDoubleFaultTask
_KiDoubleFaultTask:
    movb $0xDF, %al
    outb %al, $0x80
    pushl $8
    call _KiFaultTaskReport
1:  cli
    hlt
    jmp 1b

    .globl _KiNmiTask
_KiNmiTask:
    movb $0xD2, %al
    outb %al, $0x80
    pushl $2
    call _KiFaultTaskReport
1:  cli
    hlt
    jmp 1b

    .section .persist,"aw"
    .p2align 4
    .globl _KiDataInitCopy, _KiDataInitSource
_KiDataInitCopy:
    .space KI_DATA_COPY_SIZE
_KiDataInitSource:                              // 0: use the flash copy (header field 0x30)
    .long 0

    .bss
    .p2align 4
    .globl _KiBootStack
_KiBootStack:
    .space BOOT_STACK_SIZE
