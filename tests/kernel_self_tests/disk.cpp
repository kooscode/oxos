// Boot self-tests for the IDE disk driver (milestone 3c-1). boot_test.py compares the data read here with the HDD image it attached.
#include <kernel_self_tests.h>
#include <storage/storage.h>
#include <objects/objects.h>
#include <runtime/runtime.h>
#include <core/core.h>

using namespace xk; // the kernel's subsystems as storage::, memory::, ...

volatile ULONG KiTestIdexPartitionSig[6][4]; // first 16 bytes of each partition (0 = whole disk sector 0)
volatile ULONG KiTestIdexBigSum, KiTestIdexBigOk;  // 256 KB read at the start of partition 1 (E:)
volatile ULONG KiTestIdexWriteOk, KiTestIdexIoctlOk, KiTestIdexErrorsOk, KiTestIdexNamesOk, KiTestIdexDone;
volatile ULONG KiTestIdexPassThroughOk, KiTestIdexSecurityAfter; // IDENTIFY word 128 after boot
volatile UCHAR KiTestIdexPassword[32]; // the derived drive password (boot_test.py recomputes it)
// 48-bit addressing (spec/oxos_internal/04_lba48.md): run only on disks past the 28-bit limit. Ran = 1 when the writes were made, 2 when skipped because a
// target sector held other data; Ok = every pattern read back.
volatile ULONG KiTestIdexLba48Ran, KiTestIdexLba48Ok;
volatile ULONG KiTestIdexFolderOk; // exFAT disk: raw access refused where it must be

static NTSTATUS IdexTestRead(PDEVICE_OBJECT dev, PVOID buf, ULONG len, LONGLONG offset, UCHAR major = IRP_MJ_READ);

// Each test sector: 'LB48', its LBA (low, high), the write's tag, then dwords derived from the LBA. The host side (boot_test.py) finds them at exactly LBA *
// 512 in the image.
static void IdexLba48Fill(PULONG p, ULONGLONG lba, ULONG count, ULONG tag) {
    for (ULONG n = 0; n < count; n++, lba++, p += 128) {
        p[0] = 0x3834424C; // "LB48"
        p[1] = (ULONG)lba;
        p[2] = (ULONG)(lba >> 32);
        p[3] = tag;
        for (ULONG i = 4; i < 128; i++)
            p[i] = (ULONG)lba * 2654435761u ^ i;
    }
}

static bool IdexLba48Free(PDEVICE_OBJECT disk, PUCHAR buf, ULONGLONG lba, ULONG count) {
    if (!NT_SUCCESS(IdexTestRead(disk, buf, count * 512, (LONGLONG)lba << 9)))
        return false;
    for (ULONG n = 0; n < count; n++) {
        auto p = (PULONG)(buf + n * 512);
        if (p[0] == 0x3834424C)
            continue;
        for (ULONG i = 0; i < 128; i++) {
            if (p[i])
                return false;
        }
    }
    return true;
}

