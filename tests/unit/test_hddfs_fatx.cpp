// The hard disk's file system driver on a FATX volume (kernel/src/filesystems/hddfs/, spec/stock/04 §6, spec/stock/04b), over the fake disk: each
// operation's writes are cut off after every one of them and the volume a power cut there leaves is checked (hddfs_test.h); then the volume check itself.
#include "hddfs_test.h"

#include <filesystems/hddfs/hddfs.h>

using namespace xk; // the kernel's subsystems as filesystems::, ...
using namespace hddfs_test;
using host::VolumeState;

namespace {

// --- What a power cut inside each of these operations may leave at worst. The driver orders its writes for exactly this (HDDFSSetFileSize, HDDFSRename,
// FATXMapDirent): a test that finds a worse state has found a write that moved to the wrong place.

// An overwriting open (FILE_OVERWRITE_IF, FILE_OVERWRITE, FILE_SUPERSEDE) and a truncation write the directory entry first and free the chain afterwards:
// a cut leaves a chain that nothing names. (Until 2026-12-10 the chain was freed first, and the entry named free clusters.)
constexpr VolumeState TODAY_OVERWRITE = VolumeState::LEAK_ONLY;
constexpr VolumeState TODAY_TRUNCATE = VolumeState::LEAK_ONLY;
// A move writes an empty entry into the new folder, then the file's own entry over it, then deletes the old entry: a cut leaves the file under both names
// at worst. (Until 2026-12-10: an entry with the first cluster and no size, the old entry deleted, the size written last.)
constexpr VolumeState TODAY_MOVE = VolumeState::TWO_NAMES;

// A folder that needs another cluster fills it with end markers before its chain reaches it. (Until 2026-12-10 it was linked first, and the folder ended in
// whatever the cluster held before.)
constexpr VolumeState TODAY_FOLDER_GROWTH = VolumeState::LEAK_ONLY;

// A FATX volume made here, in the drive as \Device\Harddisk0\Partition1 where a retail disk has E:.
class HddfsFatx : public testing::Test {
  protected:
    static constexpr uint64_t PARTITION_START = 0x55F400; // E:'s first sector on a retail disk
    static constexpr uint64_t SMALL_VOLUME = 64u << 11;   // 64 MB in sectors: under 4096 clusters, 16-bit FAT entries
    static constexpr uint64_t LARGE_VOLUME = 1024u << 11; // 1 GB in sectors: under 65536 clusters, 32-bit FAT entries
    static constexpr ULONG SECTORS_PER_CLUSTER = 32;      // 16 KB, as retail volumes

    void SetUp() override {
        Format(SMALL_VOLUME);
    }

    // Takes the disk out, if a test has not done so already.
    void TearDown() override {
        EXPECT_EQ(host::EjectDisk(), 0u) << "a file was left open";
    }

    // A new disk in the drive with an empty FATX volume of Sectors sectors: the header, a FAT that gives the root directory its one cluster, and that
    // cluster filled with end markers.
    void Format(uint64_t sectors) {
        Disk = host::DiskImage(PARTITION_START + sectors);
        const ULONG header[4] = {filesystems::FATX_SIGNATURE, 0x4F584F53, SECTORS_PER_CLUSTER, 1}; // signature, serial, cluster size, the root's cluster
        Disk.Write(PARTITION_START * host::DISK_SECTOR_SIZE, header, sizeof(header));
        Volume = {&Disk, PARTITION_START, sectors, false};
        ASSERT_TRUE(host::ReadFATXGeometry(Disk, PARTITION_START, sectors, &Geometry));
        Cluster = Geometry.ClusterBytes;
        // Entry 0 marks the medium, entry 1 ends the root directory's chain.
        const USHORT narrow[2] = {0xFFF8, 0xFFFF};
        const ULONG wide[2] = {0xFFFFFFF8, filesystems::HDDFS_CLUSTER_LAST};
        if (Geometry.FatEntryBytes == 2)
            Disk.Write(Geometry.FatOffset, narrow, sizeof(narrow));
        else
            Disk.Write(Geometry.FatOffset, wide, sizeof(wide));
        std::vector<UCHAR> root(Cluster, filesystems::FATX_DIRENT_NEVER_USED2);
        Disk.Write(Geometry.ClusterOffset(Geometry.RootCluster), root.data(), root.size());
        host::InsertFATXDisk(&Disk, 1, PARTITION_START, sectors);
    }

