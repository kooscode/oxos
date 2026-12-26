// Sector reads, IDENTIFY, the kernel's partition view and the on-disk structures the report describes (disk_probe.h, tools/disk_report). Only reads the
// disk: nothing here writes a sector or changes a table.
#include "disk_probe.h"

#include <cstdio>
#include <cstring>

namespace disk_report {

namespace {

constexpr uint32_t FATX_SIGNATURE = 0x58544146; // "FATX" little-endian
constexpr uint32_t IOCTL_IDE_PASS_THROUGH_VALUE = 0x4D028;
constexpr NTSTATUS STATUS_INVALID_PARAMETER_VALUE = (NTSTATUS)0xC000000D;

struct IDEREGS_LOCAL {
    uint8_t Features, SectorCount, SectorNumber, CylLow, CylHigh, DriveHead, Command, HostSendsData;
};
struct ATA_PASS_THROUGH_LOCAL {
    IDEREGS_LOCAL Regs;
    uint32_t DataBufferSize;
    void *DataBuffer;
};
static_assert(sizeof(ATA_PASS_THROUGH_LOCAL) == 0x10, "ATA_PASS_THROUGH is 16 bytes (kernel/src/hardware/ide/ide.h)");

uint32_t Crc32(const void *Data, size_t Size) {
    const auto *p = static_cast<const uint8_t *>(Data);
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < Size; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++)
            crc = crc & 1 ? 0xEDB88320u ^ (crc >> 1) : crc >> 1;
    }
    return ~crc;
}

std::string Format(const char *Fmt, ...) {
    char text[512];
    va_list args;
    va_start(args, Fmt);
    vsnprintf(text, sizeof(text), Fmt, args);
    va_end(args);
    return text;
}

std::string AtaString(const uint8_t *Identify, int FirstWord, int Words) {
    std::string text;
    for (int i = 0; i < Words; i++) {
        int at = (FirstWord + i) * 2;
        text.push_back(static_cast<char>(Identify[at + 1]));
        text.push_back(static_cast<char>(Identify[at]));
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == 0))
        text.pop_back();
    return text;
}

std::string TrimmedField(const uint8_t *Data, size_t Size) {
    size_t n = 0;
    while (n < Size && Data[n] != 0)
        n++;
    while (n && (Data[n - 1] == ' ' || Data[n - 1] == 0))
        n--;
    return std::string(reinterpret_cast<const char *>(Data), n);
}

bool AllZero(const std::vector<uint8_t> &Data) {
    for (uint8_t b : Data) {
        if (b)
            return false;
    }
    return true;
}

NTSTATUS OpenPartition(ULONG Number, HANDLE *Out) {
    char path[48];
    snprintf(path, sizeof(path), "\\Device\\Harddisk0\\Partition%lu", Number);
    ANSI_STRING name;
    OBJECT_ATTRIBUTES attributes;
    IO_STATUS_BLOCK iosb;
    RtlInitAnsiString(&name, path);
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    return NtOpenFile(Out, GENERIC_READ | SYNCHRONIZE, &attributes, &iosb, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_SYNCHRONOUS_IO_NONALERT);
}

// FATX geometry as OXOS's DiskCheckFATXVolume computes it (kernel/src/storage/disk_layout.cpp).
void CheckFatx(const FATX_SUPERBLOCK &Super, uint64_t Length, FATX_CHECK &Out) {
    Out.CheckOk = false;
    if (!Super.Present) {
        Out.CheckDetail = "not a FATX superblock";
        return;
    }
    if (Length < 24) {
        Out.CheckDetail = Format("length %llu sectors < 24", static_cast<unsigned long long>(Length));
        return;
    }
    uint32_t spc = Super.SectorsPerCluster, root = Super.RootCluster;
    if (spc < 8 || spc > 0x10000 || (spc & (spc - 1)) || !root) {
        Out.CheckDetail = Format("sectors per cluster %lu or root cluster %lu out of range", static_cast<unsigned long>(spc),
                                 static_cast<unsigned long>(root));
        return;
    }
    uint64_t bytes = Length << 9;
    uint32_t shift = 12;
    while ((1u << shift) < (spc << 9))
        shift++;
    uint64_t entries64 = (bytes >> shift) + 1;
    uint32_t entries = static_cast<uint32_t>(entries64);
    uint32_t entryShift = entries < 0xFFF0 ? 1 : 2;
    uint64_t fat = (((uint64_t)entries << entryShift) + 0xFFF) & ~0xFFFull;
    if (fat >= bytes - 4096) {
        Out.CheckDetail = Format("FAT of %llu bytes does not fit the %llu-byte volume", static_cast<unsigned long long>(fat),
                                 static_cast<unsigned long long>(bytes));
        return;
    }
    uint64_t clusters = (bytes - 4096 - fat) >> shift;
    if (static_cast<uint64_t>(root - 1) >= clusters || clusters > 0x0FFFFFFF) {
        Out.CheckDetail = Format("root cluster %lu with %llu clusters (limit 0x0FFFFFFF)", static_cast<unsigned long>(root),
                                 static_cast<unsigned long long>(clusters));
        return;
    }
    Out.CheckOk = true;
    Out.CheckDetail = Format("entries=%lu entryBytes=%u fatBytes=%llu clusters=%llu", static_cast<unsigned long>(entries), entryShift,
                             static_cast<unsigned long long>(fat), static_cast<unsigned long long>(clusters));
}

// FATX geometry as OXOS's FATXMountVolume computes it (kernel/src/filesystems/hddfs/volume_fatx.cpp).
void CheckMountFatx(const FATX_SUPERBLOCK &Super, uint64_t Length, uint64_t StartLba, FATX_CHECK &Out) {
    Out.MountOk = false;
    if (!Super.Present) {
        Out.MountDetail = "not a FATX superblock";
        return;
    }
    uint64_t bytes = Length << 9;
    uint32_t spc = Super.SectorsPerCluster, root = Super.RootCluster;
    uint32_t sectorShift = 9;
    bool spcOk = spc && !(spc & (spc - 1)) && spc <= (0x2000000u >> sectorShift);
    uint64_t bytesPerCluster = spcOk ? ((uint64_t)spc << sectorShift) : 0;
    uint32_t clusterShift = 0;
    while (spcOk && (1u << clusterShift) < bytesPerCluster)
        clusterShift++;
    if (!spcOk || bytesPerCluster < 4096) {
        Out.MountDetail = Format("sectors per cluster %lu gives %llu bytes per cluster (< 4096 or not a power of two <= 32 MB)",
                                 static_cast<unsigned long>(spc), static_cast<unsigned long long>(bytesPerCluster));
        return;
    }
    uint32_t entries = static_cast<uint32_t>(bytes >> clusterShift) + 1u;
    uint32_t entryShift = entries < 0xFFF0 ? 1 : 2;
    uint64_t fatBytes = (((uint64_t)entries << entryShift) + 4095) & ~4095ULL;
    if (static_cast<int64_t>(fatBytes) >= static_cast<int64_t>(bytes) - 4096) {
        Out.MountDetail = Format("FAT of %llu bytes does not fit the %llu-byte volume (reserved 4096)", static_cast<unsigned long long>(fatBytes),
                                 static_cast<unsigned long long>(bytes));
        return;
    }
    uint64_t clusters = (bytes - 4096 - fatBytes) >> clusterShift;
    uint32_t numberOfClusters = static_cast<uint32_t>(clusters);
    if (clusters > 0x0FFFFFFF) {
        Out.MountDetail = Format("%llu clusters over the 0x0FFFFFFF limit", static_cast<unsigned long long>(clusters));
        return;
    }
    if (root < 1 || root - 1 >= numberOfClusters) {
        Out.MountDetail = Format("root cluster %lu not in 1..%lu (%llu clusters)", static_cast<unsigned long>(root),
                                 static_cast<unsigned long>(numberOfClusters), static_cast<unsigned long long>(clusters));
        return;
    }
    uint64_t rootOffset = 4096 + fatBytes + (static_cast<uint64_t>(root - 1) << clusterShift);
    Out.MountOk = true;
    Out.FatBytes = fatBytes;
    Out.Clusters = clusters;
    Out.Entries = entries;
    Out.FatEntryShift = entryShift;
    Out.FatLba = StartLba + (4096 >> 9);
    Out.RootLba = StartLba + (rootOffset >> 9);
    Out.MountDetail = Format("entries=%lu entryBytes=%u fatBytes=%llu clusters=%llu fatLba=%llu rootLba=%llu", static_cast<unsigned long>(entries), entryShift,
                             static_cast<unsigned long long>(fatBytes), static_cast<unsigned long long>(clusters),
                             static_cast<unsigned long long>(Out.FatLba), static_cast<unsigned long long>(Out.RootLba));
}

} // namespace

