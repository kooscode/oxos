// The disk formatter (spec/oxos_internal/30_disk_format.md), a kernel module (spec/oxos_internal/43): the GPT around the exFAT volume (format_exfat.cpp writes
// the volume) and deleting all partitions. The kernel maps the modules for one format: from its own image at a cold boot, from their cache file while a
// title runs (storage/disk_layout.cpp). Every sector goes out through the caller's DISK_FORMAT_IO.
#include "modules.h"
#include <diagnostics/diagnostics.h>
#include <filesystems/filesystems.h>
#include <runtime/runtime.h>
#include <storage/disk_format.h>

namespace xk::storage {

NTSTATUS WriteZeroSectors(const DISK_FORMAT_IO *Io, PUCHAR Scratch, ULONGLONG Lba, ULONGLONG Count) {
    constexpr ULONG chunk = DISK_FORMAT_SCRATCH / 512;
    memset(Scratch, 0, DISK_FORMAT_SCRATCH);
    while (Count) {
        ULONG n = Count < chunk ? (ULONG)Count : chunk;
        NTSTATUS status = Io->Write(Io->Context, Lba, Scratch, n);
        if (!NT_SUCCESS(status))
            return status;
        Lba += n;
        Count -= n;
    }
    return STATUS_SUCCESS;
}

// --- Deleting all partitions

// The retail FATX partitions' first sectors (X:, Y:, Z:, C:, E:) and the automatic F: of a larger disk (disk_layout.cpp).
static const ULONGLONG FatxPartitionStarts[] = {0x400, 0x177400, 0x2EE400, 0x465400, 0x55F400, 0xEE8AB0};

NTSTATUS DeleteAllPartitions(ULONGLONG DiskSectors, const ULONGLONG *Extra, ULONG ExtraCount, ULONG CountdownSeconds, const DISK_FORMAT_IO *Io,
                             PUCHAR Scratch) {
    NTSTATUS status = WriteZeroSectors(Io, Scratch, 0, DiskSectors < 4096 ? DiskSectors : 4096);
    if (NT_SUCCESS(status) && DiskSectors > 4096)
        status = WriteZeroSectors(Io, Scratch, DiskSectors - 2048, 2048);
    ULONG starts = sizeof(FatxPartitionStarts) / sizeof(FatxPartitionStarts[0]);
    for (ULONG i = 0; i < starts + ExtraCount && NT_SUCCESS(status); i++) {
        ULONGLONG lba = i < 6 ? FatxPartitionStarts[i] : Extra[i - 6];
        if (lba + 128 <= DiskSectors)
            status = WriteZeroSectors(Io, Scratch, lba, 128);
    }
    if (NT_SUCCESS(status)) {
        memset(Scratch, 0, 512);
        memcpy(Scratch, DISK_FORMAT_BLANK_MARKER, sizeof(DISK_FORMAT_BLANK_MARKER));
        StoreLittleEndian32(Scratch + 16, CountdownSeconds);
        status = Io->Write(Io->Context, DISK_FORMAT_MARKER, Scratch, 1);
    }
    return status;
}

// --- The GPT

// 16 bytes from a xorshift generator seeded by Seed, marked as a version 4 GUID.
static void Guid(PUCHAR Out, ULONG *Seed) {
    for (ULONG i = 0; i < 16; i++) {
        *Seed ^= *Seed << 13;
        *Seed ^= *Seed >> 17;
        *Seed ^= *Seed << 5;
        Out[i] = (UCHAR)*Seed;
    }
    Out[7] = (UCHAR)((Out[7] & 0x0F) | 0x40);
    Out[8] = (UCHAR)((Out[8] & 0x3F) | 0x80);
}

// The protective MBR, both GPT headers and both entry arrays (128 entries of 128 bytes), one basic-data partition.
static NTSTATUS WriteGpt(ULONGLONG DiskSectors, ULONGLONG Start, ULONGLONG Sectors, ULONG Serial, const DISK_FORMAT_IO *Io, PUCHAR Scratch) {
    static const UCHAR basicData[16] = {0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
                                        0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7};
    ULONG seed = Serial | 1;
    UCHAR diskGuid[16];
    Guid(diskGuid, &seed);
    // The entry array (32 sectors) at Scratch + 1024.
    PUCHAR entries = Scratch + 1024;
    memset(Scratch, 0, 1024 + 32 * 512);
    memcpy(entries, basicData, 16);
    Guid(entries + 16, &seed);
    StoreLittleEndian64(entries + 32, Start);
    StoreLittleEndian64(entries + 40, Start + Sectors - 1);
    const char label[] = "OXOS";
    for (ULONG i = 0; label[i]; i++)
        StoreLittleEndian16(entries + 56 + 2 * i, (UCHAR)label[i]);
    ULONG entriesCrc = Crc32(entries, 32 * 512);
    // The headers at Scratch + 512 (primary, then rewritten for the backup).
    auto header = [&](ULONGLONG self, ULONGLONG other, ULONGLONG entriesLba) {
        PUCHAR h = Scratch + 512;
        memset(h, 0, 512);
        memcpy(h, "EFI PART", 8);
        StoreLittleEndian32(h + 8, 0x00010000);
        StoreLittleEndian32(h + 12, 92);
        StoreLittleEndian64(h + 24, self);
        StoreLittleEndian64(h + 32, other);
        StoreLittleEndian64(h + 40, 34);
        StoreLittleEndian64(h + 48, DiskSectors - 34);
        memcpy(h + 56, diskGuid, 16);
        StoreLittleEndian64(h + 72, entriesLba);
        StoreLittleEndian32(h + 80, 128);
        StoreLittleEndian32(h + 84, 128);
        StoreLittleEndian32(h + 88, entriesCrc);
        StoreLittleEndian32(h + 16, Crc32(h, 92));
    };
    // The protective MBR at Scratch.
    PUCHAR mbr = Scratch;
    PUCHAR e = mbr + 446;
    e[1] = 0x00;
    e[2] = 0x02;
    e[4] = 0xEE;
    e[5] = e[6] = e[7] = 0xFF;
    StoreLittleEndian32(e + 8, 1);
    StoreLittleEndian32(e + 12, DiskSectors - 1 > 0xFFFFFFFF ? 0xFFFFFFFF : (ULONG)(DiskSectors - 1));
    mbr[510] = 0x55;
    mbr[511] = 0xAA;
    // The backup first (entries before the last sector, then its header), the primary last.
    NTSTATUS status = Io->Write(Io->Context, DiskSectors - 33, entries, 32);
    if (NT_SUCCESS(status)) {
        header(DiskSectors - 1, 1, DiskSectors - 33);
        status = Io->Write(Io->Context, DiskSectors - 1, Scratch + 512, 1);
    }
    if (NT_SUCCESS(status))
        status = Io->Write(Io->Context, 2, entries, 32);
    if (NT_SUCCESS(status)) {
        header(1, DiskSectors - 1, 2);
        status = Io->Write(Io->Context, 0, Scratch, 2); // the MBR and the primary header
    }
    return status;
}

NTSTATUS FormatDiskEXFAT(ULONGLONG DiskSectors, ULONG Serial, ULONG Timestamp, const DISK_FORMAT_FILE *File, const DISK_FORMAT_IO *Io, PUCHAR Scratch,
                         DISK_FORMAT_RESULT *Result) {
    if (DiskSectors < (1ull << 21)) // under 1 GiB: not a disk OXOS formats
        return (NTSTATUS)0xC000000D; // STATUS_INVALID_PARAMETER
    // The partition: from sector 2048 up to the backup GPT (32 sectors of entries and its header), in whole MiB.
    ULONGLONG start = DISK_FORMAT_PARTITION_START, sectors = (DiskSectors - 34 + 1 - start) & ~2047ull;
    NTSTATUS status = filesystems::EXFATFormatVolume(start, sectors, Serial, Timestamp, File, Io, Scratch, Result);
    // The space before the partition (the reserved-area copy included), then the GPT.
    if (NT_SUCCESS(status))
        status = WriteZeroSectors(Io, Scratch, 34, start - 34);
    if (NT_SUCCESS(status))
        status = WriteGpt(DiskSectors, start, sectors, Serial, Io, Scratch);
    return status;
}

} // namespace xk::storage

namespace xk::modules {

NTSTATUS FormatDisk(ULONGLONG DiskSectors, const DISK_FORMAT_FILE *File, const DISK_FORMAT_IO *Io, PUCHAR Scratch) {
    LARGE_INTEGER now;
    KeQuerySystemTime(&now);
    TIME_FIELDS t;
    RtlTimeToTimeFields(&now, &t);
    ULONG stamp = filesystems::EXFATTimestamp(t.Year, t.Month, t.Day, t.Hour, t.Minute, t.Second);
    ULONG serial = (ULONG)now.QuadPart ^ (ULONG)(now.QuadPart >> 32) ^ (ULONG)DiskSectors;
    DISK_FORMAT_RESULT r = {};
    NTSTATUS status = storage::FormatDiskEXFAT(DiskSectors, serial, stamp, File, Io, Scratch, &r);
    XK_SERIAL("disk: formatted as exFAT: %#lx (partition at %llu, %llu sectors, %lu clusters of %lu KB)\n", status, r.PartitionStart, r.PartitionSectors,
              r.ClusterCount, (1ul << r.ClusterShift) >> 10);
    return status;
}

} // namespace xk::modules
