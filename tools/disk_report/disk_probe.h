// Reading the hard disk's sectors and the on-disk structures of a disk OXOS does not mount (disk_probe.cpp; tools/disk_report).
#pragma once

#include <oxos_kernel.h>

#include <string>
#include <vector>

namespace disk_report {

// One 512-byte sector: the Xbox hard disk's and OXOS's sector size (spec/oxos_internal/45).
constexpr uint32_t SECTOR_BYTES = 512;

// Little-endian integers at p (no unaligned loads: the buffers are byte vectors).
uint16_t Le16(const void *p);
uint32_t Le32(const void *p);
uint64_t Le64(const void *p);

// What a sector starts as: "FATX", "exFAT", "NTFS", "PARTINFO", "GPT header", "MBR", "empty", "other".
const char *SectorKind(const void *Sector);

// ATA IDENTIFY DEVICE (0xEC) through Partition0's IOCTL_IDE_PASS_THROUGH (spec/stock/04 §5).
struct IDENTIFY_INFO {
    NTSTATUS IoctlStatus;
    NTSTATUS DeviceStatus; // the IDE status register after the command (bit 0: error)
    uint16_t StatusRegister;
    uint16_t ErrorRegister;
    bool Present; // 512 bytes of IDENTIFY data came back
    std::string Model, Serial, Firmware;
    uint64_t Lba28Sectors, Lba48Sectors;
    uint16_t Word83, Word86, Word106, Word117, Word118;
    std::vector<uint8_t> Raw;
};

// The whole disk through \Device\Harddisk0\Partition0: bytes are disk sectors on a FATX or foreign disk; on an exFAT layout OXOS maps
// Partition0's first 0x80000 bytes to disk sectors 1024-2047 (spec/oxos_internal/05 §4) and refuses the rest.
class RawDisk {
public:
    RawDisk();
    ~RawDisk();
    RawDisk(const RawDisk &) = delete;
    RawDisk &operator=(const RawDisk &) = delete;

    NTSTATUS Open();
    NTSTATUS HandleStatus() const { return openStatus; }
    NTSTATUS GeometryStatus() const { return geometryStatus; }
    const DISK_GEOMETRY &Geometry() const { return geometry; }
    uint64_t Sectors() const { return sectors; }
    // Reads Count sectors at Lba (bytes at Lba x 512); Out is resized to Count x 512. Status is the kernel's.
    NTSTATUS Read(uint64_t Lba, uint32_t Count, std::vector<uint8_t> &Out, uint32_t *Information = nullptr);
    NTSTATUS ReadSector(uint64_t Lba, std::vector<uint8_t> &Out, uint32_t *Information = nullptr) { return Read(Lba, 1, Out, Information); }
    IDENTIFY_INFO ReadIdentify();

private:
    void Close();
    HANDLE handle = nullptr;
    NTSTATUS openStatus = 0, geometryStatus = 0;
    DISK_GEOMETRY geometry = {};
    uint64_t sectors = 0;
};

// One of \Device\Harddisk0\Partition0 to Partition14 as the running kernel has it (spec/oxos_internal/45 §1).
struct PARTITION_PROBE {
    ULONG Number;
    NTSTATUS OpenStatus;
    NTSTATUS InfoStatus;
    bool Opened;
    uint64_t StartBytes, LengthBytes;
    uint32_t HiddenSectors, PartitionNumber;
    uint8_t PartitionType;
    bool BootIndicator, RecognizedPartition;
    NTSTATUS ReadStatus;
    uint32_t ReadInformation;
    std::vector<uint8_t> FirstSector;
};

void ProbeKernelPartitions(std::vector<PARTITION_PROBE> &Out);

// A "****PARTINFO****" partition table (spec/oxos_internal/45 §4, §8.4).
struct PARTINFO_ENTRY {
    uint32_t Flags;
    bool InUse, Accepted; // Accepted: OXOS's DiskReadPartitionTable takes it into DiskPartitions[i + 1]
    uint64_t Start, Length;
    std::string Name;
};

struct PARTINFO_TABLE {
    bool Present;
    uint64_t Lba;
    std::string Where;
    std::vector<PARTINFO_ENTRY> Entries; // 14 entries, Partition1 to Partition14
};

bool ParsePartInfo(const std::vector<uint8_t> &Sector, uint64_t Lba, const std::string &Where, uint64_t DiskSectors, PARTINFO_TABLE &Out);

// PC MBR entries (offset 446, four of 16 bytes).
struct MBR_ENTRY {
    uint8_t Boot, Type;
    uint32_t Start, Sectors;
};

bool ParseMbr(const std::vector<uint8_t> &Sector, MBR_ENTRY Entries[4]);

// GUID partition table header and entry array (UEFI spec).
struct GPT_ENTRY {
    uint8_t Type[16], Unique[16];
    uint64_t Start, Last, Attributes;
    std::string Name;
};

struct GPT_HEADER {
    bool Present;
    bool HeaderCrcOk, EntriesCrcOk;
    uint32_t Revision, HeaderSize, HeaderCrc, HeaderCrcComputed, NumEntries, EntrySize, EntriesCrc, EntriesCrcComputed;
    uint64_t CurrentLba, BackupLba, FirstUsable, LastUsable, EntryLba;
    uint8_t DiskGuid[16];
    std::vector<uint8_t> EntriesRaw;
    std::vector<GPT_ENTRY> Entries;
};

void ParseGpt(RawDisk &Disk, uint64_t HeaderLba, GPT_HEADER &Out);

// FATX volume superblock and the two geometry checks OXOS runs: DiskCheckFATXVolume (the cold boot's layout choice, spec/oxos_internal/45 §9)
// and FATXMountVolume (kernel/src/filesystems/hddfs/volume_fatx.cpp).
struct FATX_SUPERBLOCK {
    bool Present;
    uint32_t Serial, SectorsPerCluster, RootCluster;
};

struct FATX_CHECK {
    uint64_t LengthSectors;
    std::string Source;
    bool CheckOk, MountOk;
    std::string CheckDetail, MountDetail;
    uint32_t Entries;
    uint32_t FatEntryShift;
    uint64_t FatBytes;
    uint64_t Clusters;
    uint64_t FatLba, RootLba;
    std::vector<uint8_t> FatHead; // first 4 KB of the FAT, when the geometry holds
    std::vector<uint8_t> Root;    // first 4 KB of the root directory, when the geometry holds
    std::vector<std::string> RootNames;
};

FATX_SUPERBLOCK ParseFatxSuperblock(const std::vector<uint8_t> &Sector);
// Checks VolumeLength against StartLba and Super; fills Raw reads for FatHead/Root; false when it cannot read the disk.
void AnalyzeFatx(RawDisk &Disk, uint64_t StartLba, const FATX_SUPERBLOCK &Super, uint64_t LengthSectors, const std::string &Source,
                 FATX_CHECK &Out);

// exFAT boot sector fields (spec/oxos_internal/05 §2).
struct EXFAT_INFO {
    bool Present;
    uint64_t VolumeLength;
    uint32_t FatOffset, FatLength, ClusterHeapOffset, ClusterCount, RootCluster, Serial;
    uint8_t BytesPerSectorShift, SectorsPerClusterShift, NumberOfFats;
    uint16_t VolumeFlags;
    bool OxosReservedAreaLeavesData(uint64_t StartLba) const;
};

EXFAT_INFO ParseExfat(const std::vector<uint8_t> &Sector);
bool FitsInDisk(uint64_t Start, uint64_t Length, uint64_t DiskSectors);

} // namespace disk_report