    // The power-cut check of Operation; the volume must be clean before it and after all of it.
    PowerCutReport CutPower(const host::OperationEffect &effect, const std::function<void()> &operation) {
        PowerCutReport report = CutPowerAtEveryWrite(Volume, effect, operation);
        EXPECT_EQ(report.Prefixes.front().State, VolumeState::CLEAN) << "before the operation\n" << report.Describe();
        EXPECT_EQ(report.Prefixes.back().State, VolumeState::CLEAN) << "after the whole operation\n" << report.Describe();
        return report;
    }

    // A cluster's FAT entry on the disk, in either width.
    void SetFatEntry(uint32_t cluster, uint32_t value) {
        Disk.Write(Geometry.FatOffset + (uint64_t)cluster * Geometry.FatEntryBytes, &value, Geometry.FatEntryBytes);
    }

    const std::string E = "\\Device\\Harddisk0\\Partition1"; // the volume as a title names it: its root is "" in the checks' paths
    host::DiskImage Disk{0};                                 // the disk in the drive
    TestVolume Volume;                                       // its FATX volume
    host::FATXGeometry Geometry;                             // the volume's places and sizes
    ULONG Cluster = 0;                                       // bytes per cluster
};

} // namespace

// --- Operations that a power cut may only turn into a leak

TEST_F(HddfsFatx, CreateWriteClose) {
    std::vector<UCHAR> data = MakePatternData(2 * Cluster + 1000, 1);
    PowerCutReport report = CutPower({}, [&] {
        MakeFile(E + "\\a.bin", data);
    });
    EXPECT_EQ(report.WorstState(), VolumeState::LEAK_ONLY) << report.Describe();
    ExpectFileHolds(E + "\\a.bin", data);
}

TEST_F(HddfsFatx, NamesMayHoldEveryByteFrom0x7FUp) {
    // The stock kernels accept the bytes from 0x7F up in a FATX name (4627 refuses 40 of them by accident; user, 2026-12-10: accept all).
    std::string name = E + "\\caf\xE9 \x7F\x80\xFF.txt";
    std::vector<UCHAR> data = MakePatternData(100, 3);
    MakeFile(name, data);
    ExpectFileHolds(name, data);
    EXPECT_EQ(DeleteFile(name), STATUS_SUCCESS);
}

TEST_F(HddfsFatx, NoRequestStaysCountedAsInProgress) {
    // The power-off sequence waits for this count to reach 0 (spec/oxos_internal/58 §3): every way out of a request must give its count back.
    MakeFile(E + "\\a.bin", MakePatternData(2 * Cluster + 1000, 1));
    ExpectFileHolds(E + "\\a.bin", MakePatternData(2 * Cluster + 1000, 1));
    EXPECT_EQ(DeleteFile(E + "\\a.bin"), STATUS_SUCCESS);
    EXPECT_NE(DeleteFile(E + "\\not_there.bin"), STATUS_SUCCESS) << "a request that fails is counted out too";
    EXPECT_EQ(filesystems::HDDFSCallsInProgress, 0);
}

