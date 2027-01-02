// Boot self-tests for the DVD drive, XDVDFS and the RAW file system (milestone 3c-3). boot_test.py attaches an XISO built by tests/mkxiso.py and compares.
#include <kernel_self_tests.h>
#include <hardware/ide/ide.h>
#include <storage/storage.h>
#include <runtime/runtime.h>
#include <titles/titles.h>
#include <core/core.h>

using namespace xk; // the kernel's subsystems as storage::, core::, ...

volatile ULONG KiTestDvdDeviceOk, KiTestDvdBigSum, KiTestDvdBigLength, KiTestDvdReadOk, KiTestDvdDirOk, KiTestDvdErrorsOk, KiTestDvdRawOk, KiTestDvdSortKeyOk,
    KiTestDvdScatterOk, KiTestDvdAttributesOk, KiTestDvdPassThroughOk, KiTestDvdDiscCheckOk, KiTestDvdResetOk, KiTestDiskResetOk, KiTestDvdDone;
volatile char KiTestDvdDirNames[64];
volatile NTSTATUS KiTestDvdStatus[8];

static NTSTATUS DvdOpen(HANDLE *h, PCSZ path, ACCESS_MASK access = GENERIC_READ, ULONG disposition = FILE_OPEN, ULONG options = 0) {
    OBJECT_STRING s;
    RtlInitAnsiString(&s, path);
    OBJECT_ATTRIBUTES a = {nullptr, &s, OBJ_CASE_INSENSITIVE};
    IO_STATUS_BLOCK iosb;
    return NtCreateFile(h, access | SYNCHRONIZE, &a, &iosb, nullptr, 0, FILE_SHARE_READ, disposition, options | FILE_SYNCHRONOUS_IO_NONALERT);
}

// UDF disc (milestone 8, boot_test.py --udf with tests/mkudf.py): fragmented, embedded and 16-bit-name files.
volatile ULONG KiTestUdfVolumeOk, KiTestUdfVobSum, KiTestUdfVobLength, KiTestUdfIfoSum, KiTestUdfSmallOk, KiTestUdfWideOk, KiTestUdfDirOk, KiTestUdfErrorsOk,
    KiTestUdfRelativeOk;
volatile char KiTestUdfDirNames[64];

static ULONG DvdReadAll(PCSZ path, PUCHAR buf, ULONG size, ULONG *got) {
    HANDLE h;
    IO_STATUS_BLOCK iosb;
    *got = 0;
    if (!NT_SUCCESS(DvdOpen(&h, path)))
        return 0;
    ULONG sum = 0;
    if (NtReadFile(h, nullptr, nullptr, nullptr, &iosb, buf, size, nullptr) == 0) {
        *got = iosb.Information;
        for (ULONG i = 0; i < *got; i++)
            sum = sum * 31 + buf[i];
    }
    NtClose(h);
    return sum;
}

