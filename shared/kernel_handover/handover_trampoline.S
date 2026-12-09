// The kernel hand-over's trampoline (spec/oxos_internal/54 §4; shared/kernel_handover/kernel_handover.h): copied by StageImage's caller (the kernel in flash,
// titles/kernel_from_disk.cpp, or oxos_loader.xbe, spec/oxos_internal/55) into the first page of its staging memory (physical P, at P + 0x100) and entered at
// its identity-mapped address with P as its argument, interrupts off and every device quiesced. It loads its own flat GDT (the running kernel's is left
// behind), turns paging off, runs the copy list (the image's kernel to 0x10000, page 2's records, the splash to 0xC00000), builds the 2BL's page directory at
// 0xF000 (boot/bl.cpp BlMain: 0-256 MB identity and at 0x80000000 with 4 MB pages, 0x300 the directory itself, the NV2A registers uncached, the top 4 MB),
// writes the caches back, sets CR4/CR3/CR0 as the 2BL does and calls KernelEntry('OXOS', keys, record). Like the loaders that taught it (Cromwell's Xromwell,
// Xbox-Linux's xbeboot): its own GDT, paging off, the copies, the caches written back; unlike them it builds the page directory the 2BL builds, and clears
// CR0.TS before fninit (the running kernel's lazy FPU switching leaves it set). The parameter block at P: +0x00 the entry point (virtual), +0x04 the key
// block (physical), +0x08 the record (physical), +0x0C the number of copies, +0x10 the copies {source, destination, bytes} (physical), +0x80 the GDT (null,
// flat code 0x08, flat data 0x10), +0x98 its descriptor. The stack ends at P + 0x1000.
#define TRAMPOLINE_CODE 0x100

#if defined(OXOS_KERNEL)
    // Boot-only data in the kernel (spec/oxos_internal/18): the bytes are only copied into the staging memory at a cold boot, never run here.
    .section .xka$y,"dr"
#else
    .section .rdata,"dr"
#endif
    .globl _OxosHandoverTrampolineStart, _OxosHandoverTrampolineEnd
_OxosHandoverTrampolineStart:
    cli
    movl 4(%esp), %ebx                  // P
    lgdt 0x98(%ebx)
    leal (1f - _OxosHandoverTrampolineStart + TRAMPOLINE_CODE)(%ebx), %eax
    pushl $0x08
    pushl %eax
    lret
1:  movl $0x10, %eax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss
    leal 0x1000(%ebx), %esp
    movl %cr0, %eax                     // paging off (this page is mapped at its own address, so the next fetch is the same byte)
    andl $0x7FFFFFFF, %eax
    movl %eax, %cr0
    jmp 2f
2:  xorl %eax, %eax
    movl %eax, %cr3
    cld
    movl 0x0C(%ebx), %edx               // the copies
    leal 0x10(%ebx), %ebp
3:  testl %edx, %edx
    jz 4f
    movl 0(%ebp), %esi
    movl 4(%ebp), %edi
    movl 8(%ebp), %ecx
    rep movsb
    addl $12, %ebp
    decl %edx
    jmp 3b
4:  movl $0xF000, %edi                  // the page directory, as the 2BL builds it
    xorl %eax, %eax
    movl $1024, %ecx
    rep stosl
    xorl %ecx, %ecx
5:  movl %ecx, %eax
    shll $22, %eax
    orl $0xE3, %eax                     // present, writable, accessed, dirty, 4 MB
    movl %eax, 0xF000(,%ecx,4)
    movl %eax, 0xF800(,%ecx,4)          // the same at 0x80000000
    incl %ecx
    cmpl $0x40, %ecx
    jb 5b
    movl $0xF063, 0xFC00                // entry 0x300: the directory itself
    movl $0xFD0000FB, 0xFFD0            // 0x3F4-0x3F7: the NV2A registers, write-through, uncached
    movl $0xFD4000FB, 0xFFD4
    movl $0xFD8000FB, 0xFFD8
    movl $0xFDC000FB, 0xFFDC
    movl $0xFFC000E3, 0xFFFC            // 0x3FF: the top 4 MB (flash)
    wbinvd
    clts                                // the running kernel's lazy FPU switching leaves CR0.TS set: fninit would fault
    fninit
    movl %cr4, %eax
    orl $0x610, %eax
    movl %eax, %cr4
    movl $0xF000, %eax
    movl %eax, %cr3
    movl $0x80010031, %eax
    movl %eax, %cr0
    pushl 0x08(%ebx)                    // the record
    pushl 0x04(%ebx)                    // the keys
    pushl $0x534F584F                   // 'OXOS'
    call *0x00(%ebx)
6:  hlt
    jmp 6b
_OxosHandoverTrampolineEnd:
