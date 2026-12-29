// HDDFS file transfers: how one run of a read or write is cut into disk commands (spec/stock/04b, "Read / write"). Pure arithmetic and one loop step,
// shared by dispatch.cpp and its host test (tests/unit/test_hddfs_read_plan.cpp), so the test runs the code the kernel runs.
#pragma once
#include <runtime/types.h>

namespace xk::filesystems {

enum HDDFS_PIECE {
    HDDFS_PIECE_CACHE,  // through the block cache (the caller cuts the piece at the end of its block)
    HDDFS_PIECE_DIRECT, // the whole run straight between the disk and the caller's buffer: sector-aligned start and length
    HDDFS_PIECE_HEAD,   // a read's bytes up to the next sector boundary, through the cache; the whole sectors after them are the next piece
    HDDFS_PIECE_MIDDLE, // a read's whole sectors, one disk command straight into the caller's buffer; the bytes after them are a later piece
};

struct HDDFS_PLAN {
    HDDFS_PIECE Kind;
    ULONG Length; // bytes of this piece (CACHE: the whole run, to be cut at the end of its block)
};

// Decides the first piece of a run. disk: the run's disk offset (its low 32 bits are enough), run: its length, mask: sector size - 1, block: the cache block
// size (a multiple of the sector size), directBuffer: the disk may fill the caller's buffer itself (it is 4-aligned and the processor need not write it).
// A read with a direct buffer sends its whole sectors to the disk in one command and uses the cache for the bytes before and after them, but only when at
// least a block of whole sectors is left: a shorter read is better served by the cache. A write goes straight to the disk only when it is sector-aligned
// throughout.
static inline HDDFS_PLAN HDDFSPlanRun(ULONG disk, ULONG run, ULONG mask, ULONG block, bool directBuffer, bool write) {
    if (directBuffer && !(disk & mask) && !(run & mask))
        return {HDDFS_PIECE_DIRECT, run};
    if (write || !directBuffer)
        return {HDDFS_PIECE_CACHE, run};
    if (disk & mask) {
        ULONG head = (mask + 1) - (disk & mask);
        if (run >= head && run - head >= block) // run >= head first: the unsigned subtraction must not wrap
            return {HDDFS_PIECE_HEAD, head};
        return {HDDFS_PIECE_CACHE, run};
    }
    ULONG whole = run & ~mask;
    if (whole >= block)
        return {HDDFS_PIECE_MIDDLE, whole};
    return {HDDFS_PIECE_CACHE, run};
}

constexpr ULONG HDDFS_TOUCH_PAGE_SIZE = 0x1000; // the processor's page (dispatch.cpp checks it against PAGE_SIZE)

// Calls touch(address) once for each page of the range buffer..buffer+bytes, with the first address of the range inside that page: the caller reads and
// writes back that one byte, which commits a page the title only reserved.
template <class Touch>
static inline void HDDFSTouchPages(PUCHAR buffer, ULONG bytes, Touch &&touch) {
    PUCHAR end = buffer + bytes;
    for (PUCHAR p = buffer; p < end; p = (PUCHAR)(((ULONG_PTR)p + HDDFS_TOUCH_PAGE_SIZE) & ~(ULONG_PTR)(HDDFS_TOUCH_PAGE_SIZE - 1)))
        touch(p);
}

// One step of HDDFSTransfer's loop: transfers the first piece of a run (physically consecutive clusters, at most the rest of the request) and sets used to
// the bytes it handled. Env supplies the volume's side:
//   static constexpr ULONG BLOCK;                                           the cache block size
//   void TouchByte(PUCHAR address);                                         reads and writes back one byte so a reserved page is committed
//   NTSTATUS Direct(bool write, LONGLONG disk, PUCHAR buffer, ULONG bytes); one disk command between the disk and the buffer
//   NTSTATUS Cache(bool write, LONGLONG disk, PUCHAR buffer, ULONG bytes);  bytes inside one cache block, copied through it
// The disk's transfer cannot commit a page the title only reserved (a title may commit its pages from its exception handler as the processor first touches
// them); the copy out of the cache could. A piece sent straight to the disk that used to be copied therefore touches its pages first.
template <class Env>
static inline NTSTATUS HDDFSTransferRun(Env &env, LONGLONG disk, ULONG run, PUCHAR buffer, bool throughCache, bool write, ULONG mask, ULONG &used) {
    bool directBuffer = !throughCache && !((ULONG)(ULONG_PTR)buffer & 3);
    HDDFS_PLAN plan = HDDFSPlanRun((ULONG)disk, run, mask, Env::BLOCK, directBuffer, write);
    used = plan.Length;
    if (plan.Kind == HDDFS_PIECE_DIRECT || plan.Kind == HDDFS_PIECE_MIDDLE) {
        if (plan.Kind == HDDFS_PIECE_MIDDLE) {
            HDDFSTouchPages(buffer, used, [&env](PUCHAR address) {
                env.TouchByte(address);
            });
        }
        return env.Direct(write, disk, buffer, used);
    }
    ULONG room = Env::BLOCK - (ULONG)(disk & (Env::BLOCK - 1));
    if (used > room)
        used = room;
    return env.Cache(write, disk, buffer, used);
}

} // namespace xk::filesystems