static void UdfSuite(PUCHAR buf) {
    ULONG got;
    KiTestUdfVobSum = DvdReadAll("\\Device\\CdRom0\\VIDEO_TS\\VTS_01_1.VOB", buf, 0x50000, &got);
    KiTestUdfVobLength = got;
    KiTestUdfIfoSum = DvdReadAll("\\Device\\CdRom0\\video_ts\\video_ts.ifo", buf, 0x50000, &got);
    DvdReadAll("\\??\\CdRom0:\\VIDEO_TS\\small.txt", buf, 100, &got);
    KiTestUdfSmallOk = got == 9 && memcmp(buf, "hello udf", 9) == 0;
    DvdReadAll("\\Device\\CdRom0\\wide", buf, 100, &got);
    KiTestUdfWideOk = got == 16 && memcmp(buf, "sixteen-bit name", 16) == 0;
    // Volume attributes and a read at an offset.
    HANDLE h;
    IO_STATUS_BLOCK iosb;
    bool ok = DvdOpen(&h, "\\Device\\CdRom0\\readme.txt") == 0;
    if (ok) {
        UCHAR attr[32];
        ok &= NtQueryVolumeInformationFile(h, &iosb, attr, sizeof(attr), FileFsAttributeInformation) == 0 &&
              *(PULONG)(attr + 8) == 4 && memcmp(attr + 12, "UDFX", 4) == 0;
        LARGE_INTEGER off;
        off.QuadPart = 4;
        ok &= NtReadFile(h, nullptr, nullptr, nullptr, &iosb, buf, 100, &off) == 0 && iosb.Information == 9 && buf[0] == 'r' && buf[8] == 'e';
        NtClose(h);
    }
    KiTestUdfVolumeOk = ok;
    // Root enumeration in on-disc order.
    HANDLE hd;
    if (DvdOpen(&hd, "\\Device\\CdRom0\\", FILE_READ_DATA, FILE_OPEN, FILE_DIRECTORY_FILE) == 0) {
        UCHAR e[0x40 + 64];
        ULONG n = 0;
        BOOLEAN restart = TRUE;
        while (NtQueryDirectoryFile(hd, nullptr, nullptr, nullptr, &iosb, e, sizeof(e), FileDirectoryInformation, nullptr, restart) == 0) {
            restart = FALSE;
            if ((*(PULONG)(e + 0x38) & ~(ULONG)FILE_ATTRIBUTE_DIRECTORY) != FILE_ATTRIBUTE_READONLY) // listed as read-only too, a folder with its own bit
                KiTestDvdAttributesOk = 0;
            for (ULONG i = 0; i < *(PULONG)(e + 0x3C) && n < 62; i++)
                KiTestUdfDirNames[n++] = e[0x40 + i];
            KiTestUdfDirNames[n++] = '|';
        }
        KiTestUdfDirOk = n > 0;
        NtClose(hd);
    }
    HANDLE hx;
    ok = DvdOpen(&hx, "\\Device\\CdRom0\\nofile") == STATUS_OBJECT_NAME_NOT_FOUND;
    ok &= DvdOpen(&hx, "\\Device\\CdRom0\\nodir\\x") == STATUS_OBJECT_PATH_NOT_FOUND;
    ok &= DvdOpen(&hx, "\\Device\\CdRom0\\readme.txt", GENERIC_WRITE) == (NTSTATUS)0xC00000A2;
    ok &= DvdOpen(&hx, "\\Device\\CdRom0\\VIDEO_TS", GENERIC_READ, FILE_OPEN, FILE_NON_DIRECTORY_FILE) == (NTSTATUS)0xC00000BA;
    ok &= DvdOpen(&hx, "\\Device\\CdRom0\\readme.txt\\", GENERIC_READ) == (NTSTATUS)0xC0000103;
    KiTestUdfErrorsOk = ok;
    // A file opened relative to its folder's handle, several times over, each read and closed again.
    bool opened = DvdOpen(&hd, "\\Device\\CdRom0\\VIDEO_TS", FILE_READ_DATA, FILE_OPEN, FILE_DIRECTORY_FILE) == 0;
    ok = opened;
    for (ULONG round = 0; ok && round < 4; round++) {
        OBJECT_STRING name;
        RtlInitAnsiString(&name, "small.txt");
        OBJECT_ATTRIBUTES a = {hd, &name, OBJ_CASE_INSENSITIVE};
        ok = NtCreateFile(&hx, GENERIC_READ | SYNCHRONIZE, &a, &iosb, nullptr, 0, FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT) == 0;
        if (ok) {
            ok = NtReadFile(hx, nullptr, nullptr, nullptr, &iosb, buf, 100, nullptr) == 0 && iosb.Information == 9 && memcmp(buf, "hello udf", 9) == 0;
            NtClose(hx);
        }
    }
    if (opened)
        NtClose(hd);
    KiTestUdfRelativeOk = ok;
}