// NtFlushBuffersFile needs no write access (the stock kernel's answers to the conformance title's io.flush): on a handle opened for reading, a
// folder's and the volume's it succeeds, and the status block is written.
TEST_F(HddfsFatx, AFlushSucceedsOnAHandleOpenedForReadingAFolderAndTheVolume) {
    MakeFile(E + "\\a.bin", MakePatternData(100, 1));
    MakeFolder(E + "\\folder");
    auto open = [&](const std::string &path, ULONG access, ULONG options) {
        OBJECT_STRING name = {(USHORT)path.size(), (USHORT)path.size(), (PCHAR)path.data()};
        OBJECT_ATTRIBUTES attributes = {nullptr, &name, OBJ_CASE_INSENSITIVE};
        IO_STATUS_BLOCK opened;
        HANDLE handle = nullptr;
        EXPECT_EQ(NtOpenFile(&handle, access, &attributes, &opened, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, options), STATUS_SUCCESS) << path;
        return handle;
    };
    IO_STATUS_BLOCK iosb = {};
    iosb.Status = 0x5555;
    HANDLE file = open(E + "\\a.bin", GENERIC_READ | SYNCHRONIZE, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
    EXPECT_EQ(NtFlushBuffersFile(file, &iosb), STATUS_SUCCESS);
    EXPECT_EQ(iosb.Status, STATUS_SUCCESS);
    NtClose(file);
    HANDLE folder = open(E + "\\folder", GENERIC_READ | SYNCHRONIZE, FILE_SYNCHRONOUS_IO_NONALERT | FILE_DIRECTORY_FILE);
    EXPECT_EQ(NtFlushBuffersFile(folder, &iosb), STATUS_SUCCESS);
    NtClose(folder);
    HANDLE volume = open(E, GENERIC_READ | SYNCHRONIZE, FILE_SYNCHRONOUS_IO_NONALERT);
    EXPECT_EQ(NtFlushBuffersFile(volume, &iosb), STATUS_SUCCESS);
    NtClose(volume);
}

// A file that is open is not overwritten or superseded through a second open, whatever sharing both allow: STATUS_SHARING_VIOLATION, and the file
// keeps its data (the stock kernel's answers to the conformance title's io.create.sharing). Once the first handle is closed, it is.
TEST_F(HddfsFatx, AnOpenFileIsNotOverwrittenThroughASecondOpen) {
    const std::vector<UCHAR> data = MakePatternData(3000, 1);
    MakeFile(E + "\\a.bin", data);
    ULONG information = 0;
    auto open = [&](ULONG disposition, HANDLE *handle) {
        const std::string path = E + "\\a.bin";
        OBJECT_STRING name = {(USHORT)path.size(), (USHORT)path.size(), (PCHAR)path.data()};
        OBJECT_ATTRIBUTES attributes = {nullptr, &name, OBJ_CASE_INSENSITIVE};
        IO_STATUS_BLOCK iosb = {};
        NTSTATUS status = NtCreateFile(handle, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &attributes, &iosb, nullptr, FILE_ATTRIBUTE_NORMAL,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, disposition,
                                       FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
        information = (ULONG)iosb.Information;
        return status;
    };
    HANDLE holder = nullptr, second = nullptr;
    ASSERT_EQ(open(FILE_OPEN, &holder), STATUS_SUCCESS);
    for (ULONG disposition : {(ULONG)FILE_OVERWRITE, (ULONG)FILE_SUPERSEDE, (ULONG)FILE_OVERWRITE_IF}) {
        EXPECT_EQ(open(disposition, &second), STATUS_SHARING_VIOLATION) << disposition;
        std::vector<UCHAR> held;
        EXPECT_EQ(ReadFile(holder, 0, (ULONG)data.size() + 1, &held), STATUS_SUCCESS);
        EXPECT_EQ(held, data) << "the file is as it was, read through the handle that has it open";
    }
    EXPECT_EQ(open(FILE_OPEN, &second), STATUS_SUCCESS) << "a plain second open is still shared";
    EXPECT_EQ(NtClose(second), STATUS_SUCCESS);
    EXPECT_EQ(NtClose(holder), STATUS_SUCCESS);
    ASSERT_EQ(open(FILE_OVERWRITE, &second), STATUS_SUCCESS) << "not open any more";
    EXPECT_EQ(information, 3u) << "FILE_OVERWRITTEN";
    EXPECT_EQ(NtClose(second), STATUS_SUCCESS);
    ASSERT_EQ(open(FILE_SUPERSEDE, &second), STATUS_SUCCESS);
    EXPECT_EQ(information, 3u) << "a supersede of an existing file reports 3 as well, as on the stock kernel";
    EXPECT_EQ(NtClose(second), STATUS_SUCCESS);
    ExpectFileHolds(E + "\\a.bin", {});
}

// --- A dismounted volume, and writes through the volume's own handle

constexpr NTSTATUS VOLUME_DISMOUNTED = (NTSTATUS)0xC000026E, NAME_NOT_FOUND = (NTSTATUS)0xC0000034;

TEST_F(HddfsFatx, AHandleThatOutlivesADismountServesNothingAndWritesNothing) {
    // A title formats a partition through its volume handle and dismounts it. A file handle opened before that still names the old volume's clusters and
    // directory entry: every request on it is refused, and closing it writes nothing. (It used to be served from the old layout, and its close rewrote its
    // entry or deleted the file there, into whatever the format had put in those places.)
    std::vector<UCHAR> data = MakePatternData(Cluster, 1);
    MakeFile(E + "\\kept.bin", data);
    MakeFile(E + "\\doomed.bin", data);
    HANDLE kept, doomed, volume;
    IO_STATUS_BLOCK iosb;
    ASSERT_EQ(CreateFile(E + "\\kept.bin", FILE_OPEN, &kept), STATUS_SUCCESS);
    ASSERT_EQ(WriteFile(kept, Cluster, data), STATUS_SUCCESS); // grown: its entry is written when it is closed
    ASSERT_EQ(CreateFile(E + "\\doomed.bin", FILE_OPEN, &doomed), STATUS_SUCCESS);
    FILE_DISPOSITION_INFORMATION dispose = {TRUE};
    ASSERT_EQ(NtSetInformationFile(doomed, &iosb, &dispose, sizeof(dispose), FileDispositionInformation), STATUS_SUCCESS); // deleted when it is closed

    ASSERT_EQ(CreateFile(E, FILE_OPEN, &volume), STATUS_SUCCESS);
    EXPECT_EQ(NtFsControlFile(volume, nullptr, nullptr, nullptr, &iosb, FSCTL_DISMOUNT_VOLUME, nullptr, 0, nullptr, 0), STATUS_SUCCESS);
    EXPECT_EQ(NtFsControlFile(volume, nullptr, nullptr, nullptr, &iosb, FSCTL_DISMOUNT_VOLUME, nullptr, 0, nullptr, 0), VOLUME_DISMOUNTED) << "twice";

    std::vector<UCHAR> read;
    EXPECT_EQ(ReadFile(kept, 0, 512, &read), VOLUME_DISMOUNTED);
    EXPECT_EQ(WriteFile(kept, 0, data), VOLUME_DISMOUNTED);
    EXPECT_EQ(SetEndOfFile(kept, 0), VOLUME_DISMOUNTED);
    FILE_NETWORK_OPEN_INFORMATION information;
    EXPECT_EQ(NtQueryInformationFile(kept, &iosb, &information, sizeof(information), FileNetworkOpenInformation), VOLUME_DISMOUNTED);
    struct {
        LARGE_INTEGER Total, Available;
        ULONG SectorsPerUnit, BytesPerSector;
    } size;
    EXPECT_EQ(NtQueryVolumeInformationFile(kept, &iosb, &size, sizeof(size), FileFsSizeInformation), VOLUME_DISMOUNTED);
    EXPECT_EQ(NtFlushBuffersFile(kept, &iosb), VOLUME_DISMOUNTED);

    host::StartDiskLog();
    NtClose(kept);
    NtClose(doomed);
    NtClose(volume);
    EXPECT_TRUE(host::StopDiskLog().empty()) << "closing the old handles wrote to the disk";
    ASSERT_EQ(host::EjectDisk(), 0u);
    EXPECT_EQ(Volume.Check(Disk).Files.count("\\doomed.bin"), 1u) << "the file marked for deletion is still on the disk";
    host::InsertFATXDisk(&Disk, 1, PARTITION_START, SMALL_VOLUME);
    ExpectFileHolds(E + "\\doomed.bin", data); // and the next open mounts the volume again, as the disk holds it
}

TEST_F(HddfsFatx, AWriteThroughTheVolumeHandleIsSeenAtOnce) {
    // A format writes new metadata through the volume handle. What the driver had read of those places before must not be served from its block cache
    // afterwards: here the root directory is emptied on the disk, and the file it listed is gone at the next open.
    MakeFile(E + "\\a.bin", MakePatternData(Cluster, 1));
    HANDLE file, volume;
    ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS); // the root directory's blocks are in the cache
    NtClose(file);
    ASSERT_EQ(CreateFile(E, FILE_OPEN, &volume), STATUS_SUCCESS);
    std::vector<UCHAR> empty(Cluster, filesystems::FATX_DIRENT_NEVER_USED2);
    uint64_t rootInVolume = Geometry.ClusterOffset(Geometry.RootCluster) - PARTITION_START * host::DISK_SECTOR_SIZE;
    ASSERT_EQ(WriteFile(volume, rootInVolume, empty), STATUS_SUCCESS);
    EXPECT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), NAME_NOT_FOUND);
    NtClose(volume);
}