uint16_t Le16(const void *p) {
    const auto *b = static_cast<const uint8_t *>(p);
    return static_cast<uint16_t>(b[0] | b[1] << 8);
}

uint32_t Le32(const void *p) {
    const auto *b = static_cast<const uint8_t *>(p);
    return static_cast<uint32_t>(b[0]) | static_cast<uint32_t>(b[1]) << 8 | static_cast<uint32_t>(b[2]) << 16 | static_cast<uint32_t>(b[3]) << 24;
}

uint64_t Le64(const void *p) {
    return static_cast<uint64_t>(Le32(p)) | static_cast<uint64_t>(Le32(static_cast<const uint8_t *>(p) + 4)) << 32;
}

const char *SectorKind(const void *Sector) {
    const auto *b = static_cast<const uint8_t *>(Sector);
    if (!memcmp(b, "****PARTINFO****", 16))
        return "PARTINFO";
    if (!memcmp(b, "EFI PART", 8))
        return "GPT header";
    if (Le32(b) == FATX_SIGNATURE)
        return "FATX";
    if (!memcmp(b + 3, "EXFAT   ", 8))
        return "exFAT";
    if (!memcmp(b + 3, "NTFS    ", 8))
        return "NTFS";
    if (b[510] == 0x55 && b[511] == 0xAA)
        return "MBR";
    bool zero = true;
    for (size_t i = 0; i < SECTOR_BYTES; i++)
        zero = zero && b[i] == 0;
    return zero ? "empty" : "other";
}

RawDisk::RawDisk() = default;

RawDisk::~RawDisk() {
    Close();
}

void RawDisk::Close() {
    if (handle)
        NtClose(handle);
    handle = nullptr;
}

NTSTATUS RawDisk::Open() {
    if (handle)
        return openStatus;
    openStatus = OpenPartition(0, &handle);
    if (!NT_SUCCESS(openStatus)) {
        handle = nullptr;
        return openStatus;
    }
    IO_STATUS_BLOCK iosb;
    geometryStatus = NtDeviceIoControlFile(handle, nullptr, nullptr, nullptr, &iosb, IOCTL_DISK_GET_DRIVE_GEOMETRY, nullptr, 0, &geometry,
                                           sizeof(geometry));
    if (NT_SUCCESS(geometryStatus))
        sectors = static_cast<uint64_t>(geometry.Cylinders.QuadPart);
    return openStatus;
}

NTSTATUS RawDisk::Read(uint64_t Lba, uint32_t Count, std::vector<uint8_t> &Out, uint32_t *Information) {
    Out.assign(static_cast<size_t>(Count) * SECTOR_BYTES, 0);
    if (Information)
        *Information = 0;
    if (!handle)
        return openStatus;
    if (!Count)
        return STATUS_SUCCESS;
    if (Lba >= (1ULL << 40))
        return STATUS_INVALID_PARAMETER_VALUE;
    LARGE_INTEGER offset;
    offset.QuadPart = static_cast<LONGLONG>(Lba << 9);
    IO_STATUS_BLOCK iosb = {};
    NTSTATUS status = NtReadFile(handle, nullptr, nullptr, nullptr, &iosb, Out.data(), Count * SECTOR_BYTES, &offset);
    if (Information)
        *Information = static_cast<uint32_t>(iosb.Information);
    return status;
}

