// The hard disk's file system driver on an exFAT disk (kernel/src/filesystems/hddfs/, spec/oxos_internal/07_exfat_driver.md), over the fake disk: each
// operation's writes are cut off after every one of them and the volume a power cut there leaves is checked (hddfs_test.h); then entry sets that are
// damaged on the disk, and the volume check itself.
#include "hddfs_test.h"

#include <cstring>

#include <filesystems/filesystems.h>
#include <storage/disk_format.h>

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

// --- Known defect. The test expects today's state, so it passes until the driver changes; whoever corrects the driver sets the constant to the state named
// in its comment.

// Should be false. An entry set marked contiguous whose first cluster or length is outside the cluster heap is taken as it is: deleting it clears
// "bitmap bits" beyond the bitmap, overwriting it writes "FAT entries" beyond the FAT, each in some other file's or folder's clusters.
constexpr bool TODAY_DAMAGED_SET_WRITES_ASTRAY = true;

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

    void SetUp() override {
        std::vector<UCHAR> scratch(DISK_FORMAT_SCRATCH);
        DISK_FORMAT_IO io = {&Disk, WriteSectors, ReadSectors};
        DISK_FORMAT_RESULT result = {};
        ASSERT_EQ(storage::FormatDiskEXFAT(DISK_SECTORS, 0x4F584F53, filesystems::EXFATTimestamp(2026, 12, 10, 12, 0, 0), nullptr, &io, scratch.data(),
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

    const std::string E = "\\Device\\Harddisk0\\Partition1"; // the volume's folder E as a title names it: "\E" in the checks' paths
    host::DiskImage Disk{DISK_SECTORS};                      // the disk in the drive
    TestVolume Volume;                                       // its exFAT volume
    host::EXFATGeometry Geometry;                            // the volume's places and sizes
    ULONG Cluster = 0;                                       // bytes per cluster
};

} // namespace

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

TEST_F(HddfsExfat, AppendGrowsTheFile) {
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

TEST_F(HddfsExfat, CreateAFolder) {
    PowerCutReport report = CutPower({}, [&] {
        MakeFolder(E + "\\folder");
    });
    EXPECT_EQ(report.WorstState(), VolumeState::LEAK_ONLY) << report.Describe();
    MakeFile(E + "\\folder\\a.bin", MakePatternData(Cluster, 1)); // the new folder takes a file
}

TEST_F(HddfsExfat, AContiguousFileGrows) {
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

TEST_F(HddfsExfat, AContiguousFileIsDeleted) {
    MakeContiguousFile("a.bin", MakePatternData(3 * Cluster, 1));
    PowerCutReport report = CutPower({.Deletes = {"\\E\\a.bin"}}, [&] {
        EXPECT_EQ(DeleteFile(E + "\\a.bin"), STATUS_SUCCESS);
    });
    EXPECT_EQ(report.WorstState(), VolumeState::LEAK_ONLY) << report.Describe();
}

TEST_F(HddfsExfat, RenameToANameOfTheSameEntryCount) {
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

TEST_F(HddfsExfat, RenameOntoAnExistingFileWithReplace) {
    std::vector<UCHAR> data = MakePatternData(3 * Cluster, 1);
    MakeFile(E + "\\a.bin", data);
    MakeFile(E + "\\b.bin", MakePatternData(2 * Cluster, 2));
    PowerCutReport report = CutPower({.Deletes = {"\\E\\b.bin"}, .Renames = {{"\\E\\a.bin", "\\E\\b.bin"}}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(RenameFile(file, "b.bin", true), STATUS_SUCCESS);
        NtClose(file);
    });
    // The replaced file's entry set goes first, then its clusters, then the rename: a leak in between, and for two writes neither file is named b.bin.
    EXPECT_EQ(report.WorstState(), VolumeState::LEAK_ONLY) << report.Describe();
    ExpectFileHolds(E + "\\b.bin", data);
}

// --- Operations that a power cut turns into damage today

TEST_F(HddfsExfat, OverwriteIfAnExistingFile) {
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

TEST_F(HddfsExfat, SupersedeAnExistingFile) {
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

TEST_F(HddfsExfat, TruncateToASmallerSize) {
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

TEST_F(HddfsExfat, AContiguousFileIsTruncated) {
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

TEST_F(HddfsExfat, RenameToANameNeedingMoreEntries) {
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

TEST_F(HddfsExfat, MoveToAnotherFolder) {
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

TEST_F(HddfsExfat, DeleteWithAFirstClusterOutsideTheHeap) {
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
    // Today: bit 0 of the root directory's first byte is cleared (its volume label entry, type 0x83, becomes 0x82).
    EXPECT_EQ(!stray.empty(), TODAY_DAMAGED_SET_WRITES_ASTRAY) << stray;
    EXPECT_TRUE(host::ListRefusedDiskRequests().empty()) << "a request reached outside the volume";
}

TEST_F(HddfsExfat, OverwriteWithAFirstClusterOutsideTheHeap) {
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
    // Today: an end-of-chain mark is written over the first four bytes of victim.bin.
    EXPECT_EQ(!stray.empty(), TODAY_DAMAGED_SET_WRITES_ASTRAY) << stray;
    EXPECT_TRUE(host::ListRefusedDiskRequests().empty()) << "a request reached outside the volume";
}

TEST_F(HddfsExfat, DeleteWithALengthOutsideTheHeap) {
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
    // Today: the first 100 bytes of the up-case table (the cluster after the bitmap's) are zeroed, and the bitmap has other.bin's clusters free.
    EXPECT_EQ(!stray.empty(), TODAY_DAMAGED_SET_WRITES_ASTRAY) << stray;
    EXPECT_TRUE(host::ListRefusedDiskRequests().empty()) << "a request reached outside the volume";
}

TEST_F(HddfsExfat, OverwriteWithALengthOutsideTheHeap) {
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
    // Today: chain values are written over the allocation bitmap (the cluster after the FAT) and the first 100 bytes of the up-case table after it.
    EXPECT_EQ(!stray.empty(), TODAY_DAMAGED_SET_WRITES_ASTRAY) << stray;
    EXPECT_TRUE(host::ListRefusedDiskRequests().empty()) << "a request reached outside the volume";
}

// --- The volume check itself: each kind of finding, made by changing a clean volume's bytes with the disk out of the drive

TEST_F(HddfsExfat, TheCheckFindsALeak) {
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

TEST_F(HddfsExfat, TheCheckFindsAFreeClusterInAFile) {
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

TEST_F(HddfsExfat, TheCheckFindsAClusterInTwoFilesAndAFileGone) {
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

TEST_F(HddfsExfat, TheCheckFindsAWrongChecksumAndAShortChain) {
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

TEST_F(HddfsExfat, TheCheckTellsAFileUnderTwoNamesFromTwoFilesInOneCluster) {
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

TEST_F(HddfsExfat, FsckExfatIsInstalled) {
    if (!IsFsckInstalled())
        GTEST_SKIP() << "fsck.exfat is not installed: the power-cut tests check each volume with their own check only";
}
