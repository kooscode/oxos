// The hard disk's file system driver on an exFAT disk (kernel/src/filesystems/hddfs/, spec/oxos_internal/07_exfat_driver.md), over the fake disk: each
// operation's writes are cut off after every one of them and the volume a power cut there leaves is checked (hddfs_test.h); then entry sets that are
// damaged on the disk, and the volume check itself.
#include "hddfs_test.h"

#include <cstring>

#include <filesystems/filesystems.h>
#include <filesystems/hddfs/hddfs.h>
#include <objects/objects.h>
#include <storage/disk_format.h>
#define OXOS_SDK_IN_KERNEL // oxos_sdk.h without oxos_kernel.h: the kernel has its own types
#include <oxos_sdk.h>

#include "../../kernel/modules/modules.h"

using namespace xk; // the kernel's subsystems as storage::, filesystems::, ...
using namespace hddfs_test;
using host::VolumeState;

namespace {

// --- What a power cut inside each of these operations may leave at worst. The driver orders its writes for exactly this (HDDFSSetFileSize, EXFATFlushFcb,
// HDDFSRename): a test that finds a worse state has found a write that moved to the wrong place.

// An overwriting open (FILE_OVERWRITE_IF, FILE_OVERWRITE, FILE_SUPERSEDE) and a truncation write the entry set first and free the clusters in the bitmap
// afterwards: a cut leaves clusters marked used that nothing names. (Until 2026-12-10 the clusters were freed first, and the set named free clusters.)
constexpr VolumeState TODAY_OVERWRITE = VolumeState::LEAK_ONLY;
constexpr VolumeState TODAY_TRUNCATE = VolumeState::LEAK_ONLY;
// A rename to a name that needs another number of name entries writes the new entry set before it clears the old one: a cut leaves the file under both
// names. (Until 2026-12-10 the old set was cleared first: in between the file had no entry.)
constexpr VolumeState TODAY_RENAME_TO_MORE_ENTRIES = VolumeState::TWO_NAMES;
// A move writes an empty entry set into the new folder, then the file's own set over it, then clears the old set: a cut leaves the file under both names at
// worst. (Until 2026-12-10: a set with the first cluster and no length, the old set cleared, the length written last.)
constexpr VolumeState TODAY_MOVE = VolumeState::TWO_NAMES;
// A rename onto an existing file with replace writes the file's set over the replaced one's, then clears its old set, then frees the replaced file's
// clusters: a cut leaves the file under both names at worst, and the name it takes always names a file. (Until 2026-12-12 the replaced file went first:
// for two writes no file had that name.)
constexpr VolumeState TODAY_REPLACE = VolumeState::TWO_NAMES;

// An entry set whose first cluster or length is outside the cluster heap is damage the driver leaves alone (EXFATSetAllocation): the file is not listed,
// opened, grown or freed through. (Until 2026-12-10 such a set was taken as it is: deleting it cleared "bitmap bits" beyond the bitmap, overwriting it wrote
// "FAT entries" beyond the FAT, each in some other file's or folder's clusters.)
constexpr bool TODAY_DAMAGED_SET_WRITES_ASTRAY = false;

// The disk's sectors for the formatter (DISK_FORMAT_IO), on a host::DiskImage.
NTSTATUS WriteSectors(PVOID context, ULONGLONG lba, const void *data, ULONG count) {
    ((host::DiskImage *)context)->Write(lba * host::DISK_SECTOR_SIZE, data, (size_t)count * host::DISK_SECTOR_SIZE);
    return STATUS_SUCCESS;
}

NTSTATUS ReadSectors(PVOID context, ULONGLONG lba, void *data, ULONG count) {
    ((host::DiskImage *)context)->Read(lba * host::DISK_SECTOR_SIZE, data, (size_t)count * host::DISK_SECTOR_SIZE);
    return STATUS_SUCCESS;
}

// The stream entry of an entry set (its second entry): the flags, and where its allocation is given.
constexpr size_t STREAM_FLAGS = 32 + 1, STREAM_VALID_LENGTH = 32 + 8, STREAM_FIRST_CLUSTER = 32 + 20, STREAM_LENGTH = 32 + 24;
constexpr uint8_t STREAM_NO_FAT_CHAIN = 0x02; // the clusters are consecutive: the FAT is not used
constexpr uint8_t ENTRY_IN_USE = 0x80;        // in an entry's type

// Gives an entry set's stream entry a first cluster and a length.
void SetAllocation(uint8_t *set, uint32_t firstCluster, uint64_t length, bool consecutive) {
    set[STREAM_FLAGS] = (uint8_t)((set[STREAM_FLAGS] & ~STREAM_NO_FAT_CHAIN) | (consecutive ? STREAM_NO_FAT_CHAIN : 0));
    memcpy(set + STREAM_VALID_LENGTH, &length, sizeof(length));
    memcpy(set + STREAM_FIRST_CLUSTER, &firstCluster, sizeof(firstCluster));
    memcpy(set + STREAM_LENGTH, &length, sizeof(length));
}

// A disk the kernel's own formatter made (GPT, one exFAT volume with the folders C, E, F, X, Y, Z), in the drive; E: is \Device\Harddisk0\Partition1.
class HddfsExfat : public testing::Test {
  protected:
    static constexpr uint64_t DISK_SECTORS = 1ull << 21; // 1 GiB: the smallest disk the formatter takes

    // The disk's size in sectors: DISK_SECTORS, or a larger disk for a fixture that needs one (the disk is sparse: it costs what is written).
    virtual uint64_t CountDiskSectors() const {
        return DISK_SECTORS;
    }

    void SetUp() override {
        Disk = host::DiskImage(CountDiskSectors());
        std::vector<UCHAR> scratch(DISK_FORMAT_SCRATCH);
        DISK_FORMAT_IO io = {&Disk, WriteSectors, ReadSectors};
        DISK_FORMAT_RESULT result = {};
        ASSERT_EQ(storage::FormatDiskEXFAT(CountDiskSectors(), 0x4F584F53, filesystems::EXFATTimestamp(2026, 12, 10, 12, 0, 0), nullptr, &io, scratch.data(),
                                           &result),
                  STATUS_SUCCESS);
        Volume = {&Disk, result.PartitionStart, result.PartitionSectors, true};
        ASSERT_TRUE(host::ReadEXFATGeometry(Disk, Volume.StartSector, &Geometry));
        Cluster = Geometry.ClusterBytes;
        host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
    }

    // Takes the disk out, if a test has not done so already.
    void TearDown() override {
        EXPECT_EQ(host::EjectDisk(), 0u) << "a file was left open";
    }

    // The power-cut check of Operation; the volume must be clean before it and after all of it.
    PowerCutReport CutPower(const host::OperationEffect &effect, const std::function<void()> &operation) {
        PowerCutReport report = CutPowerAtEveryWrite(Volume, effect, operation);
        EXPECT_EQ(report.Prefixes.front().State, VolumeState::CLEAN) << "before the operation\n" << report.Describe();
        EXPECT_EQ(report.Prefixes.back().State, VolumeState::CLEAN) << "after the whole operation\n" << report.Describe();
        return report;
    }

    // Takes the disk out, lets Change alter the entry set of the file at Path (a path of the volume: "\E\a.bin") and puts the disk back in. The set's
    // checksum is written to match unless KeepChecksum.
    void ChangeEntrySet(const std::string &path, const std::function<void(uint8_t *set)> &change, bool keepChecksum = false) {
        EXPECT_EQ(host::EjectDisk(), 0u) << "a file was left open";
        host::VolumeCheck check = Volume.Check(Disk);
        auto file = check.Files.find(path);
        ASSERT_NE(file, check.Files.end()) << path;
        std::vector<uint8_t> set = Disk.Bytes(file->second.EntryOffset, file->second.EntryCount * 32);
        change(set.data());
        uint16_t checksum = host::ComputeEXFATSetChecksum(set.data(), set.size());
        if (!keepChecksum)
            memcpy(&set[2], &checksum, sizeof(checksum));
        Disk.Write(file->second.EntryOffset, set.data(), set.size());
        host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
    }

    // A file in E: as a PC leaves one it wrote in one piece: the entry set says its clusters are consecutive, and the FAT holds nothing for them.
    void MakeContiguousFile(const std::string &name, const std::vector<UCHAR> &data) {
        MakeFile(E + "\\" + name, data);
        ChangeEntrySet("\\E\\" + name, [&](uint8_t *set) {
            uint32_t first;
            memcpy(&first, set + STREAM_FIRST_CLUSTER, sizeof(first));
            std::vector<uint8_t> noChain(4 * ((data.size() + Cluster - 1) / Cluster));
            Disk.Write(Geometry.FatOffset + 4ull * first, noChain.data(), noChain.size());
            set[STREAM_FLAGS] |= STREAM_NO_FAT_CHAIN;
        });
    }

    // A file in E: as a PC leaves one whose size it set and whose end it never wrote: its clusters hold Data, and its entry set says that only the first
    // Written bytes were written (ValidDataLength below DataLength). The rest is whatever those clusters held before, and reads as zeros.
    void MakePartlyWrittenFile(const std::string &name, const std::vector<UCHAR> &data, uint64_t written) {
        MakeFile(E + "\\" + name, data);
        ChangeEntrySet("\\E\\" + name, [&](uint8_t *set) {
            memcpy(set + STREAM_VALID_LENGTH, &written, sizeof(written));
        });
    }

    // How much of the file at Path (a path of the volume: "\E\a.bin") was written and how long it is, as its entry set on the disk says now
    // (ValidDataLength, DataLength).
    std::pair<uint64_t, uint64_t> ReadLengths(const std::string &path) {
        host::VolumeCheck check = Volume.Check(Disk);
        std::pair<uint64_t, uint64_t> lengths = {~0ull, ~0ull};
        auto file = check.Files.find(path);
        EXPECT_NE(file, check.Files.end()) << path;
        if (file != check.Files.end()) {
            std::vector<uint8_t> set = Disk.Bytes(file->second.EntryOffset, 64);
            memcpy(&lengths.first, &set[STREAM_VALID_LENGTH], sizeof(lengths.first));
            memcpy(&lengths.second, &set[STREAM_LENGTH], sizeof(lengths.second));
        }
        return lengths;
    }