IDENTIFY_INFO RawDisk::ReadIdentify() {
    IDENTIFY_INFO info = {};
    info.IoctlStatus = STATUS_UNSUCCESSFUL;
    if (!handle)
        return info;
    ATA_PASS_THROUGH_LOCAL request = {};
    std::vector<uint8_t> data(SECTOR_BYTES, 0);
    request.Regs.Command = 0xEC; // IDENTIFY DEVICE
    request.DataBufferSize = SECTOR_BYTES;
    request.DataBuffer = data.data();
    IO_STATUS_BLOCK iosb;
    info.IoctlStatus = NtDeviceIoControlFile(handle, nullptr, nullptr, nullptr, &iosb, IOCTL_IDE_PASS_THROUGH_VALUE, &request, sizeof(request), &request,
                                             sizeof(request));
    info.DeviceStatus = info.IoctlStatus;
    info.StatusRegister = request.Regs.Command;
    info.ErrorRegister = request.Regs.Features;
    if (!NT_SUCCESS(info.IoctlStatus) || (request.Regs.Command & 1)) {
        info.Present = false;
        return info;
    }
    info.Raw = data;
    info.Present = true;
    info.Model = AtaString(data.data(), 27, 20);
    info.Serial = AtaString(data.data(), 10, 10);
    info.Firmware = AtaString(data.data(), 23, 4);
    info.Lba28Sectors = static_cast<uint64_t>(Le16(data.data() + 60 * 2)) | static_cast<uint64_t>(Le16(data.data() + 61 * 2)) << 16;
    info.Lba48Sectors = Le16(data.data() + 100 * 2) | static_cast<uint64_t>(Le16(data.data() + 101 * 2)) << 16 |
                        static_cast<uint64_t>(Le16(data.data() + 102 * 2)) << 32 | static_cast<uint64_t>(Le16(data.data() + 103 * 2)) << 48;
    info.Word83 = Le16(data.data() + 83 * 2);
    info.Word86 = Le16(data.data() + 86 * 2);
    info.Word106 = Le16(data.data() + 106 * 2);
    info.Word117 = Le16(data.data() + 117 * 2);
    info.Word118 = Le16(data.data() + 118 * 2);
    return info;
}

void ProbeKernelPartitions(std::vector<PARTITION_PROBE> &Out) {
    Out.clear();
    for (ULONG n = 0; n < 15; n++) {
        PARTITION_PROBE entry = {};
        entry.Number = n;
        entry.ReadStatus = STATUS_UNSUCCESSFUL;
        HANDLE handle = nullptr;
        entry.OpenStatus = OpenPartition(n, &handle);
        entry.Opened = NT_SUCCESS(entry.OpenStatus);
        if (entry.Opened) {
            IO_STATUS_BLOCK iosb;
            PARTITION_INFORMATION info = {};
            entry.InfoStatus = NtDeviceIoControlFile(handle, nullptr, nullptr, nullptr, &iosb, IOCTL_DISK_GET_PARTITION_INFO, nullptr, 0, &info,
                                                     sizeof(info));
            if (NT_SUCCESS(entry.InfoStatus)) {
                entry.StartBytes = static_cast<uint64_t>(info.StartingOffset.QuadPart);
                entry.LengthBytes = static_cast<uint64_t>(info.PartitionLength.QuadPart);
                entry.HiddenSectors = info.HiddenSectors;
                entry.PartitionNumber = info.PartitionNumber;
                entry.PartitionType = info.PartitionType;
                entry.BootIndicator = info.BootIndicator != 0;
                entry.RecognizedPartition = info.RecognizedPartition != 0;
            }
            std::vector<uint8_t> sector(SECTOR_BYTES, 0);
            LARGE_INTEGER zero = {};
            entry.ReadStatus = NtReadFile(handle, nullptr, nullptr, nullptr, &iosb, sector.data(), SECTOR_BYTES, &zero);
            entry.ReadInformation = static_cast<uint32_t>(iosb.Information);
            if (NT_SUCCESS(entry.ReadStatus))
                entry.FirstSector = sector;
            NtClose(handle);
        }
        Out.push_back(entry);
    }
}

bool ParsePartInfo(const std::vector<uint8_t> &Sector, uint64_t Lba, const std::string &Where, uint64_t DiskSectors, PARTINFO_TABLE &Out) {
    Out = {};
    Out.Lba = Lba;
    Out.Where = Where;
    if (Sector.size() < SECTOR_BYTES || memcmp(Sector.data(), "****PARTINFO****", 16) != 0)
        return false;
    Out.Present = true;
    for (ULONG i = 0; i < 14; i++) {
        const uint8_t *e = Sector.data() + 0x30 + 0x20 * i;
        PARTINFO_ENTRY entry = {};
        entry.Name = TrimmedField(e, 16);
        entry.Flags = Le32(e + 0x10);
        entry.InUse = (entry.Flags & 0x80000000u) != 0;
        entry.Start = static_cast<uint64_t>(Le32(e + 0x14)) | static_cast<uint64_t>(Le16(e + 0x1C)) << 32;
        entry.Length = static_cast<uint64_t>(Le32(e + 0x18)) | static_cast<uint64_t>(Le16(e + 0x1E)) << 32;
        entry.Accepted = entry.InUse && entry.Length && entry.Start < DiskSectors && entry.Length <= DiskSectors - entry.Start;
        Out.Entries.push_back(entry);
    }
    return true;
}