TEST_F(HddfsFatx, Delete) {
    MakeFile(E + "\\a.bin", MakePatternData(3 * Cluster, 1));
    PowerCutReport report = CutPower({.Deletes = {"\\a.bin"}}, [&] {
        EXPECT_EQ(DeleteFile(E + "\\a.bin"), STATUS_SUCCESS);
    });
    EXPECT_EQ(report.WorstState(), VolumeState::LEAK_ONLY) << report.Describe();
    EXPECT_EQ(Volume.Check(Disk).Files.count("\\a.bin"), 0u);
}

TEST_F(HddfsFatx, AppendGrowsTheFile) {
    std::vector<UCHAR> data = MakePatternData(4 * Cluster, 1);
    MakeFile(E + "\\a.bin", std::vector<UCHAR>(data.begin(), data.begin() + 2 * Cluster));
    MakeFile(E + "\\next.bin", MakePatternData(Cluster, 2)); // takes the cluster after a.bin's: the file grows somewhere else
    PowerCutReport report = CutPower({.Changes = {"\\a.bin"}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(WriteFile(file, 2 * Cluster, std::vector<UCHAR>(data.begin() + 2 * Cluster, data.end())), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), VolumeState::LEAK_ONLY) << report.Describe();
    ExpectFileHolds(E + "\\a.bin", data);
}

TEST_F(HddfsFatx, CreateAFolder) {
    PowerCutReport report = CutPower({}, [&] {
        MakeFolder(E + "\\folder");
    });
    EXPECT_EQ(report.WorstState(), VolumeState::LEAK_ONLY) << report.Describe();
    MakeFile(E + "\\folder\\a.bin", MakePatternData(Cluster, 1)); // the new folder takes a file
}

TEST_F(HddfsFatx, RenameInItsFolder) {
    std::vector<UCHAR> data = MakePatternData(3 * Cluster, 1);
    MakeFile(E + "\\a.bin", data);
    PowerCutReport report = CutPower({.Renames = {{"\\a.bin", "\\a_longer_name.bin"}}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(RenameFile(file, "a_longer_name.bin", false), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), VolumeState::CLEAN) << report.Describe(); // one write: the old name or the new one
    ExpectFileHolds(E + "\\a_longer_name.bin", data);
}

TEST_F(HddfsFatx, RenameOntoAnExistingFileWithReplace) {
    std::vector<UCHAR> data = MakePatternData(3 * Cluster, 1);
    MakeFile(E + "\\a.bin", data);
    MakeFile(E + "\\b.bin", MakePatternData(2 * Cluster, 2));
    PowerCutReport report = CutPower({.Deletes = {"\\b.bin"}, .Renames = {{"\\a.bin", "\\b.bin"}}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(RenameFile(file, "b.bin", true), STATUS_SUCCESS);
        NtClose(file);
    });
    // The replaced file's directory entry goes first, then its chain, then the rename: a leak in between, and for two writes neither file is named b.bin.
    EXPECT_EQ(report.WorstState(), VolumeState::LEAK_ONLY) << report.Describe();
    ExpectFileHolds(E + "\\b.bin", data);
}

TEST_F(HddfsFatx, AFilesLifeWithThirtyTwoBitFatEntries) {
    EXPECT_EQ(host::EjectDisk(), 0u);
    Format(LARGE_VOLUME);
    ASSERT_EQ(Geometry.FatEntryBytes, 4u);
    std::vector<UCHAR> data = MakePatternData(3 * Cluster, 1);
    PowerCutReport report = CutPower({}, [&] {
        MakeFile(E + "\\a.bin", std::vector<UCHAR>(data.begin(), data.begin() + Cluster));
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(WriteFile(file, Cluster, std::vector<UCHAR>(data.begin() + Cluster, data.end())), STATUS_SUCCESS);
        NtClose(file);
        ExpectFileHolds(E + "\\a.bin", data);
        EXPECT_EQ(DeleteFile(E + "\\a.bin"), STATUS_SUCCESS);
    });
    EXPECT_EQ(report.WorstState(), VolumeState::LEAK_ONLY) << report.Describe();
}

// --- Operations that a power cut turns into damage today

TEST_F(HddfsFatx, OverwriteIfAnExistingFile) {
    std::vector<UCHAR> data = MakePatternData(Cluster, 3);
    MakeFile(E + "\\a.bin", MakePatternData(5 * Cluster, 1));
    PowerCutReport report = CutPower({.Changes = {"\\a.bin"}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OVERWRITE_IF, &file), STATUS_SUCCESS);
        EXPECT_EQ(WriteFile(file, 0, data), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), TODAY_OVERWRITE) << report.Describe();
    ExpectFileHolds(E + "\\a.bin", data);
}

TEST_F(HddfsFatx, SupersedeAnExistingFile) {
    std::vector<UCHAR> data = MakePatternData(Cluster, 3);
    MakeFile(E + "\\a.bin", MakePatternData(5 * Cluster, 1));
    PowerCutReport report = CutPower({.Changes = {"\\a.bin"}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_SUPERSEDE, &file), STATUS_SUCCESS);
        EXPECT_EQ(WriteFile(file, 0, data), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), TODAY_OVERWRITE) << report.Describe();
    ExpectFileHolds(E + "\\a.bin", data);
}