static void IdexLba48Test(PDEVICE_OBJECT disk, PUCHAR buf) {
    ULONGLONG last = hardware::ide::DiskLengthInSectors - 1;
    // Needs the raw Partition0.
    if (!hardware::ide::DiskSupportsLba48 || hardware::ide::DiskLengthInSectors < 0x20001000 || storage::DiskHasEXFATLayout)
        return;
    struct {
        ULONGLONG lba;
        ULONG count, tag;
    } writes[] = {
        {0x0FFFFFFE, 1, 1}, {0x0FFFFFFF, 1, 2}, {0x10000000, 1, 3}, {0x10000001, 1, 4}, // either side of the limit
        {0x0FFFFF80, 512, 5},      // 256 KB = two 256-sector DMA chunks; the first one reaches past the limit
        {0x0FFFFE00, 256, 6},      // 256 sectors ending just below the limit: the 28-bit count 0 case
        {0x20000000, 256, 7},      // 256 sectors in 48-bit form: count register 0x0100
        {last - 7, 8, 8},          // the last sectors of the disk
    };
    for (auto &w : writes) {
        if (!IdexLba48Free(disk, buf, w.lba, w.count)) {
            KiTestIdexLba48Ran = 2;
            return;
        }
    }
    bool ok = true;
    for (auto &w : writes) {
        IdexLba48Fill((PULONG)buf, w.lba, w.count, w.tag);
        ok &= NT_SUCCESS(IdexTestRead(disk, buf, w.count * 512, (LONGLONG)w.lba << 9, IRP_MJ_WRITE));
    }
    // Writes overlap (the 256 KB one covers the four single sectors): a sector holds the last write's tag.
    for (auto &w : writes) {
        memset(buf, 0, w.count * 512);
        ok &= NT_SUCCESS(IdexTestRead(disk, buf, w.count * 512, (LONGLONG)w.lba << 9));
        for (ULONG n = 0; ok && n < w.count; n++) {
            auto p = (PULONG)(buf + n * 512);
            ULONGLONG lba = w.lba + n;
            ULONG tag = 0;
            for (auto &v : writes) {
                if (lba >= v.lba && lba < v.lba + v.count)
                    tag = v.tag;
            }
            ok = p[0] == 0x3834424C && p[1] == (ULONG)lba && p[2] == (ULONG)(lba >> 32) && p[3] == tag && p[127] == ((ULONG)lba * 2654435761u ^ 127);
        }
    }
    KiTestIdexLba48Ran = 1;
    KiTestIdexLba48Ok = ok;
}

static PDEVICE_OBJECT IdexTestOpen(PCSZ name) {
    OBJECT_STRING s;
    RtlInitAnsiString(&s, name);
    PVOID dev = nullptr;
    return NT_SUCCESS(ObReferenceObjectByName(&s, OBJ_CASE_INSENSITIVE, nullptr, nullptr, &dev)) ? (PDEVICE_OBJECT)dev : nullptr;
}

static NTSTATUS IdexTestRead(PDEVICE_OBJECT dev, PVOID buf, ULONG len, LONGLONG offset, UCHAR major) {
    LARGE_INTEGER o;
    o.QuadPart = offset;
    return IoSynchronousFsdRequest(major, dev, buf, len, &o);
}