bool ParseMbr(const std::vector<uint8_t> &Sector, MBR_ENTRY Entries[4]) {
    if (Sector.size() < SECTOR_BYTES || Sector[510] != 0x55 || Sector[511] != 0xAA)
        return false;
    for (int i = 0; i < 4; i++) {
        const uint8_t *e = Sector.data() + 446 + 16 * i;
        Entries[i].Boot = e[0];
        Entries[i].Type = e[4];
        Entries[i].Start = Le32(e + 8);
        Entries[i].Sectors = Le32(e + 12);
    }
    return true;
}

void ParseGpt(RawDisk &Disk, uint64_t HeaderLba, GPT_HEADER &Out) {
    Out = {};
    std::vector<uint8_t> header;
    if (!NT_SUCCESS(Disk.ReadSector(HeaderLba, header)))
        return;
    if (memcmp(header.data(), "EFI PART", 8) != 0)
        return;
    Out.Present = true;
    Out.Revision = Le32(header.data() + 8);
    Out.HeaderSize = Le32(header.data() + 12);
    Out.HeaderCrc = Le32(header.data() + 16);
    Out.CurrentLba = Le64(header.data() + 24);
    Out.BackupLba = Le64(header.data() + 32);
    Out.FirstUsable = Le64(header.data() + 40);
    Out.LastUsable = Le64(header.data() + 48);
    memcpy(Out.DiskGuid, header.data() + 56, 16);
    Out.EntryLba = Le64(header.data() + 72);
    Out.NumEntries = Le32(header.data() + 80);
    Out.EntrySize = Le32(header.data() + 84);
    Out.EntriesCrc = Le32(header.data() + 88);
    Out.HeaderCrcComputed = 0;
    if (Out.HeaderSize >= 92 && Out.HeaderSize <= SECTOR_BYTES) {
        std::vector<uint8_t> copy(header.begin(), header.begin() + Out.HeaderSize);
        memset(copy.data() + 16, 0, 4);
        Out.HeaderCrcComputed = Crc32(copy.data(), Out.HeaderSize);
        Out.HeaderCrcOk = Out.HeaderCrcComputed == Out.HeaderCrc;
    }
    if (Out.EntrySize < 128 || Out.EntrySize > 512 || Out.NumEntries == 0 || static_cast<uint64_t>(Out.NumEntries) * Out.EntrySize > 0x10000 ||
        Out.HeaderSize < 92 || Out.HeaderSize > SECTOR_BYTES)
        return;
    uint32_t bytes = static_cast<uint32_t>((static_cast<uint64_t>(Out.NumEntries) * Out.EntrySize + 511) & ~511ULL);
    uint32_t sectors = bytes / SECTOR_BYTES;
    if (Out.EntryLba >= Disk.Sectors())
        return;
    if (!NT_SUCCESS(Disk.Read(Out.EntryLba, sectors, Out.EntriesRaw)))
        return;
    Out.EntriesRaw.resize(static_cast<size_t>(Out.NumEntries) * Out.EntrySize);
    Out.EntriesCrcComputed = Crc32(Out.EntriesRaw.data(), static_cast<size_t>(Out.NumEntries) * Out.EntrySize);
    Out.EntriesCrcOk = Out.EntriesCrcComputed == Out.EntriesCrc;
    for (uint32_t i = 0; i < Out.NumEntries; i++) {
        const uint8_t *e = Out.EntriesRaw.data() + static_cast<size_t>(i) * Out.EntrySize;
        bool typeZero = true;
        for (int b = 0; b < 16; b++)
            typeZero = typeZero && e[b] == 0;
        if (typeZero)
            continue;
        GPT_ENTRY pe = {};
        memcpy(pe.Type, e, 16);
        memcpy(pe.Unique, e + 16, 16);
        pe.Start = Le64(e + 32);
        pe.Last = Le64(e + 40);
        pe.Attributes = Le64(e + 48);
        for (int w = 0; w < 36; w++) {
            uint16_t c = Le16(e + 56 + 2 * w);
            if (!c)
                break;
            pe.Name.push_back(static_cast<char>(c < 128 ? c : '?'));
        }
        Out.Entries.push_back(pe);
    }
}

FATX_SUPERBLOCK ParseFatxSuperblock(const std::vector<uint8_t> &Sector) {
    FATX_SUPERBLOCK out = {};
    if (Sector.size() < SECTOR_BYTES || Le32(Sector.data()) != FATX_SIGNATURE)
        return out;
    out.Present = true;
    out.Serial = Le32(Sector.data() + 4);
    out.SectorsPerCluster = Le32(Sector.data() + 8);
    out.RootCluster = Le32(Sector.data() + 12);
    return out;
}