    // Runs Operation on a file in E: and returns what its writes changed outside the places such an operation may write (the FAT entries of the heap's
    // clusters, the allocation bitmap's bits for them, and E:'s own directory clusters): a line for each place, empty when there is none.
    std::string FindStrayChanges(const std::function<void()> &operation) {
        host::DiskImage before = Disk;
        host::VolumeCheck check = Volume.Check(before);
        std::vector<ByteRange> allowed = {{Geometry.FatOffset + 2 * 4, (uint64_t)Geometry.ClusterCount * 4},
                                          {Geometry.BitmapOffset, (Geometry.ClusterCount + 7) / 8}};
        for (uint32_t cluster : check.Files["\\E"].Clusters)
            allowed.push_back({Geometry.ClusterOffset(cluster), Cluster});
        host::StartDiskLog();
        operation();
        std::string stray = DescribeChanges(Volume, before, FindChangesOutside(before, host::StopDiskLog(), allowed));
        if (IsTestLogOn())
            printf("[ stray    ] %s:\n%s", host::CurrentTestName.c_str(), stray.c_str());
        return stray;
    }

    // The volume's first sector as the disk holds it; its byte 106 is the low byte of VolumeFlags, whose bit 1 is VolumeDirty.
    std::vector<uint8_t> ReadBootSector() {
        return Disk.Bytes(Volume.StartSector * host::DISK_SECTOR_SIZE, host::DISK_SECTOR_SIZE);
    }

    bool IsMarkedDirty() {
        return ReadBootSector()[106] & 2;
    }

    // Takes the disk out, lets Change alter the volume's main boot sector, writes its region's checksum to match (the sum of the first 11 sectors without
    // the flags and the percentage in use, repeated through sector 11) and puts the disk back in.
    void ChangeBootSector(const std::function<void(uint8_t *boot)> &change) {
        EXPECT_EQ(host::EjectDisk(), 0u) << "a file was left open";
        uint64_t at = Volume.StartSector * host::DISK_SECTOR_SIZE;
        std::vector<uint8_t> region = Disk.Bytes(at, 12 * host::DISK_SECTOR_SIZE);
        change(region.data());
        uint32_t sum = 0;
        for (size_t i = 0; i < 11 * host::DISK_SECTOR_SIZE; i++) {
            if (i != 106 && i != 107 && i != 112)
                sum = ((sum >> 1) | (sum << 31)) + region[i];
        }
        for (size_t i = 11 * host::DISK_SECTOR_SIZE; i < region.size(); i += 4)
            memcpy(&region[i], &sum, sizeof(sum));
        Disk.Write(at, region.data(), region.size());
        host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
    }

    // The volume was not mounted: a file on it cannot be opened, and nothing was read or written outside it.
    void ExpectNotMounted() {
        HANDLE file;
        NTSTATUS status = CreateFile(E + "\\a.bin", FILE_OPEN, &file);
        if (NT_SUCCESS(status))
            NtClose(file);
        EXPECT_EQ(status, STATUS_UNRECOGNIZED_VOLUME);
        EXPECT_TRUE(host::ListRefusedDiskRequests().empty()) << "a request reached outside the volume";
    }

    // Marks Cluster in use in the allocation bitmap on the disk (the disk out of the drive).
    void MarkInBitmap(uint32_t cluster) {
        uint64_t at = Geometry.BitmapOffset + (cluster - 2) / 8;
        uint8_t byte = Disk.Bytes(at, 1)[0] | (uint8_t)(1 << ((cluster - 2) & 7));
        Disk.Write(at, &byte, 1);
    }

    // An orderly power-off or restart, as the kernel makes it (hardware/chipset/smbus.cpp, not built here): it writes the sector the driver hands it.
    void EndOrderly() {
        LARGE_INTEGER offset;
        if (PVOID sector = filesystems::TakeCleanEXFATBootSector(&offset))
            EXPECT_EQ(IoSynchronousFsdRequest(IRP_MJ_WRITE, storage::EXFATVolumeDevice, sector, host::DISK_SECTOR_SIZE, &offset), STATUS_SUCCESS);
    }

    const std::string E = "\\Device\\Harddisk0\\Partition1"; // the volume's folder E as a title names it: "\E" in the checks' paths
    host::DiskImage Disk{DISK_SECTORS};                      // the disk in the drive
    TestVolume Volume;                                       // its exFAT volume
    host::EXFATGeometry Geometry;                            // the volume's places and sizes
    ULONG Cluster = 0;                                       // bytes per cluster
};

} // namespace

// --- The stack a call uses

// Fills Bytes of the stack below the caller with a pattern and returns the lowest address filled.
[[gnu::noinline]] volatile UCHAR *PaintStack(size_t bytes) {
    volatile UCHAR *region = (volatile UCHAR *)__builtin_alloca(bytes);
    for (size_t i = 0; i < bytes; i++)
        region[i] = 0xA5;
    return region;
}

// How many of the Bytes painted from Lowest up were written since: the deepest the stack went.
[[gnu::noinline]] size_t CountStackUsed(volatile UCHAR *lowest, size_t bytes) {
    size_t untouched = 0;
    while (untouched < bytes && lowest[untouched] == 0xA5)
        untouched++;
    return bytes - untouched;
}

// The stack Operation uses below its caller, in bytes.
[[gnu::noinline]] size_t MeasureStack(const std::function<void()> &operation) {
    constexpr size_t PAINTED = 256 * 1024;
    volatile UCHAR *lowest = PaintStack(PAINTED);
    operation();
    return CountStackUsed(lowest, PAINTED);
}

// --- Operations that a power cut may only turn into a leak

TEST_F(HddfsExfat, CreateWriteClose) {
    std::vector<UCHAR> data = MakePatternData(2 * Cluster + 1000, 1);
    PowerCutReport report = CutPower({}, [&] {
        MakeFile(E + "\\a.bin", data);
    });
    EXPECT_EQ(report.WorstState(), VolumeState::LEAK_ONLY) << report.Describe();
    ExpectFileHolds(E + "\\a.bin", data);
}

TEST_F(HddfsExfat, Delete) {
    MakeFile(E + "\\a.bin", MakePatternData(3 * Cluster, 1));
    PowerCutReport report = CutPower({.Deletes = {"\\E\\a.bin"}}, [&] {
        EXPECT_EQ(DeleteFile(E + "\\a.bin"), STATUS_SUCCESS);
    });
    EXPECT_EQ(report.WorstState(), VolumeState::LEAK_ONLY) << report.Describe();
    EXPECT_EQ(Volume.Check(Disk).Files.count("\\E\\a.bin"), 0u);
}