static void NTAPI IdexControllerThread(PVOID) {
    // Run after the memory and I/O suites: they measure pool/page balances.
    while (!KiTestMmDone || !KiTestIoDone) {
        LARGE_INTEGER t;
        t.QuadPart = -10 * 10000;
        KeDelayExecutionThread(KernelMode, FALSE, &t);
    }
    auto buf = (PUCHAR)MmAllocateContiguousMemory(0x40000);
    static const char *names[] = {"\\Device\\Harddisk0\\Partition0", "\\Device\\Harddisk0\\Partition1", "\\Device\\Harddisk0\\partition2",
                                  "\\Device\\Harddisk0\\Partition3", "\\Device\\Harddisk0\\Partition4", "\\Device\\Harddisk0\\Partition5"};
    PDEVICE_OBJECT parts[6];
    bool ok = true;
    for (ULONG i = 0; i < 6; i++) {
        parts[i] = IdexTestOpen(names[i]);
        ok &= parts[i] != nullptr;
        if (parts[i] && NT_SUCCESS(IdexTestRead(parts[i], buf, 512, 0))) {
            for (ULONG w = 0; w < 4; w++)
                KiTestIdexPartitionSig[i][w] = ((PULONG)buf)[w];
        }
    }
    // The first partition number the disk's layout does not have (6 on the retail 8 GB disk; a larger one also has F: and G:, spec/oxos_internal/45 §5), and a
    // path under it.
    ULONG absent = 6;
    while (absent < 15 && storage::DiskPartitions[absent].Length)
        absent++;
    char missing[48], missingPath[48];
    snprintf(missing, sizeof(missing), "\\Device\\Harddisk0\\Partition%lu", absent);
    snprintf(missingPath, sizeof(missingPath), "%s\\x", missing);
    OBJECT_STRING s1 = objects::ObjectName(missing), s2 = objects::ObjectName(missingPath);
    PVOID gone;
    KiTestIdexNamesOk = ok && IdexTestOpen(names[1]) == parts[1] && // same device on a second lookup
                        ObReferenceObjectByName(&s1, 0, nullptr, nullptr, &gone) == STATUS_OBJECT_NAME_NOT_FOUND &&
                        ObReferenceObjectByName(&s2, 0, nullptr, nullptr, &gone) == STATUS_OBJECT_PATH_NOT_FOUND;
    ObfDereferenceObject(parts[1]);
    if (!parts[0] || !parts[1] || !parts[2]) {
        KiTestIdexDone = 1;
        return;
    }

    // exFAT disk (spec/oxos_internal/05_exfat_storage_spec.md): folder partitions have no sectors of their own, and Partition0 reaches only the retail reserved
    // area (0-0x7FFFF).
    if (storage::DiskHasEXFATLayout) {
        KiTestIdexFolderOk = IdexTestRead(parts[1], buf, 512, 0) == STATUS_INVALID_DEVICE_REQUEST && IdexTestRead(parts[0], buf, 512,
                             0x80000) == STATUS_INVALID_PARAMETER && IdexTestRead(parts[0], buf, 512, 0x7FE00) == STATUS_SUCCESS;
    }

    // Two 128 KB DMA chunks in one request, buffer from non-contiguous pool pages too.
    memset(buf, 0xCC, 0x40000);
    KiTestIdexBigOk = NT_SUCCESS(IdexTestRead(parts[1], buf, 0x40000, 0));
    ULONG sum = 0;
    for (ULONG i = 0; i < 0x40000 / 4; i++)
        sum += ((PULONG)buf)[i] * (i | 1);
    KiTestIdexBigSum = sum;

    // Write + read back in the unused area before partition 3 (X:), on the test copy of the disk.
    auto pool = (PUCHAR)ExAllocatePoolWithTag(0x2000, 'tsxI'); // crosses a page boundary
    PUCHAR w = pool + 0x200;
    for (ULONG i = 0; i < 0x1000; i++)
        w[i] = (UCHAR)(i * 7 + 3);
    ok = NT_SUCCESS(IdexTestRead(parts[0], w, 0x1000, 0x3F0LL * 512, IRP_MJ_WRITE));
    memset(buf, 0, 0x1000);
    ok &= NT_SUCCESS(IdexTestRead(parts[0], buf, 0x1000, 0x3F0LL * 512));
    for (ULONG i = 0; ok && i < 0x1000; i++)
        ok = buf[i] == (UCHAR)(i * 7 + 3);
    KiTestIdexWriteOk = ok;
    ExFreePool(pool);
    IdexLba48Test(parts[0], buf);

    // IOCTLs.
    PARTITION_INFORMATION pi;
    DISK_GEOMETRY g;
    ULONG ret;
    ok = IoSynchronousDeviceIoControlRequest(IOCTL_DISK_GET_PARTITION_INFO, parts[2], nullptr, 0, &pi, sizeof(pi), &ret, FALSE) == 0 && ret == sizeof(pi) &&
                                             pi.StartingOffset.QuadPart == 0x465400LL * 512 && pi.PartitionLength.QuadPart == 0x1F400000 &&
                                             pi.PartitionNumber == 2;
    ok &= IoSynchronousDeviceIoControlRequest(IOCTL_DISK_GET_DRIVE_GEOMETRY, parts[0], nullptr, 0, &g, sizeof(g), &ret, FALSE) == 0 &&
                                              (ULONGLONG)g.Cylinders.QuadPart == hardware::ide::DiskLengthInSectors && g.BytesPerSector == 512;
    // The partition table request dashboards send (0xCAFEBABE, sub-command 0): both marks, then the table at dword 3 + dword 6 with C: in use at its
    // retail place; another sub-command is refused.
    ULONG query[100] = {}, answer[100] = {};
    ok &= IoSynchronousDeviceIoControlRequest(0xCAFEBABE, parts[0], query, sizeof(query), answer, sizeof(answer), &ret, FALSE) == 0 &&
          answer[0] == 0xCAFEBABE && answer[1] == 0xBABEFACE;
    if (ok) {
        PUCHAR table = (PUCHAR)(answer[3] + answer[6]), shell = table + 0x30 + 0x20;
        ok = memcmp(table, "****PARTINFO****", 16) == 0 && memcmp(shell, "XBOX SHELL C    ", 16) == 0 && *(PULONG)(shell + 0x10) == 0x80000000 &&
             *(PULONG)(shell + 0x14) == 0x465400 && *(PULONG)(shell + 0x18) == 0xFA000;
    }
    query[0] = 1;
    ok &= IoSynchronousDeviceIoControlRequest(0xCAFEBABE, parts[0], query, sizeof(query), answer, sizeof(answer), &ret, FALSE) == STATUS_INVALID_PARAMETER;
    KiTestIdexIoctlOk = ok;

    // Parameter errors: unaligned length/offset, past the end of a partition.
    ok = IdexTestRead(parts[2], buf, 100, 0) == STATUS_INVALID_PARAMETER;
    ok &= IdexTestRead(parts[2], buf, 512, 3) == STATUS_INVALID_PARAMETER;
    ok &= IdexTestRead(parts[2], buf, 1024, 0x1F400000 - 512) == STATUS_INVALID_PARAMETER;
    ok &= IdexTestRead(parts[2], buf, 512, 0x1F400000 - 512) == STATUS_SUCCESS;
    KiTestIdexErrorsOk = ok;

    // IDE pass-through: IDENTIFY DEVICE through Partition0 returns the model the driver reported; the buffer rule.
    ok = parts[0] != nullptr;
    if (ok) {
        ATA_PASS_THROUGH p = {}, q = {};
        p.IdeReg.bCommandReg = 0xEC;
        p.DataBufferSize = 512;
        p.DataBuffer = buf;
        memset(buf, 0, 512);
        ULONG got = 0;
        ok &= IoSynchronousDeviceIoControlRequest(IOCTL_IDE_PASS_THROUGH, parts[0], &p, sizeof(p), &p, sizeof(p), &got, FALSE) == STATUS_SUCCESS &&
                                                  got == sizeof(p);
        ok &= !(p.IdeReg.bCommandReg & 0x81) && HalDiskModelNumber.Length >= 2 && buf[54] == (UCHAR)HalDiskModelNumber.Buffer[1] &&
              buf[55] == (UCHAR)HalDiskModelNumber.Buffer[0];
        KiTestIdexSecurityAfter = buf[256] | buf[257] << 8;
        ok &= IoSynchronousDeviceIoControlRequest(IOCTL_IDE_PASS_THROUGH, parts[0], &p, sizeof(p), &q, sizeof(q), nullptr, FALSE) == STATUS_INVALID_PARAMETER;
        // A failing command still completes the IRP: status ERR comes back in the registers.
        p = {};
        p.IdeReg.bCommandReg = 0xF2; // SECURITY UNLOCK on an unlocked drive (or one without security) is aborted
        p.IdeReg.bHostSendsData = TRUE;
        p.DataBufferSize = 512;
        p.DataBuffer = buf;
        memset(buf, 0, 512);
        ok &= IoSynchronousDeviceIoControlRequest(IOCTL_IDE_PASS_THROUGH, parts[0], &p, sizeof(p), &p, sizeof(p), nullptr, FALSE) == STATUS_SUCCESS;
        KiTestIdexPassThroughOk = ok;
    }
    UCHAR password[32] = {};
    hardware::ide::ComputeDiskPassword(password);
    for (ULONG i = 0; i < 32; i++)
        KiTestIdexPassword[i] = password[i];

    for (ULONG i = 0; i < 6; i++) {
        if (i != 1 && parts[i])
            ObfDereferenceObject(parts[i]);
    }
    MmFreeContiguousMemory(buf);
    KiTestIdexDone = 1;
}

void KiStartIdexSelfTests() {
    core::CreateSystemThread(IdexControllerThread, nullptr, 0, 9);
}