void AnalyzeFatx(RawDisk &Disk, uint64_t StartLba, const FATX_SUPERBLOCK &Super, uint64_t LengthSectors, const std::string &Source,
                 FATX_CHECK &Out) {
    Out = {};
    Out.LengthSectors = LengthSectors;
    Out.Source = Source;
    CheckFatx(Super, LengthSectors, Out);
    CheckMountFatx(Super, LengthSectors, StartLba, Out);
    if (!Out.MountOk && !Out.CheckOk)
        return;
    uint64_t fatLba, rootLba;
    if (Out.MountOk) {
        fatLba = Out.FatLba;
        rootLba = Out.RootLba;
    } else {
        uint64_t bytes = LengthSectors << 9;
        uint32_t shift = 12;
        while ((1u << shift) < (Super.SectorsPerCluster << 9))
            shift++;
        uint32_t entries = static_cast<uint32_t>(bytes >> shift) + 1;
        uint32_t entryShift = entries < 0xFFF0 ? 1 : 2;
        uint64_t fat = (((uint64_t)entries << entryShift) + 0xFFF) & ~0xFFFull;
        Out.FatLba = StartLba + 8;
        Out.RootLba = StartLba + ((4096 + fat + (static_cast<uint64_t>(Super.RootCluster - 1) << shift)) >> 9);
        Out.FatBytes = fat;
        Out.Entries = entries;
        Out.FatEntryShift = entryShift;
        Out.Clusters = (bytes - 4096 - fat) >> shift;
        fatLba = Out.FatLba;
        rootLba = Out.RootLba;
    }
    if (fatLba + 8 <= Disk.Sectors())
        NT_SUCCESS(Disk.Read(fatLba, 8, Out.FatHead));
    if (rootLba + 8 <= Disk.Sectors() && NT_SUCCESS(Disk.Read(rootLba, 8, Out.Root))) {
        for (size_t at = 0; at + 64 <= Out.Root.size() && Out.RootNames.size() < 64; at += 64) {
            uint8_t len = Out.Root[at];
            if (len == 0xFF || len == 0)
                break;
            if (len == 0xE5)
                continue;
            uint8_t attr = Out.Root[at + 1];
            if (len > 42) {
                Out.RootNames.push_back(Format("bad entry length %u", static_cast<unsigned>(len)));
                break;
            }
            std::string name(reinterpret_cast<const char *>(Out.Root.data() + at + 2), len);
            uint32_t cluster = Le32(Out.Root.data() + at + 0x2C);
            uint32_t size = Le32(Out.Root.data() + at + 0x30);
            Out.RootNames.push_back(Format("%s [attr=0x%02x cluster=%lu size=%lu]", name.c_str(), static_cast<unsigned>(attr),
                                           static_cast<unsigned long>(cluster), static_cast<unsigned long>(size)));
        }
    }
}

EXFAT_INFO ParseExfat(const std::vector<uint8_t> &Sector) {
    EXFAT_INFO out = {};
    if (Sector.size() < SECTOR_BYTES || memcmp(Sector.data() + 3, "EXFAT   ", 8) != 0)
        return out;
    out.Present = true;
    out.VolumeLength = Le64(Sector.data() + 72);
    out.FatOffset = Le32(Sector.data() + 80);
    out.FatLength = Le32(Sector.data() + 84);
    out.ClusterHeapOffset = Le32(Sector.data() + 88);
    out.ClusterCount = Le32(Sector.data() + 92);
    out.RootCluster = Le32(Sector.data() + 96);
    out.Serial = Le32(Sector.data() + 100);
    out.VolumeFlags = Le16(Sector.data() + 106);
    out.BytesPerSectorShift = Sector[108];
    out.SectorsPerClusterShift = Sector[109];
    out.NumberOfFats = Sector[110];
    return out;
}

bool EXFAT_INFO::OxosReservedAreaLeavesData(uint64_t StartLba) const {
    return StartLba >= 2048 || (StartLba + 24 <= 1024 && StartLba + FatOffset >= 2048);
}

bool FitsInDisk(uint64_t Start, uint64_t Length, uint64_t DiskSectors) {
    return Length && Start < DiskSectors && Length <= DiskSectors - Start;
}

} // namespace disk_report