// Append grows the file.
TEST_F(HddfsExfat, Append) {
    std::vector<UCHAR> data = MakePatternData(4 * Cluster, 1);
    MakeFile(E + "\\a.bin", std::vector<UCHAR>(data.begin(), data.begin() + 2 * Cluster));
    MakeFile(E + "\\next.bin", MakePatternData(Cluster, 2)); // takes the cluster after a.bin's: the file grows somewhere else
    PowerCutReport report = CutPower({.Changes = {"\\E\\a.bin"}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(WriteFile(file, 2 * Cluster, std::vector<UCHAR>(data.begin() + 2 * Cluster, data.end())), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), VolumeState::LEAK_ONLY) << report.Describe();
    ExpectFileHolds(E + "\\a.bin", data);
}

// Create a folder.
TEST_F(HddfsExfat, CreateFolder) {
    PowerCutReport report = CutPower({}, [&] {
        MakeFolder(E + "\\folder");
    });
    EXPECT_EQ(report.WorstState(), VolumeState::LEAK_ONLY) << report.Describe();
    MakeFile(E + "\\folder\\a.bin", MakePatternData(Cluster, 1)); // the new folder takes a file
}

// A contiguous file grows.
TEST_F(HddfsExfat, GrowContiguousFile) {
    std::vector<UCHAR> data = MakePatternData(4 * Cluster, 1);
    MakeContiguousFile("a.bin", std::vector<UCHAR>(data.begin(), data.begin() + 2 * Cluster));
    MakeFile(E + "\\next.bin", MakePatternData(Cluster, 2)); // takes the cluster after a.bin's: the file grows somewhere else, and gets a chain
    PowerCutReport report = CutPower({.Changes = {"\\E\\a.bin"}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(WriteFile(file, 2 * Cluster, std::vector<UCHAR>(data.begin() + 2 * Cluster, data.end())), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), VolumeState::LEAK_ONLY) << report.Describe();
    ExpectFileHolds(E + "\\a.bin", data);
}

// A contiguous file is deleted.
TEST_F(HddfsExfat, DeleteContiguousFile) {
    MakeContiguousFile("a.bin", MakePatternData(3 * Cluster, 1));
    PowerCutReport report = CutPower({.Deletes = {"\\E\\a.bin"}}, [&] {
        EXPECT_EQ(DeleteFile(E + "\\a.bin"), STATUS_SUCCESS);
    });
    EXPECT_EQ(report.WorstState(), VolumeState::LEAK_ONLY) << report.Describe();
}

// Rename to a name of the same entry count.
TEST_F(HddfsExfat, RenameSameEntryCount) {
    std::vector<UCHAR> data = MakePatternData(3 * Cluster, 1);
    MakeFile(E + "\\a.bin", data);
    PowerCutReport report = CutPower({.Renames = {{"\\E\\a.bin", "\\E\\b.bin"}}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(RenameFile(file, "b.bin", false), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), VolumeState::CLEAN) << report.Describe(); // one write: the old name or the new one
    ExpectFileHolds(E + "\\b.bin", data);
}

// Rename onto an existing file with replace.
TEST_F(HddfsExfat, RenameWithReplace) {
    std::vector<UCHAR> data = MakePatternData(3 * Cluster, 1);
    MakeFile(E + "\\a.bin", data);
    MakeFile(E + "\\b.bin", MakePatternData(2 * Cluster, 2));
    PowerCutReport report = CutPower({.Renames = {{"\\E\\a.bin", "\\E\\b.bin"}}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(RenameFile(file, "b.bin", true), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), TODAY_REPLACE) << report.Describe();
    ExpectFileHolds(E + "\\b.bin", data);
}

// Move onto an existing file in another folder, with replace.
TEST_F(HddfsExfat, MoveWithReplace) {
    std::vector<UCHAR> data = MakePatternData(3 * Cluster, 1);
    MakeFile(E + "\\a.bin", data);
    MakeFolder(E + "\\folder");
    MakeFile(E + "\\folder\\b.bin", MakePatternData(2 * Cluster, 2));
    PowerCutReport report = CutPower({.Renames = {{"\\E\\a.bin", "\\E\\folder\\b.bin"}}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(RenameFile(file, E + "\\folder\\b.bin", true), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), TODAY_REPLACE) << report.Describe();
    ExpectFileHolds(E + "\\folder\\b.bin", data);
}

// Rename to an empty name: refused, the file as it was.
TEST_F(HddfsExfat, RenameEmptyName) {
    std::vector<UCHAR> data = MakePatternData(Cluster, 1);
    MakeFile(E + "\\a.bin", data);
    HANDLE file;
    ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
    EXPECT_EQ(RenameFile(file, "", false), STATUS_INVALID_PARAMETER);
    NtClose(file);
    ExpectFileHolds(E + "\\a.bin", data);
}

// --- Operations that a power cut turns into damage today

// Overwrite-if on an existing file.
TEST_F(HddfsExfat, OverwriteIf) {
    std::vector<UCHAR> data = MakePatternData(Cluster, 3);
    MakeFile(E + "\\a.bin", MakePatternData(5 * Cluster, 1));
    PowerCutReport report = CutPower({.Changes = {"\\E\\a.bin"}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OVERWRITE_IF, &file), STATUS_SUCCESS);
        EXPECT_EQ(WriteFile(file, 0, data), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), TODAY_OVERWRITE) << report.Describe();
    ExpectFileHolds(E + "\\a.bin", data);
}

// Supersede an existing file.
TEST_F(HddfsExfat, Supersede) {
    std::vector<UCHAR> data = MakePatternData(Cluster, 3);
    MakeFile(E + "\\a.bin", MakePatternData(5 * Cluster, 1));
    PowerCutReport report = CutPower({.Changes = {"\\E\\a.bin"}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_SUPERSEDE, &file), STATUS_SUCCESS);
        EXPECT_EQ(WriteFile(file, 0, data), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), TODAY_OVERWRITE) << report.Describe();
    ExpectFileHolds(E + "\\a.bin", data);
}

TEST_F(HddfsExfat, TruncateToNothing) {
    MakeFile(E + "\\a.bin", MakePatternData(5 * Cluster, 1));
    PowerCutReport report = CutPower({.Changes = {"\\E\\a.bin"}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(SetEndOfFile(file, 0), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), TODAY_TRUNCATE) << report.Describe();
    ExpectFileHolds(E + "\\a.bin", {});
}

// Truncate to a smaller size.
TEST_F(HddfsExfat, Truncate) {
    std::vector<UCHAR> data = MakePatternData(5 * Cluster, 1);
    MakeFile(E + "\\a.bin", data);
    PowerCutReport report = CutPower({.Changes = {"\\E\\a.bin"}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(SetEndOfFile(file, 2 * Cluster), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), TODAY_TRUNCATE) << report.Describe();
    ExpectFileHolds(E + "\\a.bin", std::vector<UCHAR>(data.begin(), data.begin() + 2 * Cluster));
}

// A contiguous file is truncated.
TEST_F(HddfsExfat, TruncateContiguousFile) {
    std::vector<UCHAR> data = MakePatternData(5 * Cluster, 1);
    MakeContiguousFile("a.bin", data);
    PowerCutReport report = CutPower({.Changes = {"\\E\\a.bin"}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(SetEndOfFile(file, 2 * Cluster), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), TODAY_TRUNCATE) << report.Describe();
    ExpectFileHolds(E + "\\a.bin", std::vector<UCHAR>(data.begin(), data.begin() + 2 * Cluster));
}

// Rename to a name needing more entries.
TEST_F(HddfsExfat, RenameMoreEntries) {
    const std::string longName = "a_name_of_forty_characters_in_length.bin"; // three name entries; a.bin has one
    std::vector<UCHAR> data = MakePatternData(3 * Cluster, 1);
    MakeFile(E + "\\a.bin", data);
    MakeFile(E + "\\next.bin", MakePatternData(Cluster, 2)); // its entry set follows a.bin's: the longer set does not fit where a.bin's was
    PowerCutReport report = CutPower({.Renames = {{"\\E\\a.bin", "\\E\\" + longName}}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(RenameFile(file, longName, false), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), TODAY_RENAME_TO_MORE_ENTRIES) << report.Describe();
    ExpectFileHolds(E + "\\" + longName, data);
}

// Move to another folder.
TEST_F(HddfsExfat, MoveToFolder) {
    std::vector<UCHAR> data = MakePatternData(3 * Cluster, 1);
    MakeFile(E + "\\a.bin", data);
    MakeFolder(E + "\\folder");
    PowerCutReport report = CutPower({.Renames = {{"\\E\\a.bin", "\\E\\folder\\a.bin"}}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(RenameFile(file, E + "\\folder\\a.bin", false), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), TODAY_MOVE) << report.Describe();
    ExpectFileHolds(E + "\\folder\\a.bin", data);
}

// --- Entry sets damaged on the disk: marked contiguous, with a first cluster or a length outside the cluster heap. Whatever the driver does with such a
// file, its writes must stay in the FAT, the bitmap and the file's own folder.

// The volume's free clusters, as the kernel counts them.
static ULONG CountedFreeClusters(const std::string &anyFile, ULONG clusterBytes) {
    HANDLE file;
    EXPECT_EQ(CreateFile(anyFile, FILE_OPEN, &file), STATUS_SUCCESS);
    struct {
        LARGE_INTEGER Total, Available;
        ULONG SectorsPerUnit, BytesPerSector;
    } size = {};
    IO_STATUS_BLOCK iosb;
    EXPECT_EQ(NtQueryVolumeInformationFile(file, &iosb, &size, sizeof(size), FileFsSizeInformation), STATUS_SUCCESS);
    NtClose(file);
    return (ULONG)(size.Available.QuadPart * size.SectorsPerUnit * size.BytesPerSector / clusterBytes); // the units it reports are not always clusters
}

// The first open of a cache folder takes little stack for a deep tree.
TEST_F(HddfsExfat, CacheFolderStackUse) {
    // The first open of X: counts what the folder holds, walking its whole tree, in the opening thread, whose stack may be 12 KB. Each folder level of
    // the tree may cost a quarter of a kilobyte of it at most (it was about a kilobyte: eight levels ran off such a stack), so the 32 levels the walk
    // allows stay within 8 KB.
    const std::string X = "\\Device\\Harddisk0\\Partition3";
    auto firstOpen = [&] {
        HANDLE folder;
        ASSERT_EQ(CreateFile(X + "\\d", FILE_OPEN, &folder, FILE_DIRECTORY_FILE), STATUS_SUCCESS);
        NtClose(folder);
    };
    MakeFolder(X + "\\d");
    MakeFile(X + "\\d\\a.bin", MakePatternData(Cluster, 1));
    ASSERT_EQ(host::EjectDisk(), 0u);
    host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
    size_t shallow = MeasureStack(firstOpen);

    constexpr int LEVELS = 30;
    std::string path = X + "\\d";
    for (int level = 1; level < LEVELS; level++) {
        path += "\\d";
        MakeFolder(path);
    }
    MakeFile(path + "\\b.bin", MakePatternData(3 * Cluster, 2));
    ASSERT_EQ(host::EjectDisk(), 0u);
    host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
    size_t deep = MeasureStack(firstOpen);

    EXPECT_GT(shallow, 0u) << "the measurement sees the open's stack";
    EXPECT_LT(deep, shallow + (LEVELS - 1) * 256) << LEVELS << " folders deep took " << deep << " bytes of stack, one folder " << shallow;
    ASSERT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck check = Volume.Check(Disk);
    EXPECT_TRUE(check.Leaks.empty() && check.Damage.empty() && check.Shared.empty()) << "the walk left the volume as it was";
    EXPECT_EQ(check.Files.count("\\X\\d\\a.bin"), 1u);
    host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
}

// A tree in the cache folder X: of the given number of folder levels: each folder holds a file, then its sub-folder, then another file (so the walk has
// entries to go on with after it comes back up from the sub-folder), and the last one two files.
static void MakeDeepTree(const std::string &x, int levels, ULONG clusterBytes) {
    std::string path = x;
    for (int level = 0; level < levels; level++) {
        MakeFile(path + "\\a.bin", MakePatternData(clusterBytes, (UCHAR)level));
        MakeFolder(path + "\\d");
        MakeFile(path + "\\z.bin", MakePatternData(2 * clusterBytes, (UCHAR)(level + 100)));
        path += "\\d";
    }
    MakeFile(path + "\\a.bin", MakePatternData(clusterBytes, 200));
    MakeFile(path + "\\z.bin", MakePatternData(3 * clusterBytes, 201));
}

// The clusters of everything below the folder X in a volume check.
static size_t CountClustersBelowX(const host::VolumeCheck &check) {
    size_t clusters = 0;
    for (const auto &[path, file] : check.Files) {
        if (path.rfind("\\X\\", 0) == 0)
            clusters += file.Clusters.size();
    }
    return clusters;
}

// The first open of a cache folder counts a deep tree.
TEST_F(HddfsExfat, CacheFolderDeepTree) {
    // The first open of X: counts the clusters its tree holds (the folder's 750 MB are measured against them), here 12 folders deep with files before and
    // after each sub-folder: every file's and sub-folder's clusters once.
    const std::string X = "\\Device\\Harddisk0\\Partition3";
    MakeDeepTree(X, 12, Cluster);
    ASSERT_EQ(host::EjectDisk(), 0u);
    size_t clusters = CountClustersBelowX(Volume.Check(Disk));
    ASSERT_EQ(clusters, 12u * (1 + 1 + 2) + 1 + 3) << "the tree as built: a folder's cluster and three clusters of files a level, four in the last folder";
    host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
    HANDLE file;
    ASSERT_EQ(CreateFile(X + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
    PFILE_OBJECT object;
    ASSERT_EQ(ObReferenceObjectByHandle(file, &IoFileObjectType, (PVOID *)&object), STATUS_SUCCESS);
    const filesystems::HDDFS_VOLUME *volume = filesystems::HDDFSVolume(object->DeviceObject); // the driver's own record of the folder
    EXPECT_EQ(volume->UsedClusters - volume->OwnClusters, clusters);
    ObfDereferenceObject(object);
    NtClose(file);
}

// A title format of a cache folder empties a deep tree.
TEST_F(HddfsExfat, CacheFolderFormat) {
    // A title formats X: by writing a FATX header to the partition: everything in the folder is deleted, here a tree 12 folders deep with files before and
    // after each sub-folder. Nothing of it is left, and no cluster stays marked used.
    const std::string X = "\\Device\\Harddisk0\\Partition3";
    MakeDeepTree(X, 12, Cluster);
    HANDLE volume;
    ASSERT_EQ(CreateFile(X, FILE_OPEN, &volume), STATUS_SUCCESS);
    std::vector<UCHAR> header(4096);
    const ULONG words[4] = {0x58544146, 0x12345678, 32, 1}; // "FATX", serial, sectors per cluster, the root's cluster
    memcpy(header.data(), words, sizeof(words));
    EXPECT_EQ(WriteFile(volume, 0, header), STATUS_SUCCESS);
    NtClose(volume);
    ASSERT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck check = Volume.Check(Disk);
    EXPECT_EQ(CountClustersBelowX(check), 0u);
    EXPECT_EQ(check.Files.count("\\X\\a.bin") + check.Files.count("\\X\\d"), 0u);
    EXPECT_EQ(check.Files.count("\\X"), 1u) << "the folder itself stays";
    EXPECT_TRUE(check.Leaks.empty() && check.Damage.empty() && check.Shared.empty()) << "no cluster left marked, none freed twice";
    host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
    MakeFile(X + "\\new.bin", MakePatternData(Cluster, 7)); // and the folder takes files again
}

// --- The volume's dirty flag (VolumeDirty): set on the disk before the first change of the volume's metadata, cleared at an orderly end

// The volume is marked dirty at its first change and clean at an orderly end.
TEST_F(HddfsExfat, DirtyFlag) {
    std::vector<UCHAR> data = MakePatternData(Cluster, 1);
    std::vector<uint8_t> before = ReadBootSector();
    ASSERT_FALSE(IsMarkedDirty()) << "a freshly formatted volume";
    HANDLE folder;
    ASSERT_EQ(CreateFile(E + "\\", FILE_OPEN, &folder, FILE_DIRECTORY_FILE), STATUS_SUCCESS); // mounting and reading change nothing
    NtClose(folder);
    EXPECT_FALSE(IsMarkedDirty()) << "nothing was changed yet";

    MakeFile(E + "\\a.bin", data);
    EXPECT_TRUE(IsMarkedDirty()) << "a file was created";
    std::vector<uint8_t> dirty = ReadBootSector();
    dirty[106] = before[106];
    EXPECT_TRUE(dirty == before) << "only the flag changed in the sector";

    host::StartDiskLog();
    MakeFile(E + "\\b.bin", data);
    for (const host::DiskWrite &write : host::StopDiskLog())
        EXPECT_FALSE(write.Sector <= Volume.StartSector && Volume.StartSector < write.Sector + write.Count) << "the flag is written once, not at every change";

    EndOrderly();
    EXPECT_FALSE(IsMarkedDirty()) << "after an orderly power-off or restart";
    EXPECT_TRUE(ReadBootSector() == before);
    MakeFile(E + "\\c.bin", data);
    EXPECT_TRUE(IsMarkedDirty()) << "and set again by the next change";
    EndOrderly();
}

// A volume found dirty is left dirty.
TEST_F(HddfsExfat, DirtyFlagFoundSet) {
    // The flag is set when the console starts: the volume was in use when the power went, here or in a PC. Only a check of the volume may clear that, so
    // the kernel neither clears it at its own orderly end nor writes the sector at all.
    ASSERT_EQ(host::EjectDisk(), 0u);
    std::vector<uint8_t> sector = ReadBootSector();
    sector[106] |= 2;
    Disk.Write(Volume.StartSector * host::DISK_SECTOR_SIZE, sector.data(), sector.size());
    filesystems::EXFATDirtyIsOurs = FALSE; // a cold boot
    host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
    host::StartDiskLog();
    MakeFile(E + "\\a.bin", MakePatternData(Cluster, 1));
    EndOrderly();
    for (const host::DiskWrite &write : host::StopDiskLog())
        EXPECT_FALSE(write.Sector <= Volume.StartSector && Volume.StartSector < write.Sector + write.Count) << "the boot sector was written";
    EXPECT_TRUE(IsMarkedDirty());
}

// The flag this console set is cleared after a quick reboot.
TEST_F(HddfsExfat, DirtyFlagQuickReboot) {
    // A quick reboot starts the driver again, which finds the flag set on the disk: set by this console since its cold boot, so still cleared at the end.
    MakeFile(E + "\\a.bin", MakePatternData(Cluster, 1));
    ASSERT_TRUE(IsMarkedDirty());
    ASSERT_EQ(host::EjectDisk(), 0u);
    host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors); // the driver's state is new; what survives a quick reboot is kept
    MakeFile(E + "\\b.bin", MakePatternData(Cluster, 2));
    EXPECT_TRUE(IsMarkedDirty());
    EndOrderly();
    EXPECT_FALSE(IsMarkedDirty());
}

// Time stamps are marked as UTC.
TEST_F(HddfsExfat, UTCTimeStamps) {
    // The kernel's clock is UTC and has no time zone. Each of an entry set's three stamps carries a UTC offset byte: 0x80 says "this stamp is UTC" (offset
    // valid, 0). Left 0, the byte says "local time of whoever reads this", and a PC showed a console's files shifted by its own zone.
    MakeFile(E + "\\a.bin", MakePatternData(100, 1));
    MakeFolder(E + "\\folder");
    ASSERT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck check = Volume.Check(Disk);
    for (const char *path : {"\\E\\a.bin", "\\E\\folder"}) {
        auto file = check.Files.find(path);
        ASSERT_NE(file, check.Files.end()) << path;
        std::vector<uint8_t> set = Disk.Bytes(file->second.EntryOffset, 32);
        EXPECT_EQ(set[22], 0x80) << path << ": the creation stamp's offset";
        EXPECT_EQ(set[23], 0x80) << path << ": the last write's";
        EXPECT_EQ(set[24], 0x80) << path << ": the last access's";
    }
    host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
}

// --- A file whose end was never written (exFAT's ValidDataLength below its DataLength)

// What an entry set says of a file: how much of it was written, and its length.
static std::pair<uint64_t, uint64_t> Lengths(uint64_t written, uint64_t length) {
    return {written, length};
}

// The end a PC never wrote reads as zeros.
TEST_F(HddfsExfat, UnwrittenEndZeros) {
    // A PC program that sets a file's size and fills it later (a download, a copy that was interrupted) leaves clusters it never wrote, holding what was
    // there before. Every reader gets zeros for them. (Until 2026-12-11 the driver read only the length and returned the clusters' content.)
    std::vector<UCHAR> data = MakePatternData(3 * Cluster, 1);
    const ULONG written = Cluster + 100;
    MakePartlyWrittenFile("a.bin", data, written);
    std::vector<UCHAR> expected = data;
    std::fill(expected.begin() + written, expected.end(), 0);
    ExpectFileHolds(E + "\\a.bin", expected);
    HANDLE file;
    std::vector<UCHAR> read;
    ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
    EXPECT_EQ(ReadFile(file, written - 10, 30, &read), STATUS_SUCCESS); // across the end of what was written
    EXPECT_TRUE(read == std::vector<UCHAR>(expected.begin() + written - 10, expected.begin() + written + 20));
    EXPECT_EQ(ReadFile(file, 2 * Cluster, Cluster, &read), STATUS_SUCCESS); // a whole cluster of it, which the disk transfers straight into the buffer
    EXPECT_TRUE(read == std::vector<UCHAR>(Cluster, 0));
    NtClose(file);
    EXPECT_EQ(ReadLengths("\\E\\a.bin"), Lengths(written, 3 * Cluster)) << "reading changed the entry set";
}

// A rename keeps where the written part ends.
TEST_F(HddfsExfat, RenameKeepsValidLength) {
    // Every entry set the driver wrote said that the file was written to its end: after a rename on the console the PC, too, showed the old content of
    // the clusters it had never written.
    const std::string longName = "a_name_of_forty_characters_in_length.bin"; // three name entries: the set moves
    const ULONG written = Cluster + 100;
    MakePartlyWrittenFile("a.bin", MakePatternData(3 * Cluster, 1), written);
    HANDLE file;
    ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
    EXPECT_EQ(RenameFile(file, "b.bin", false), STATUS_SUCCESS);
    NtClose(file);
    EXPECT_EQ(ReadLengths("\\E\\b.bin"), Lengths(written, 3 * Cluster));
    ASSERT_EQ(CreateFile(E + "\\b.bin", FILE_OPEN, &file), STATUS_SUCCESS);
    EXPECT_EQ(RenameFile(file, longName, false), STATUS_SUCCESS);
    NtClose(file);
    EXPECT_EQ(ReadLengths("\\E\\" + longName), Lengths(written, 3 * Cluster));
}

// A write through the console makes the whole file count as written.
TEST_F(HddfsExfat, WriteSetsValidLength) {
    // The driver keeps no account of which part of such a file was written once the console writes to it, and it writes no zeros into the part that was
    // not (a write far into a large file would stall for as long as the zeros take): from the first write on, the whole length counts as written and reads
    // as its clusters hold, as a FATX file does. The entry set says so to a PC.
    std::vector<UCHAR> data = MakePatternData(3 * Cluster, 1), more = MakePatternData(300, 2);
    MakePartlyWrittenFile("a.bin", data, Cluster + 100);
    HANDLE file;
    ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
    EXPECT_EQ(WriteFile(file, 10, more), STATUS_SUCCESS);
    NtClose(file);
    EXPECT_EQ(ReadLengths("\\E\\a.bin"), Lengths(3 * Cluster, 3 * Cluster));
    std::vector<UCHAR> expected = data;
    std::copy(more.begin(), more.end(), expected.begin() + 10);
    ExpectFileHolds(E + "\\a.bin", expected);
}

// A size change through the console makes the whole file count as written.
TEST_F(HddfsExfat, ResizeSetsValidLength) {
    std::vector<UCHAR> data = MakePatternData(4 * Cluster, 1);
    MakePartlyWrittenFile("longer.bin", data, Cluster + 100);
    MakePartlyWrittenFile("shorter.bin", data, Cluster + 100);
    HANDLE file;
    ASSERT_EQ(CreateFile(E + "\\longer.bin", FILE_OPEN, &file), STATUS_SUCCESS);
    EXPECT_EQ(SetEndOfFile(file, 6 * Cluster), STATUS_SUCCESS);
    std::vector<UCHAR> read;
    EXPECT_EQ(ReadFile(file, 0, 4 * Cluster, &read), STATUS_SUCCESS);
    EXPECT_TRUE(read == data);
    NtClose(file);
    EXPECT_EQ(ReadLengths("\\E\\longer.bin"), Lengths(6 * Cluster, 6 * Cluster));
    ASSERT_EQ(CreateFile(E + "\\shorter.bin", FILE_OPEN, &file), STATUS_SUCCESS);
    EXPECT_EQ(SetEndOfFile(file, 2 * Cluster), STATUS_SUCCESS);
    NtClose(file);
    EXPECT_EQ(ReadLengths("\\E\\shorter.bin"), Lengths(2 * Cluster, 2 * Cluster));
    ExpectFileHolds(E + "\\shorter.bin", std::vector<UCHAR>(data.begin(), data.begin() + 2 * Cluster));
}

// What the console adds to a file counts as written at once.
TEST_F(HddfsExfat, ExtendSetsValidLength) {
    // A file that was written to its end stays so when the console makes it longer, with or without data: its entry set, which goes to the disk before
    // the data, already says so. A power cut then leaves the file with its length and with the data that reached the disk, as on FATX; counted as
    // written only once the data is there, everything a title appended since the entry set was last written would read as zeros after a cut.
    MakeFile(E + "\\a.bin", MakePatternData(100, 1));
    HANDLE file;
    ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
    EXPECT_EQ(SetEndOfFile(file, 3 * Cluster), STATUS_SUCCESS);
    NtClose(file);
    EXPECT_EQ(ReadLengths("\\E\\a.bin"), Lengths(3 * Cluster, 3 * Cluster));
    ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
    host::StartDiskLog();
    EXPECT_EQ(WriteFile(file, 5 * Cluster, MakePatternData(10, 2)), STATUS_SUCCESS); // past the end
    size_t writes = host::StopDiskLog().size();
    EXPECT_GT(writes, 0u);
    EXPECT_EQ(ReadLengths("\\E\\a.bin"), Lengths(5 * Cluster + 10, 5 * Cluster + 10)) << "with the handle still open";
    NtClose(file);
}

// A write sets the archive attribute.
TEST_F(HddfsExfat, WriteSetsArchive) {
    // As a PC does on exFAT, whose backup tools go by it. (On FATX a write leaves the attributes alone, as the stock kernel does: test_hddfs_fatx.cpp.)
    MakeFile(E + "\\a.bin", MakePatternData(5, 1));
    host::VolumeCheck check = Volume.Check(Disk);
    ASSERT_EQ(check.Files.count("\\E\\a.bin"), 1u);
    EXPECT_EQ(Disk.Bytes(check.Files["\\E\\a.bin"].EntryOffset, 6)[4], 0x20) << "the attributes of its file entry";
}

// A stale checksum is put right when the set is read.
TEST_F(HddfsExfat, StaleChecksum) {
    // An entry set whose checksum is not the sum of its slots (a console that hung between the slots' writes left such sets) is read all the same. A PC's
    // check deletes it for the checksum, and with it a file the console shows: the first read of the set writes the checksum of what the set holds.
    std::vector<UCHAR> data = MakePatternData(2 * Cluster, 1);
    MakeFile(E + "\\a.bin", data);
    ChangeEntrySet(
        "\\E\\a.bin",
        [](uint8_t *set) {
            set[4] ^= 0x20; // the archive attribute, without the checksum
        },
        true);
    ASSERT_EQ(Volume.Check(Disk).Damage, std::vector<std::string>{"the entry set of \\E\\a.bin has a wrong checksum"});
    ExpectFileHolds(E + "\\a.bin", data);
    EXPECT_EQ(Volume.Check(Disk).Damage, std::vector<std::string>{});
}

// A handle that outlives a dismount serves nothing and writes nothing.
TEST_F(HddfsExfat, HandleAfterDismount) {
    // E: is dismounted with a file open and written to. The old handle is refused from then on and its close writes nothing, so the folder is never
    // worked on through two records of its length at once; the next open mounts the folder again, as the disk holds it.
    constexpr NTSTATUS VOLUME_DISMOUNTED = (NTSTATUS)0xC000026E;
    std::vector<UCHAR> data = MakePatternData(Cluster, 1);
    MakeFile(E + "\\kept.bin", data);
    HANDLE kept, volume;
    IO_STATUS_BLOCK iosb;
    ASSERT_EQ(CreateFile(E + "\\kept.bin", FILE_OPEN, &kept), STATUS_SUCCESS);
    ASSERT_EQ(WriteFile(kept, Cluster, data), STATUS_SUCCESS); // grown: its entry set is written when it is closed
    ASSERT_EQ(CreateFile(E, FILE_OPEN, &volume), STATUS_SUCCESS);
    EXPECT_EQ(NtFsControlFile(volume, nullptr, nullptr, nullptr, &iosb, FSCTL_DISMOUNT_VOLUME, nullptr, 0, nullptr, 0), STATUS_SUCCESS);
    NtClose(volume);

    std::vector<UCHAR> read;
    EXPECT_EQ(ReadFile(kept, 0, 512, &read), VOLUME_DISMOUNTED);
    EXPECT_EQ(WriteFile(kept, 0, data), VOLUME_DISMOUNTED);
    MakeFile(E + "\\new.bin", data); // the folder, mounted again, takes a file
    host::StartDiskLog();
    NtClose(kept);
    EXPECT_TRUE(host::StopDiskLog().empty()) << "closing the old handle wrote to the disk";
    ExpectFileHolds(E + "\\new.bin", data);
    std::vector<UCHAR> both = data;
    both.insert(both.end(), data.begin(), data.end());
    ExpectFileHolds(E + "\\kept.bin", both); // as the disk holds it: the growth's entry set and data were written before the dismount
}

// A cluster two files share is counted free once.
TEST_F(HddfsExfat, SharedClusterFreeCount) {
    // A damaged volume: two entry sets name the same cluster. Deleting both freed it twice in the count, which then promised a cluster the bitmap did not
    // have, and the next allocation looked for it for ever, holding the file system's lock.
    MakeFile(E + "\\keep.bin", MakePatternData(Cluster, 1));
    ULONG before = CountedFreeClusters(E + "\\keep.bin", Cluster);
    MakeFile(E + "\\a.bin", MakePatternData(Cluster, 2));
    MakeFile(E + "\\b.bin", MakePatternData(Cluster, 3));
    uint32_t shared = Volume.Check(Disk).Files["\\E\\a.bin"].FirstCluster;
    ChangeEntrySet("\\E\\b.bin", [&](uint8_t *set) {
        SetAllocation(set, shared, Cluster, true);
    });
    EXPECT_EQ(DeleteFile(E + "\\a.bin"), STATUS_SUCCESS);
    EXPECT_EQ(DeleteFile(E + "\\b.bin"), STATUS_SUCCESS);
    EXPECT_EQ(CountedFreeClusters(E + "\\keep.bin", Cluster), before - 1)
        << "the shared cluster is free once; b's own cluster stays marked used (lost, never promised)";
}

// A root directory whose chain loops still mounts.
TEST_F(HddfsExfat, LoopingRootChain) {
    // A damaged volume: the root's FAT entry names the root's own cluster, and no slot of that cluster says "end of directory". The mount's scan of the
    // root went round for ever (the test did not return); it ends at the 256 MB a directory may be.
    EXPECT_EQ(host::EjectDisk(), 0u) << "a file was left open";
    uint64_t rootAt = Geometry.ClusterOffset(Geometry.RootCluster);
    std::vector<uint8_t> root = Disk.Bytes(rootAt, Cluster);
    for (size_t slot = 0; slot < root.size(); slot += 32) {
        if (root[slot] == 0x00)
            root[slot] = 0x05; // an unused entry (a deleted file's), not the end mark
    }
    Disk.Write(rootAt, root.data(), root.size());
    uint32_t self = Geometry.RootCluster;
    Disk.Write(Geometry.FatOffset + 4ull * Geometry.RootCluster, (const uint8_t *)&self, sizeof(self));
    host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
    HANDLE file;
    EXPECT_EQ(CreateFile(E + "\\not_there.bin", FILE_OPEN, &file), STATUS_OBJECT_NAME_NOT_FOUND);
}

// Delete with a first cluster outside the heap.
TEST_F(HddfsExfat, DeleteBadFirstCluster) {
    MakeFile(E + "\\bad.bin", MakePatternData(Cluster, 1));
    // The cluster whose "bitmap bit" is bit 0 of the root directory's first byte.
    uint32_t outside = 2 + 8 * (uint32_t)(Geometry.ClusterOffset(Geometry.RootCluster) - Geometry.BitmapOffset);
    ASSERT_GT(outside, Geometry.ClusterCount + 1);
    ChangeEntrySet("\\E\\bad.bin", [&](uint8_t *set) {
        SetAllocation(set, outside, Cluster, true);
    });
    std::string stray = FindStrayChanges([&] {
        DeleteFile(E + "\\bad.bin");
    });
    // Until 2026-12-10: bit 0 of the root directory's first byte is cleared (its volume label entry, type 0x83, becomes 0x82).
    EXPECT_EQ(!stray.empty(), TODAY_DAMAGED_SET_WRITES_ASTRAY) << stray;
    EXPECT_TRUE(host::ListRefusedDiskRequests().empty()) << "a request reached outside the volume";
}

// Overwrite with a first cluster outside the heap.
TEST_F(HddfsExfat, OverwriteBadFirstCluster) {
    std::vector<UCHAR> victim = MakePatternData(2 * Cluster, 2);
    MakeFile(E + "\\bad.bin", MakePatternData(Cluster, 1));
    MakeFile(E + "\\victim.bin", victim);
    // The cluster whose "FAT entry" is the first four bytes of victim.bin's data.
    uint32_t outside = (uint32_t)((Geometry.ClusterOffset(Volume.Check(Disk).Files["\\E\\victim.bin"].FirstCluster) - Geometry.FatOffset) / 4);
    ASSERT_GT(outside, Geometry.ClusterCount + 1);
    ChangeEntrySet("\\E\\bad.bin", [&](uint8_t *set) {
        SetAllocation(set, outside, Cluster, true);
    });
    std::string stray = FindStrayChanges([&] {
        HANDLE file;
        if (NT_SUCCESS(CreateFile(E + "\\bad.bin", FILE_OVERWRITE_IF, &file)))
            NtClose(file);
    });
    // Until 2026-12-10: an end-of-chain mark is written over the first four bytes of victim.bin.
    EXPECT_EQ(!stray.empty(), TODAY_DAMAGED_SET_WRITES_ASTRAY) << stray;
    EXPECT_TRUE(host::ListRefusedDiskRequests().empty()) << "a request reached outside the volume";
}

// Delete with a length outside the heap.
TEST_F(HddfsExfat, DeleteBadLength) {
    MakeFile(E + "\\bad.bin", MakePatternData(Cluster, 1));
    MakeFile(E + "\\other.bin", MakePatternData(2 * Cluster, 2));
    uint32_t first = Volume.Check(Disk).Files["\\E\\bad.bin"].FirstCluster;
    // As many clusters as take the "bitmap bits" 100 bytes into the cluster after the bitmap's.
    uint64_t clusters = 8ull * (Cluster + 100) - (first - 2);
    ASSERT_GT(clusters, Geometry.ClusterCount);
    ChangeEntrySet("\\E\\bad.bin", [&](uint8_t *set) {
        SetAllocation(set, first, clusters * Cluster, true);
    });
    std::string stray = FindStrayChanges([&] {
        DeleteFile(E + "\\bad.bin");
    });
    // Until 2026-12-10: the first 100 bytes of the up-case table (the cluster after the bitmap's) are zeroed, and the bitmap has other.bin's clusters free.
    EXPECT_EQ(!stray.empty(), TODAY_DAMAGED_SET_WRITES_ASTRAY) << stray;
    EXPECT_TRUE(host::ListRefusedDiskRequests().empty()) << "a request reached outside the volume";
}

// Overwrite with a length outside the heap.
TEST_F(HddfsExfat, OverwriteBadLength) {
    MakeFile(E + "\\bad.bin", MakePatternData(Cluster, 1));
    uint32_t first = Volume.Check(Disk).Files["\\E\\bad.bin"].FirstCluster;
    // As many clusters as take the "FAT entries" past the FAT's end, over the cluster after it (the allocation bitmap's) and 100 bytes into the next.
    uint64_t clusters = (Geometry.HeapOffset - Geometry.FatOffset) / 4 + Cluster / 4 + 25 - first;
    ASSERT_GT(clusters, Geometry.ClusterCount);
    ChangeEntrySet("\\E\\bad.bin", [&](uint8_t *set) {
        SetAllocation(set, first, clusters * Cluster, true);
    });
    std::string stray = FindStrayChanges([&] {
        HANDLE file;
        if (NT_SUCCESS(CreateFile(E + "\\bad.bin", FILE_OVERWRITE_IF, &file)))
            NtClose(file);
    });
    // Until 2026-12-10: chain values are written over the allocation bitmap (the cluster after the FAT) and the first 100 bytes of the up-case table after it.
    EXPECT_EQ(!stray.empty(), TODAY_DAMAGED_SET_WRITES_ASTRAY) << stray;
    EXPECT_TRUE(host::ListRefusedDiskRequests().empty()) << "a request reached outside the volume";
}

// --- Boot sectors whose checksum is right but whose fields do not agree (a formatter's bug, a hostile disk): the volume is not mounted, since its "FAT"
// would be read from and written into other places (the boot regions, the clusters of files). The boot sector's fields: FatOffset at 80, FatLength at 84,
// ClusterHeapOffset at 88 (all in sectors), FileSystemRevision at 104 (minor, major), MustBeZero at 11 to 63.

// The boot sector written again as it was, its checksum made again: the volume mounts (ChangeBootSector's own check).
TEST_F(HddfsExfat, BootRewritten) {
    MakeFile(E + "\\a.bin", MakePatternData(Cluster, 1));
    ChangeBootSector([](uint8_t *) {});
    ExpectFileHolds(E + "\\a.bin", MakePatternData(Cluster, 1));
}

// A FAT too short for the clusters it describes: entries past its end would be in the sectors before the heap, or in the heap.
TEST_F(HddfsExfat, BootFatTooShort) {
    ChangeBootSector([](uint8_t *boot) {
        uint32_t fatLength = 1;
        memcpy(boot + 84, &fatLength, sizeof(fatLength));
    });
    ExpectNotMounted();
}

// A FAT inside the boot regions (sectors 0 to 23): its entries would be the backup boot region's bytes.
TEST_F(HddfsExfat, BootFatTooEarly) {
    ChangeBootSector([](uint8_t *boot) {
        uint32_t fatOffset = 16;
        memcpy(boot + 80, &fatOffset, sizeof(fatOffset));
    });
    ExpectNotMounted();
}

// A cluster heap that starts inside the FAT: the last FAT entries would be the first clusters' bytes. The heap's first clusters (the bitmap, the up-case
// table, the root) are moved down with it, so that only the overlap is wrong.
TEST_F(HddfsExfat, BootHeapInFat) {
    uint32_t fatOffset, fatLength, heap;
    std::vector<uint8_t> boot = ReadBootSector();
    memcpy(&fatOffset, &boot[80], sizeof(fatOffset));
    memcpy(&fatLength, &boot[84], sizeof(fatLength));
    memcpy(&heap, &boot[88], sizeof(heap));
    uint32_t moved = fatOffset + fatLength - 8; // 4 KB into the FAT's end, still on a 4 KB boundary
    ChangeBootSector([&](uint8_t *boot) {
        memcpy(boot + 88, &moved, sizeof(moved));
        std::vector<uint8_t> first = Disk.Bytes(Geometry.HeapOffset, 8 * Cluster);
        Disk.Write(Geometry.HeapOffset - (uint64_t)(heap - moved) * host::DISK_SECTOR_SIZE, first.data(), first.size());
    });
    ExpectNotMounted();
}

// Bytes 11 to 63 hold something (a FAT volume's BIOS parameter block under an "EXFAT" name): not an exFAT boot sector.
TEST_F(HddfsExfat, BootNotZeroed) {
    ChangeBootSector([](uint8_t *boot) {
        boot[11] = 0x00;
        boot[12] = 0x02; // 512 bytes per sector, as a FAT volume says it
    });
    ExpectNotMounted();
}

// A file system revision 2.x: a later layout this driver does not know.
TEST_F(HddfsExfat, BootRevisionTwo) {
    ChangeBootSector([](uint8_t *boot) {
        boot[105] = 2;
    });
    ExpectNotMounted();
}

// --- Volumes larger than 16 TiB: the file cache numbers the 4 KB blocks of a device, and 32 bits of them end at 16 TiB

// A disk of 20 TiB (sparse: it costs what is written), formatted by the kernel's formatter: 128 KB clusters, the cluster heap to the disk's end.
class HddfsExfatLarge : public HddfsExfat {
  protected:
    static constexpr uint64_t TIB = 1ull << 40;

    uint64_t CountDiskSectors() const override {
        return 20 * TIB / host::DISK_SECTOR_SIZE;
    }

    // The first cluster that starts 16 TiB or more into the volume.
    uint32_t FindFirstClusterPast16TiB() const {
        return 2 + (uint32_t)((Geometry.VolumeOffset + 16 * TIB - Geometry.HeapOffset + Cluster - 1) / Cluster);
    }

    // A cluster past 16 TiB whose twin 16 TiB lower (where a block number cut to 32 bits leads) is a free cluster near the heap's start.
    uint32_t FindClusterWithFreeTwin() const {
        return 2 + 4096 + (uint32_t)(16 * TIB / Cluster); // the bitmap, the up-case table and the root are the heap's first 170 or so
    }
};

// A file whose cluster is 16 TiB into the volume: a read and a write of a few bytes (through the cache: whole sectors go straight to the disk) reach that
// cluster, not the one 16 TiB lower.
TEST_F(HddfsExfatLarge, FilePast16TiB) {
    std::vector<UCHAR> high = MakePatternData(Cluster, 2), low = MakePatternData(Cluster, 3), piece = MakePatternData(50, 4);
    MakeFile(E + "\\high.bin", MakePatternData(Cluster, 1));
    uint32_t far = FindClusterWithFreeTwin();
    uint64_t farAt = Geometry.ClusterOffset(far), lowAt = farAt - 16 * TIB;
    ASSERT_GE(farAt - Geometry.VolumeOffset, 16 * TIB);
    ChangeEntrySet("\\E\\high.bin", [&](uint8_t *set) {
        SetAllocation(set, far, Cluster, true);
        MarkInBitmap(far);
        Disk.Write(farAt, high.data(), high.size());
        Disk.Write(lowAt, low.data(), low.size());
    });
    HANDLE file;
    ASSERT_EQ(CreateFile(E + "\\high.bin", FILE_OPEN, &file), STATUS_SUCCESS);
    std::vector<UCHAR> read;
    EXPECT_EQ(ReadFile(file, 10, 100, &read), STATUS_SUCCESS);
    EXPECT_TRUE(read == std::vector<UCHAR>(high.begin() + 10, high.begin() + 110)) << "the bytes read are not the file's";
    EXPECT_EQ(WriteFile(file, 7, piece), STATUS_SUCCESS);
    NtClose(file);
    EXPECT_EQ(host::EjectDisk(), 0u);
    std::copy(piece.begin(), piece.end(), high.begin() + 7);
    EXPECT_TRUE(Disk.Bytes(farAt, Cluster) == high) << "the file's cluster does not hold what was written";
    EXPECT_TRUE(Disk.Bytes(lowAt, Cluster) == low) << "the cluster 16 TiB lower was written";
}

// With every cluster below 16 TiB in use, a new folder and a file in it are given clusters past it: after the disk is put back in, the folder still lists
// the file and the file reads back (a folder's entries always go through the cache).
TEST_F(HddfsExfatLarge, FolderPast16TiB) {
    uint32_t far = FindFirstClusterPast16TiB();
    EXPECT_EQ(host::EjectDisk(), 0u);
    std::vector<uint8_t> used((far - 2) / 8, 0xFF);
    Disk.Write(Geometry.BitmapOffset, used.data(), used.size());
    for (uint32_t cluster = 2 + (far - 2) / 8 * 8; cluster < far; cluster++)
        MarkInBitmap(cluster);
    std::vector<uint8_t> boot = Disk.Bytes(Geometry.VolumeOffset, 12 * host::DISK_SECTOR_SIZE);
    host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
    std::vector<UCHAR> data = MakePatternData(1000, 5);
    MakeFolder(E + "\\folder");
    MakeFile(E + "\\folder\\a.bin", data);
    EXPECT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck check = Volume.Check(Disk);
    ASSERT_EQ(check.Files.count("\\E\\folder"), 1u);
    EXPECT_GE(check.Files["\\E\\folder"].Clusters.at(0), far);
    EXPECT_EQ(check.Files.count("\\E\\folder\\a.bin"), 1u) << "the folder does not list the file";
    std::vector<uint8_t> bootAfter = Disk.Bytes(Geometry.VolumeOffset, 12 * host::DISK_SECTOR_SIZE);
    bootAfter[106] = boot[106]; // the volume flags (dirty) change with use
    EXPECT_TRUE(bootAfter == boot) << "the boot region was written";
    host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
    ExpectFileHolds(E + "\\folder\\a.bin", data);
}

// --- The volume check itself: each kind of finding, made by changing a clean volume's bytes with the disk out of the drive

// --- The disk check (kernel/modules/disk_check.cpp, spec/oxos_internal/61): what a power cut leaves is found and mended, anything else is left alone

// The disk put back in the drive as it is in the image, and the volume checked (and mended, with Repair).
#define CHECK_DISK(Repair, Report)                                                                                                                         \
    do {                                                                                                                                                   \
        host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);                                                                                  \
        Report = {sizeof(OXOS_DISK_CHECK_REPORT)};                                                                                                         \
        ASSERT_EQ(modules::CheckDisk(E.c_str(), Repair ? OXOS_DISK_CHECK_REPAIR : 0, &Report), STATUS_SUCCESS);                                           \
        EXPECT_EQ(host::EjectDisk(), 0u);                                                                                                                  \
    } while (0)

// The disk check frees clusters nothing owns and marks the ones in use.
TEST_F(HddfsExfat, DiskCheckLostClusters) {
    MakeFolder(E + "\\folder");
    MakeFile(E + "\\folder\\a.bin", MakePatternData(3 * Cluster, 1));
    MakeContiguousFile("b.bin", MakePatternData(2 * Cluster + 9, 2));
    EXPECT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck clean = Volume.Check(Disk);
    EXPECT_EQ(host::JudgeVolume(clean, clean, {}).State, VolumeState::CLEAN);
    OXOS_DISK_CHECK_REPORT report;
    CHECK_DISK(true, report);
    EXPECT_EQ(report.LostClusters + report.SecondNames + report.UnmarkedClusters + report.Damage + report.Repaired, 0u) << "a clean volume";
    // A cluster nothing owns marked used, and one of a.bin's not marked.
    std::vector<uint32_t> chain = clean.Files["\\E\\folder\\a.bin"].Clusters;
    ASSERT_EQ(chain.size(), 3u);
    auto setBit = [&](uint32_t cluster, bool used) {
        uint64_t at = Geometry.BitmapOffset + (cluster - 2) / 8;
        uint8_t byte = Disk.Bytes(at, 1)[0], bit = (uint8_t)(1 << ((cluster - 2) & 7));
        byte = used ? byte | bit : byte & ~bit;
        Disk.Write(at, &byte, 1);
    };
    setBit(chain[2] + 40, true);
    setBit(chain[1], false);
    CHECK_DISK(false, report);
    EXPECT_EQ(report.LostClusters, 1u);
    EXPECT_EQ(report.UnmarkedClusters, 1u);
    EXPECT_EQ(report.Repaired, 0u);
    EXPECT_NE(host::JudgeVolume(clean, Volume.Check(Disk), {}).State, VolumeState::CLEAN) << "a check without a repair changes nothing";
    CHECK_DISK(true, report);
    EXPECT_EQ(report.LostClusters, 1u);
    EXPECT_EQ(report.UnmarkedClusters, 1u);
    EXPECT_EQ(report.Damage, 0u);
    EXPECT_EQ(report.Repaired, 1u);
    EXPECT_EQ(host::JudgeVolume(clean, Volume.Check(Disk), {}).State, VolumeState::CLEAN);
    host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
    ExpectFileHolds(E + "\\folder\\a.bin", MakePatternData(3 * Cluster, 1));
    ExpectFileHolds(E + "\\b.bin", MakePatternData(2 * Cluster + 9, 2));
}

// The disk check removes the second name of a file.
TEST_F(HddfsExfat, DiskCheckSecondName) {
    MakeFolder(E + "\\sub");
    MakeFile(E + "\\a.bin", MakePatternData(2 * Cluster, 1));
    EXPECT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck clean = Volume.Check(Disk);
    // a.bin's entry set written into the empty folder sub as well, as a move of a.bin into sub that was cut before the old set was cleared leaves it.
    const host::CheckedFile a = clean.Files["\\E\\a.bin"], sub = clean.Files["\\E\\sub"];
    std::vector<uint8_t> set = Disk.Bytes(a.EntryOffset, a.EntryCount * 32);
    Disk.Write(Geometry.ClusterOffset(sub.Clusters[0]), set.data(), set.size());
    ASSERT_EQ(Volume.Check(Disk).Shared.size(), 1u);
    OXOS_DISK_CHECK_REPORT report;
    CHECK_DISK(true, report);
    EXPECT_EQ(report.SecondNames, 1u);
    EXPECT_EQ(report.LostClusters + report.UnmarkedClusters + report.Damage, 0u);
    EXPECT_EQ(report.Repaired, 1u);
    host::VolumeCheck mended = Volume.Check(Disk);
    EXPECT_TRUE(mended.Shared.empty() && mended.Leaks.empty() && mended.Damage.empty());
    EXPECT_EQ(mended.Files.count("\\E\\a.bin") + mended.Files.count("\\E\\sub\\a.bin"), 1u) << "one of the two names is left";
    host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
    ExpectFileHolds(E + (mended.Files.count("\\E\\a.bin") ? "\\a.bin" : "\\sub\\a.bin"), MakePatternData(2 * Cluster, 1));
}

// The disk check clears the dirty flag it found and leaves damage alone.
TEST_F(HddfsExfat, DiskCheckDirtyFlag) {
    MakeFile(E + "\\a.bin", MakePatternData(3 * Cluster, 1));
    MakeFile(E + "\\b.bin", MakePatternData(Cluster, 2));
    EXPECT_EQ(host::EjectDisk(), 0u);
    ASSERT_TRUE(IsMarkedDirty()) << "the power went while the volume was in use";
    host::VolumeCheck clean = Volume.Check(Disk);
    // A check without a repair leaves the flag; a repair that finds the volume whole clears it.
    filesystems::EXFATDirtyIsOurs = FALSE; // a cold boot
    OXOS_DISK_CHECK_REPORT report;
    CHECK_DISK(false, report);
    EXPECT_TRUE(IsMarkedDirty());
    EXPECT_EQ(report.WholeDisk, 1u);
    EXPECT_EQ(report.NotClosed, 1u) << "found so at the power-on";
    // Only the state asked for: nothing is walked.
    host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
    report = {sizeof(OXOS_DISK_CHECK_REPORT)};
    ASSERT_EQ(modules::CheckDisk(E.c_str(), OXOS_DISK_CHECK_STATE_ONLY | OXOS_DISK_CHECK_REPAIR, &report), STATUS_SUCCESS);
    EXPECT_EQ(host::EjectDisk(), 0u);
    EXPECT_EQ(report.Entries, 0u);
    EXPECT_EQ(report.NotClosed, 1u);
    EXPECT_TRUE(IsMarkedDirty()) << "asking for the state clears nothing";
    CHECK_DISK(true, report);
    EXPECT_EQ(report.Repaired, 0u) << "nothing to mend";
    EXPECT_EQ(report.NotClosed, 0u);
    EXPECT_FALSE(IsMarkedDirty());
    // b.bin made to start in a.bin's first cluster with its own length: two files in one cluster, which no repair is tried for, and the flag stays.
    ChangeEntrySet("\\E\\b.bin", [&](uint8_t *set) {
        memcpy(set + STREAM_FIRST_CLUSTER, &clean.Files["\\E\\a.bin"].FirstCluster, sizeof(uint32_t));
    });
    EXPECT_EQ(host::EjectDisk(), 0u);
    std::vector<uint8_t> sector = ReadBootSector();
    sector[106] |= 2;
    Disk.Write(Volume.StartSector * host::DISK_SECTOR_SIZE, sector.data(), sector.size());
    filesystems::EXFATDirtyIsOurs = FALSE;
    host::VolumeCheck damaged = Volume.Check(Disk);
    CHECK_DISK(true, report);
    EXPECT_GE(report.Damage, 1u);
    EXPECT_EQ(report.Repaired, 0u);
    EXPECT_EQ(report.NotClosed, 1u);
    EXPECT_TRUE(IsMarkedDirty());
    EXPECT_EQ(Volume.Check(Disk).Leaks, damaged.Leaks) << "nothing was freed";
}

// The disk put back in the drive as it is in the image, and the files of Report's TruncateMask cut at their break (the report as the last check left it).
#define TRUNCATE_DISK(Report)                                                                                                                              \
    do {                                                                                                                                                   \
        host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);                                                                                  \
        ASSERT_EQ(modules::CheckDisk(E.c_str(), OXOS_DISK_CHECK_REPAIR | OXOS_DISK_CHECK_TRUNCATE, &Report), STATUS_SUCCESS);                              \
        EXPECT_EQ(host::EjectDisk(), 0u);                                                                                                                  \
    } while (0)

// A file whose chain is broken is named and, on request, cut at the break: a chained file whose chain ends early, and a file of consecutive clusters
// whose length runs on into another file's cluster.
TEST_F(HddfsExfat, DiskCheckTruncate) {
    std::vector<UCHAR> data = MakePatternData(4 * Cluster, 1);
    MakeFile(E + "\\e.bin", MakePatternData(Cluster, 5));
    MakeFile(E + "\\a.bin", data);
    MakeContiguousFile("c.bin", MakePatternData(2 * Cluster, 3));
    // e.bin grows by a cluster, which lies right after c.bin's two: e.bin is met before c.bin, so that cluster is e.bin's.
    HANDLE file;
    ASSERT_EQ(CreateFile(E + "\\e.bin", FILE_OPEN, &file), STATUS_SUCCESS);
    ASSERT_EQ(WriteFile(file, Cluster, MakePatternData(Cluster, 6)), STATUS_SUCCESS);
    NtClose(file);
    EXPECT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck clean = Volume.Check(Disk);
    std::vector<uint32_t> a = clean.Files["\\E\\a.bin"].Clusters, c = clean.Files["\\E\\c.bin"].Clusters, e = clean.Files["\\E\\e.bin"].Clusters;
    ASSERT_EQ(a.size(), 4u);
    ASSERT_EQ(c.size(), 2u);
    ASSERT_EQ(e.size(), 2u);
    ASSERT_EQ(e[1], c[1] + 1) << "e.bin's second cluster follows c.bin";
    // a.bin's chain ends after two clusters, where its length needs four. c.bin's length is set to three clusters: its third is e.bin's.
    uint32_t end = 0xFFFFFFFF;
    Disk.Write(Geometry.FatOffset + 4ull * a[1], &end, sizeof(end));
    host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
    ChangeEntrySet("\\E\\c.bin", [&](uint8_t *set) {
        uint64_t length = 3ull * Cluster;
        memcpy(set + STREAM_VALID_LENGTH, &length, sizeof(length));
        memcpy(set + STREAM_LENGTH, &length, sizeof(length));
    });
    EXPECT_EQ(host::EjectDisk(), 0u);
    filesystems::EXFATDirtyIsOurs = FALSE; // a cold boot
    OXOS_DISK_CHECK_REPORT report;
    CHECK_DISK(true, report);
    EXPECT_EQ(report.Damage, 2u);
    ASSERT_EQ(report.BrokenFiles, 2u);
    EXPECT_STREQ(report.Files[0], "\\E\\a.bin");
    EXPECT_STREQ(report.Files[1], "\\E\\c.bin");
    EXPECT_EQ(report.Truncated, 0u);
    EXPECT_TRUE(IsMarkedDirty()) << "damage left: the flag stays";
    report.TruncateMask = 3;
    TRUNCATE_DISK(report);
    EXPECT_EQ(report.Truncated, 2u);
    EXPECT_EQ(report.Damage, 0u);
    EXPECT_EQ(report.BrokenFiles, 0u);
    EXPECT_FALSE(IsMarkedDirty()) << "the volume is whole";
    host::VolumeCheck after = Volume.Check(Disk);
    EXPECT_TRUE(after.Damage.empty());
    EXPECT_TRUE(after.Shared.empty());
    EXPECT_TRUE(after.Leaks.empty()) << "a.bin's two clusters past the break were freed";
    EXPECT_EQ(after.Files["\\E\\a.bin"].Size, 2ull * Cluster);
    EXPECT_EQ(after.Files["\\E\\c.bin"].Size, 2ull * Cluster);
    EXPECT_EQ(after.Files["\\E\\e.bin"].DataHash, clean.Files["\\E\\e.bin"].DataHash);
    host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
    ExpectFileHolds(E + "\\a.bin", std::vector<UCHAR>(data.begin(), data.begin() + 2 * Cluster));
    EXPECT_EQ(host::EjectDisk(), 0u);
}

// After a check that left damage, the disk's flag stays until the caller says the user has been told; the damage is found again by the next check.
TEST_F(HddfsExfat, DiskCheckAcknowledge) {
    MakeFile(E + "\\a.bin", MakePatternData(3 * Cluster, 1));
    EXPECT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck clean = Volume.Check(Disk);
    uint32_t end = 0xFFFFFFFF;
    Disk.Write(Geometry.FatOffset + 4ull * clean.Files["\\E\\a.bin"].FirstCluster, &end, sizeof(end));
    filesystems::EXFATDirtyIsOurs = FALSE; // a cold boot
    OXOS_DISK_CHECK_REPORT report;
    CHECK_DISK(true, report);
    EXPECT_EQ(report.Damage, 1u);
    EXPECT_EQ(report.NotClosed, 1u);
    EXPECT_TRUE(IsMarkedDirty());
    host::InsertEXFATDisk(&Disk, Volume.StartSector, Volume.Sectors);
    report = {sizeof(OXOS_DISK_CHECK_REPORT)};
    ASSERT_EQ(modules::CheckDisk(E.c_str(), OXOS_DISK_CHECK_STATE_ONLY | OXOS_DISK_CHECK_ACKNOWLEDGE, &report), STATUS_SUCCESS);
    EXPECT_EQ(report.NotClosed, 0u);
    EXPECT_EQ(host::EjectDisk(), 0u);
    EXPECT_FALSE(IsMarkedDirty());
    CHECK_DISK(false, report);
    EXPECT_EQ(report.BrokenFiles, 1u);
    EXPECT_STREQ(report.Files[0], "\\E\\a.bin");
}

// The harness's own volume check finds a leak.
TEST_F(HddfsExfat, VolumeCheckLeak) {
    MakeFile(E + "\\a.bin", MakePatternData(2 * Cluster, 1));
    EXPECT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck clean = Volume.Check(Disk);
    EXPECT_EQ(host::JudgeVolume(clean, clean, {}).State, VolumeState::CLEAN);
    uint32_t free = clean.Files["\\E\\a.bin"].Clusters.back() + 5; // a free cluster: its bit in the bitmap set
    std::vector<uint8_t> byte = Disk.Bytes(Geometry.BitmapOffset + (free - 2) / 8, 1);
    byte[0] |= (uint8_t)(1 << ((free - 2) & 7));
    Disk.Write(Geometry.BitmapOffset + (free - 2) / 8, byte.data(), 1);
    host::Verdict verdict = host::JudgeVolume(clean, Volume.Check(Disk), {});
    EXPECT_EQ(verdict.State, VolumeState::LEAK_ONLY);
    ASSERT_EQ(verdict.Findings.size(), 1u);
    EXPECT_NE(verdict.Findings[0].find("cluster " + std::to_string(free) + " is marked used"), std::string::npos) << verdict.Findings[0];
}

// The harness's own volume check finds a free cluster in a file.
TEST_F(HddfsExfat, VolumeCheckFreeCluster) {
    MakeFile(E + "\\a.bin", MakePatternData(2 * Cluster, 1));
    EXPECT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck clean = Volume.Check(Disk);
    uint32_t last = clean.Files["\\E\\a.bin"].Clusters.back(); // its bit in the bitmap cleared
    std::vector<uint8_t> byte = Disk.Bytes(Geometry.BitmapOffset + (last - 2) / 8, 1);
    byte[0] &= (uint8_t)~(1 << ((last - 2) & 7));
    Disk.Write(Geometry.BitmapOffset + (last - 2) / 8, byte.data(), 1);
    host::Verdict verdict = host::JudgeVolume(clean, Volume.Check(Disk), {});
    EXPECT_EQ(verdict.State, VolumeState::DAMAGE);
    ASSERT_EQ(verdict.Findings.size(), 1u);
    EXPECT_NE(verdict.Findings[0].find("\\E\\a.bin names cluster " + std::to_string(last) + ", which the allocation bitmap has free"), std::string::npos)
        << verdict.Findings[0];
}

// The harness's own volume check finds a cluster in two files, and a file gone.
TEST_F(HddfsExfat, VolumeCheckSharedCluster) {
    MakeFile(E + "\\a.bin", MakePatternData(2 * Cluster, 1));
    MakeFile(E + "\\b.bin", MakePatternData(2 * Cluster, 2));
    host::VolumeCheck clean = Volume.Check(Disk);
    // b.bin's entry set names a.bin's clusters: b.bin's own are leaked, and its data is no longer its own.
    ChangeEntrySet("\\E\\b.bin", [&](uint8_t *set) {
        SetAllocation(set, clean.Files["\\E\\a.bin"].FirstCluster, 2 * Cluster, false);
    });
    host::Verdict verdict = host::JudgeVolume(clean, Volume.Check(Disk), {});
    EXPECT_EQ(verdict.State, VolumeState::DAMAGE);
    std::string findings;
    for (const std::string &finding : verdict.Findings)
        findings += finding + "\n";
    EXPECT_NE(findings.find("damage: cluster " + std::to_string(clean.Files["\\E\\a.bin"].FirstCluster) + " is in \\E\\a.bin and in \\E\\b.bin"),
              std::string::npos)
        << findings;
    EXPECT_NE(findings.find("leak only: clusters "), std::string::npos) << findings;
    EXPECT_NE(findings.find("damage: \\E\\b.bin no longer holds the data"), std::string::npos) << findings;
    // The entry set marked not in use: the file is gone.
    ChangeEntrySet("\\E\\b.bin", [&](uint8_t *set) {
        for (size_t entry = 0; entry < 3; entry++)
            set[entry * 32] &= (uint8_t)~ENTRY_IN_USE;
    });
    verdict = host::JudgeVolume(clean, Volume.Check(Disk), {});
    ASSERT_FALSE(verdict.Findings.empty());
    EXPECT_EQ(verdict.Findings.back(), "damage: \\E\\b.bin was there before the operation and is gone");
    EXPECT_EQ(host::JudgeVolume(clean, Volume.Check(Disk), {.Deletes = {"\\E\\b.bin"}}).State, VolumeState::LEAK_ONLY) << "deleted, its clusters not yet freed";
}

// The harness's own volume check finds a wrong checksum and a short chain.
TEST_F(HddfsExfat, VolumeCheckChecksum) {
    MakeFile(E + "\\a.bin", MakePatternData(3 * Cluster, 1));
    host::VolumeCheck clean = Volume.Check(Disk);
    ChangeEntrySet(
        "\\E\\a.bin",
        [&](uint8_t *set) {
            set[4] ^= 0x20; // the archive attribute, without the checksum
        },
        true);
    host::Verdict verdict = host::JudgeVolume(clean, Volume.Check(Disk), {});
    ASSERT_EQ(verdict.Findings.size(), 1u);
    EXPECT_EQ(verdict.Findings[0], "damage: the entry set of \\E\\a.bin has a wrong checksum");
    ChangeEntrySet("\\E\\a.bin", [](uint8_t *) {
        // Nothing to change: the checksum is put right.
    });
    // The chain ended after the file's first cluster: its length needs three.
    EXPECT_EQ(host::EjectDisk(), 0u);
    uint32_t end = 0xFFFFFFFF;
    Disk.Write(Geometry.FatOffset + 4ull * clean.Files["\\E\\a.bin"].FirstCluster, &end, sizeof(end));
    verdict = host::JudgeVolume(clean, Volume.Check(Disk), {.Changes = {"\\E\\a.bin"}});
    EXPECT_EQ(verdict.State, VolumeState::DAMAGE);
    ASSERT_FALSE(verdict.Findings.empty());
    EXPECT_EQ(verdict.Findings[0], "damage: the entry set of \\E\\a.bin needs 3 clusters for its length, and its chain ends after 1");
}

// The harness's own volume check tells a file under two names from two files in one cluster.
TEST_F(HddfsExfat, VolumeCheckTwoNames) {
    const std::string longName = "a_name_of_forty_characters_in_length.bin";
    MakeFile(E + "\\a.bin", MakePatternData(2 * Cluster, 1));
    MakeFile(E + "\\next.bin", MakePatternData(Cluster, 2)); // its entry set follows a.bin's: the renamed file's set goes after it
    host::VolumeCheck clean = Volume.Check(Disk);
    uint64_t oldSet = clean.Files["\\E\\a.bin"].EntryOffset;
    HANDLE file;
    ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
    EXPECT_EQ(RenameFile(file, longName, false), STATUS_SUCCESS);
    NtClose(file);
    EXPECT_EQ(host::EjectDisk(), 0u);
    // The old entry set, which the rename marked not in use, in use again: the file under both names, as a rename that writes the new set first leaves it.
    std::vector<uint8_t> set = Disk.Bytes(oldSet, 3 * 32);
    for (size_t entry = 0; entry < 3; entry++)
        set[entry * 32] |= ENTRY_IN_USE;
    Disk.Write(oldSet, set.data(), set.size());
    host::VolumeCheck both = Volume.Check(Disk);
    EXPECT_EQ(host::JudgeVolume(clean, both, {.Renames = {{"\\E\\a.bin", "\\E\\" + longName}}}).State, VolumeState::TWO_NAMES);
    EXPECT_EQ(host::JudgeVolume(clean, both, {}).State, VolumeState::DAMAGE) << "no rename: two files in the same clusters";
}

// fsck.exfat is installed (skipped when it is not).
TEST_F(HddfsExfat, FsckInstalled) {
    if (!IsFsckInstalled())
        GTEST_SKIP() << "fsck.exfat is not installed: the power-cut tests check each volume with their own check only";
}