static void NTAPI DvdControllerThread(PVOID) {
    while (!KiTestFATXDone) {
        LARGE_INTEGER t;
        t.QuadPart = -10 * 10000;
        KeDelayExecutionThread(KernelMode, FALSE, &t);
    }
    IO_STATUS_BLOCK iosb;
    OBJECT_STRING name;
    RtlInitAnsiString(&name, "\\Device\\CdRom0");
    PVOID dev = nullptr;
    bool ok = ObReferenceObjectByName(&name, 0, nullptr, nullptr, &dev) == 0;
    ok &= ok && IoSynchronousDeviceIoControlRequest(IOCTL_CDROM_CHECK_VERIFY, (PDEVICE_OBJECT)dev, nullptr, 0, nullptr, 0, nullptr, FALSE) == 0;
    KiTestDvdDeviceOk = ok;
    // SCSI pass-through as the stock kernel answers it (spec/stock/04c §1.1): a command the drive refuses gives its 18 sense bytes in the output buffer and
    // succeeds with 18; one that works gives Information 0; the caller's structure is never written; an output buffer of 1 to 17 bytes is refused.
    if (ok) {
        struct {
            USHORT Length;
            UCHAR ScsiStatus, PathId, TargetId, Lun, CdbLength, SenseInfoLength, DataIn, Pad[3];
            ULONG DataTransferLength, TimeOutValue;
            PVOID DataBuffer;
            ULONG SenseInfoOffset;
            UCHAR Cdb[16];
        } p = {};
        alignas(4) UCHAR data[36], sense[18] = {};
        ULONG returned = 0x5555;
        p.Length = sizeof(p);
        p.ScsiStatus = 0x77; // never written: still 0x77 afterwards
        p.DataIn = 1;
        p.DataTransferLength = 8;
        p.DataBuffer = data;
        p.Cdb[0] = 0xFF; // no such command: ILLEGAL REQUEST
        bool pass = IoSynchronousDeviceIoControlRequest(0x4D014, (PDEVICE_OBJECT)dev, &p, sizeof(p), sense, sizeof(sense), &returned, FALSE) == 0 &&
                    returned == 18 && (sense[2] & 0x0F) == 5 && p.ScsiStatus == 0x77 && p.DataTransferLength == 8;
        p.Cdb[0] = 0x12; // INQUIRY, 36 bytes
        p.Cdb[4] = 36;
        p.DataTransferLength = 36;
        returned = 0x5555;
        pass &= IoSynchronousDeviceIoControlRequest(0x4D014, (PDEVICE_OBJECT)dev, &p, sizeof(p), sense, sizeof(sense), &returned, FALSE) == 0 &&
                returned == 0 && p.ScsiStatus == 0x77 && p.DataTransferLength == 36;
        pass &= IoSynchronousDeviceIoControlRequest(0x4D014, (PDEVICE_OBJECT)dev, &p, sizeof(p), sense, 10, &returned, FALSE) == STATUS_INVALID_PARAMETER;
        KiTestDvdPassThroughOk = pass;
        // A title's disc check with no disc (spec/oxos_internal/25 §8), with a drive and without one: answered for a title on the hard disk only; any other
        // command fails.
        auto modeSense = [&](UCHAR page) {
            memset(p.Cdb, 0, sizeof(p.Cdb));
            memset(data, 0, sizeof(data));
            p.Cdb[0] = 0x5A;
            p.Cdb[2] = page;
            p.Cdb[8] = 28;
            p.DataTransferLength = 28;
            return IoSynchronousDeviceIoControlRequest(0x4D014, (PDEVICE_OBJECT)dev, &p, sizeof(p), nullptr, 0, nullptr, FALSE);
        };
        const NTSTATUS noMedia = (NTSTATUS)0xC0000013;
        UCHAR onHardDisk = titles::TitleOnHardDisk;
        ULONG absent = hardware::ide::DvdAbsentReason;
        bool check = true;
        hardware::ide::KiTestDvdTrayEmpty = 1;
        for (ULONG drive = 0; drive < 2; drive++) {
            hardware::ide::DvdAbsentReason = drive;
            titles::TitleOnHardDisk = 0;
            check &= modeSense(0x3E) == noMedia;
            titles::TitleOnHardDisk = 1;
            check &= modeSense(0x3E) == 0 && data[10] == 1 && data[11] == 1 && data[12] == 1;
            check &= modeSense(0x2A) == noMedia;
            // The kernel's own authentication of the disc (IOCTL_CDROM_AUTHENTICATE_DISK) still finds none.
            check &= IoSynchronousDeviceIoControlRequest(0x24080, (PDEVICE_OBJECT)dev, nullptr, 0, nullptr, 0, nullptr, FALSE) == noMedia;
        }
        hardware::ide::KiTestDvdTrayEmpty = 0;
        hardware::ide::DvdAbsentReason = absent;
        titles::TitleOnHardDisk = onHardDisk;
        KiTestDvdDiscCheckOk = check;
        // Resets (spec/stock/29 §4): a command the drive does not answer gets a DEVICE RESET and runs again once the drive is back; when that happens five
        // times in a row the request ends with STATUS_DISK_RESET_FAILED, and the drive answers the next one.
        auto checkVerify = [&] {
            return IoSynchronousDeviceIoControlRequest(IOCTL_CDROM_CHECK_VERIFY, (PDEVICE_OBJECT)dev, nullptr, 0, nullptr, 0, nullptr, FALSE);
        };
        ULONG before = hardware::ide::KiTestIdeResets;
        hardware::ide::KiTestForceDvdTimeouts = 1;
        bool reset = checkVerify() == 0 && hardware::ide::KiTestIdeResets == before + 1;
        hardware::ide::KiTestForceDvdTimeouts = 5;
        reset &= checkVerify() == (NTSTATUS)0xC000016B;
        hardware::ide::KiTestForceDvdTimeouts = 0;
        reset &= checkVerify() == 0;
        KiTestDvdResetOk = reset;
        // The disk: a chunk it is not ready for gets SRST and is read again once the disk is back.
        OBJECT_STRING diskName;
        RtlInitAnsiString(&diskName, "\\Device\\Harddisk0\\Partition0");
        PVOID disk = nullptr;
        auto sector = (PUCHAR)ExAllocatePoolWithTag(512, 'tsvD');
        if (sector && ObReferenceObjectByName(&diskName, 0, nullptr, nullptr, &disk) == 0) {
            LARGE_INTEGER at = {};
            before = hardware::ide::KiTestIdeResets;
            hardware::ide::KiTestForceDiskTimeouts = 1;
            KiTestDiskResetOk = IoSynchronousFsdRequest(IRP_MJ_READ, (PDEVICE_OBJECT)disk, sector, 512, &at) == 0 &&
                                hardware::ide::KiTestIdeResets > before;
            ObfDereferenceObject(disk);
        }
        if (sector)
            ExFreePool(sector);
    }
    if (dev)
        ObfDereferenceObject(dev);

    // A 300 KB file: three DMA chunks of 128 KB and a partial last sector.
    auto buf = (PUCHAR)ExAllocatePoolWithTag(0x50000, 'tsvD');
    {
        HANDLE hr;
        UCHAR attr[32];
        if (buf && DvdOpen(&hr, "\\Device\\CdRom0\\", FILE_READ_DATA, FILE_OPEN, FILE_DIRECTORY_FILE) == 0) {
            bool udf = NtQueryVolumeInformationFile(hr, &iosb, attr, sizeof(attr), FileFsAttributeInformation) == 0 && memcmp(attr + 12, "UDFX",
                       4) == 0;
            NtClose(hr);
            if (udf) {
                UdfSuite(buf);
                ExFreePool(buf);
                KiTestDvdDone = 1;
                return;
            }
        }
    }
    HANDLE h;
    KiTestDvdStatus[0] = DvdOpen(&h, "\\??\\CdRom0:\\media\\big.bin");
    if (buf && NT_SUCCESS(KiTestDvdStatus[0])) {
        ULONG std[6];
        NtQueryInformationFile(h, &iosb, std, sizeof(std), FileStandardInformation);
        // A disc file reads as read-only whatever its directory entry holds (0 on this disc), as on the stock kernel (spec/stock/04c).
        ULONG net[14] = {};
        KiTestDvdAttributesOk = NtQueryInformationFile(h, &iosb, net, sizeof(net), FileNetworkOpenInformation) == 0 && net[12] == FILE_ATTRIBUTE_READONLY;
        KiTestDvdStatus[1] = NtReadFile(h, nullptr, nullptr, nullptr, &iosb, buf, 0x50000, nullptr);
        ok = KiTestDvdStatus[1] == 0;
        ULONG n = iosb.Information, sum = 0;
        for (ULONG i = 0; i < n; i++)
            sum = sum * 31 + buf[i];
        KiTestDvdBigSum = sum;
        KiTestDvdBigLength = n;
        ok &= n == std[2] && NtReadFile(h, nullptr, nullptr, nullptr, &iosb, buf, 1, nullptr) == STATUS_END_OF_FILE;
        NtClose(h);
        // Small file through a relative-to-root path and an odd offset.
        HANDLE h2;
        ok &= DvdOpen(&h2, "\\Device\\CdRom0\\MEDIA\\a.txt") == 0;
        LARGE_INTEGER off;
        off.QuadPart = 6;
        ok &= NtReadFile(h2, nullptr, nullptr, nullptr, &iosb, buf, 100, &off) == 0 && iosb.Information == 3 && buf[0] == 'd' && buf[2] == 'd';
        // The physical sort key as titles' libraries read it (spec/oxos_internal/25 §1): volume name "GDFX", then the start sector at FsContext + 0, which must
        // be the file's sector (FileInternalInformation).
        {
            UCHAR attr[32];
            ULONG internal[2] = {};
            PFILE_OBJECT fo;
            bool key = NtQueryVolumeInformationFile(h2, &iosb, attr, sizeof(attr), FileFsAttributeInformation) == 0 &&
                       *(PULONG)(attr + 8) == 4 && memcmp(attr + 12, "GDFX", 4) == 0 &&
                       NtQueryInformationFile(h2, &iosb, internal, sizeof(internal), FileInternalInformation) == 0 &&
                       internal[0] && ObReferenceObjectByHandle(h2, &IoFileObjectType, (PVOID *)&fo) == 0;
            if (key) {
                key = *(PULONG)fo->FsContext == internal[0];
                ObfDereferenceObject(fo);
            }
            KiTestDvdSortKeyOk = key;
        }
        NtClose(h2);
        ok &= DvdOpen(&h2, "\\Device\\CdRom0\\media\\Sub\\deep.txt") == 0;
        NtClose(h2);
        KiTestDvdReadOk = ok;
        // A scatter read of a disc file: two pages filled in reverse order hold what a plain read of the same place does.
        auto pages = (PUCHAR)MmAllocateContiguousMemory(4 * PAGE_SIZE);
        bool scatter = pages && DvdOpen(&h2, "\\Device\\CdRom0\\media\\big.bin", GENERIC_READ, FILE_OPEN, FILE_NO_INTERMEDIATE_BUFFERING) == 0;
        if (scatter) {
            FILE_SEGMENT_ELEMENT segments[3] = {};
            segments[0].Buffer = pages + PAGE_SIZE;
            segments[1].Buffer = pages;
            off.QuadPart = 0x800;
            scatter = NtReadFileScatter(h2, nullptr, nullptr, nullptr, &iosb, segments, 2 * PAGE_SIZE, &off) == 0 && iosb.Information == 2 * PAGE_SIZE &&
                      NtReadFile(h2, nullptr, nullptr, nullptr, &iosb, pages + 2 * PAGE_SIZE, 2 * PAGE_SIZE, &off) == 0 &&
                      memcmp(pages + PAGE_SIZE, pages + 2 * PAGE_SIZE, PAGE_SIZE) == 0 && memcmp(pages, pages + 3 * PAGE_SIZE, PAGE_SIZE) == 0;
            NtClose(h2);
        }
        if (pages)
            MmFreeContiguousMemory(pages);
        KiTestDvdScatterOk = scatter;
    }

    // Root enumeration: the entries in the order they lie in the directory's table on the disc (boot_test.py compares with tests/mkxiso.py's layout).
    HANDLE hd;
    KiTestDvdStatus[2] = DvdOpen(&hd, "\\Device\\CdRom0\\", FILE_READ_DATA, FILE_OPEN, FILE_DIRECTORY_FILE);
    if (NT_SUCCESS(KiTestDvdStatus[2])) {
        UCHAR e[0x40 + 64];
        ULONG n = 0;
        BOOLEAN restart = TRUE;
        for (;;) {
            NTSTATUS qs = NtQueryDirectoryFile(hd, nullptr, nullptr, nullptr, &iosb, e, sizeof(e), FileDirectoryInformation, nullptr, restart);
            KiTestDvdStatus[4 + (restart ? 0 : 1)] = qs;
            if (qs)
                break;
            restart = FALSE;
            for (ULONG i = 0; i < *(PULONG)(e + 0x3C) && n < 62; i++)
                KiTestDvdDirNames[n++] = e[0x40 + i];
            KiTestDvdDirNames[n++] = '|';
        }
        KiTestDvdDirOk = n > 0;
        NtClose(hd);
    }

    // Read-only media and lookup errors.
    HANDLE hx;
    constexpr NTSTATUS ACCESS_DENIED = (NTSTATUS)0xC0000022; // what the stock kernel answers a create or an open for writing on a game disc
    ok = DvdOpen(&hx, "\\Device\\CdRom0\\nofile") == STATUS_OBJECT_NAME_NOT_FOUND;
    ok &= DvdOpen(&hx, "\\Device\\CdRom0\\nofile", GENERIC_READ, FILE_OPEN_IF) == STATUS_OBJECT_NAME_NOT_FOUND;
    ok &= DvdOpen(&hx, "\\Device\\CdRom0\\nodir\\x") == STATUS_OBJECT_PATH_NOT_FOUND;
    ok &= DvdOpen(&hx, "\\Device\\CdRom0\\new.txt", GENERIC_READ, FILE_CREATE) == ACCESS_DENIED;
    ok &= DvdOpen(&hx, "\\Device\\CdRom0\\AAA.txt", GENERIC_WRITE) == ACCESS_DENIED;
    ok &= DvdOpen(&hx, "\\Device\\CdRom0\\media", GENERIC_READ, FILE_OPEN, FILE_NON_DIRECTORY_FILE) == (NTSTATUS)0xC00000BA;
    KiTestDvdErrorsOk = ok;

    // RAW: the whole disk (Partition0) never carries a file system; read the sector the IDE suite wrote.
    HANDLE hr = nullptr;
    KiTestDvdStatus[3] = DvdOpen(&hr, "\\Device\\Harddisk0\\Partition0", GENERIC_READ | GENERIC_WRITE);
    ok = KiTestDvdStatus[3] == 0;
    LARGE_INTEGER off;
    off.QuadPart = 0x3F0LL * 512;
    ok &= ok && NtReadFile(hr, nullptr, nullptr, nullptr, &iosb, buf, 512, &off) == 0 && buf[1] == 10 && buf[2] == 17;
    ok &= ok && NtReadFile(hr, nullptr, nullptr, nullptr, &iosb, buf, 100, &off) == STATUS_INVALID_PARAMETER;
    if (hr)
        NtClose(hr);
    ok &= DvdOpen(&hx, "\\Device\\Harddisk0\\Partition0\\file") == STATUS_OBJECT_PATH_NOT_FOUND;
    KiTestDvdRawOk = ok;
    if (buf)
        ExFreePool(buf);
    KiTestDvdDone = 1;
}

void KiStartDvdSelfTests() {
    core::CreateSystemThread(DvdControllerThread, nullptr, 0, 9);
}