TEST_F(HddfsFatx, TruncateToNothing) {
    MakeFile(E + "\\a.bin", MakePatternData(5 * Cluster, 1));
    PowerCutReport report = CutPower({.Changes = {"\\a.bin"}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(SetEndOfFile(file, 0), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), TODAY_TRUNCATE) << report.Describe();
    ExpectFileHolds(E + "\\a.bin", {});
}

TEST_F(HddfsFatx, TruncateToASmallerSize) {
    std::vector<UCHAR> data = MakePatternData(5 * Cluster, 1);
    MakeFile(E + "\\a.bin", data);
    PowerCutReport report = CutPower({.Changes = {"\\a.bin"}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(SetEndOfFile(file, 2 * Cluster), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), TODAY_TRUNCATE) << report.Describe();
    ExpectFileHolds(E + "\\a.bin", std::vector<UCHAR>(data.begin(), data.begin() + 2 * Cluster));
}

TEST_F(HddfsFatx, AFolderGrowsIntoAClusterThatHeldData) {
    ULONG entriesPerCluster = Cluster / sizeof(filesystems::FATX_DIRENT);
    MakeFolder(E + "\\folder");
    // A deleted file's data stays in the clusters the folder will grow into. Its first byte, read as a directory entry's name length, is a live entry's.
    MakeFile(E + "\\old.bin", MakePatternData(2 * Cluster, 33));
    EXPECT_EQ(DeleteFile(E + "\\old.bin"), STATUS_SUCCESS);
    for (ULONG i = 0; i + 1 < entriesPerCluster; i++)
        MakeFile(E + "\\folder\\file" + std::to_string(i), {});
    // The entry that fills the folder's cluster: the folder gets a second one for its end marker.
    PowerCutReport report = CutPower({}, [&] {
        MakeFile(E + "\\folder\\last", {});
    });
    EXPECT_EQ(report.WorstState(), TODAY_FOLDER_GROWTH) << report.Describe();
    EXPECT_EQ(Volume.Check(Disk).Files["\\folder"].Clusters.size(), 2u);
}

TEST_F(HddfsFatx, MoveToAnotherFolder) {
    std::vector<UCHAR> data = MakePatternData(3 * Cluster, 1);
    MakeFile(E + "\\a.bin", data);
    MakeFolder(E + "\\folder");
    PowerCutReport report = CutPower({.Renames = {{"\\a.bin", "\\folder\\a.bin"}}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(RenameFile(file, E + "\\folder\\a.bin", false), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), TODAY_MOVE) << report.Describe();
    ExpectFileHolds(E + "\\folder\\a.bin", data);
}

// --- The volume check itself: each kind of finding, made by changing a clean volume's bytes with the disk out of the drive

TEST_F(HddfsFatx, TheCheckFindsALeakAFreeClusterAndAShortChain) {
    MakeFile(E + "\\a.bin", MakePatternData(3 * Cluster, 1));
    EXPECT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck clean = Volume.Check(Disk);
    EXPECT_EQ(host::JudgeVolume(clean, clean, {}).State, VolumeState::CLEAN);
    std::vector<uint32_t> chain = clean.Files["\\a.bin"].Clusters;
    ASSERT_EQ(chain.size(), 3u);
    // A chain of one cluster that no entry names.
    SetFatEntry(chain[2] + 5, filesystems::HDDFS_CLUSTER_LAST);
    host::Verdict verdict = host::JudgeVolume(clean, Volume.Check(Disk), {});
    ASSERT_EQ(verdict.Findings.size(), 1u);
    EXPECT_EQ(verdict.Findings[0], "leak only: cluster " + std::to_string(chain[2] + 5) + " is marked used and belongs to nothing (1)");
    SetFatEntry(chain[2] + 5, filesystems::HDDFS_CLUSTER_FREE);
    // The file's last cluster free in the FAT.
    SetFatEntry(chain[2], filesystems::HDDFS_CLUSTER_FREE);
    verdict = host::JudgeVolume(clean, Volume.Check(Disk), {.Changes = {"\\a.bin"}});
    ASSERT_EQ(verdict.Findings.size(), 2u);
    EXPECT_EQ(verdict.Findings[0], "damage: the chain of \\a.bin reaches cluster " + std::to_string(chain[2]) + ", which the FAT has free");
    EXPECT_EQ(verdict.Findings[1], "damage: the entry of \\a.bin needs 3 clusters for its size, and its chain holds 2");
    // The chain ended after its first cluster: the other two are a chain nothing names.
    SetFatEntry(chain[2], filesystems::HDDFS_CLUSTER_LAST);
    SetFatEntry(chain[0], filesystems::HDDFS_CLUSTER_LAST);
    verdict = host::JudgeVolume(clean, Volume.Check(Disk), {.Changes = {"\\a.bin"}});
    ASSERT_EQ(verdict.Findings.size(), 2u);
    EXPECT_EQ(verdict.Findings[0], "damage: the entry of \\a.bin needs 3 clusters for its size, and its chain holds 1");
    EXPECT_EQ(verdict.Findings[1].compare(0, 19, "leak only: clusters"), 0) << verdict.Findings[1];
}

TEST_F(HddfsFatx, TheCheckTellsAFileUnderTwoNamesFromTwoFilesInOneCluster) {
    MakeFile(E + "\\a.bin", MakePatternData(2 * Cluster, 1));
    MakeFile(E + "\\b.bin", MakePatternData(2 * Cluster, 2));
    EXPECT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck clean = Volume.Check(Disk);
    // b.bin's directory entry given a.bin's first cluster: two files in a.bin's chain, b.bin's own chain leaked, and b.bin's data not its own.
    Disk.Write(clean.Files["\\b.bin"].EntryOffset + offsetof(filesystems::FATX_DIRENT, FirstCluster), &clean.Files["\\a.bin"].FirstCluster, sizeof(ULONG));
    host::VolumeCheck shared = Volume.Check(Disk);
    EXPECT_EQ(host::JudgeVolume(clean, shared, {}).State, VolumeState::DAMAGE);
    ASSERT_EQ(shared.Shared.size(), 1u);
    EXPECT_TRUE(shared.Shared[0].SameFile) << "the same first cluster and size";
    // As a rename of a.bin to b.bin that writes the new entry first would leave it: one file under both names.
    host::Verdict verdict = host::JudgeVolume(clean, shared, {.Deletes = {"\\b.bin"}, .Renames = {{"\\a.bin", "\\b.bin"}}});
    EXPECT_EQ(verdict.State, VolumeState::TWO_NAMES);
}
