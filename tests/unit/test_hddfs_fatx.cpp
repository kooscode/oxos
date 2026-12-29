// The hard disk's file system driver on a FATX volume (kernel/src/filesystems/hddfs/, spec/stock/04 §6, spec/stock/04b), over the fake disk: each
// operation's writes are cut off after every one of them and the volume a power cut there leaves is checked (hddfs_test.h); then the volume check itself.
#include "hddfs_test.h"

#include <filesystems/filesystems.h>
#include <filesystems/hddfs/hddfs.h>
#define OXOS_SDK_IN_KERNEL // oxos_sdk.h without oxos_kernel.h: the kernel has its own types
#include <oxos_sdk.h>

#include "../../kernel/modules/modules.h"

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
// A rename onto an existing file with replace writes the file's entry over the replaced one's, then deletes its old entry, then frees the replaced file's
// chain: a cut leaves the file under both names at worst, and the name it takes always names a file. (Until 2026-12-12 the replaced file went first: for
// two writes no file had that name.)
constexpr VolumeState TODAY_REPLACE = VolumeState::TWO_NAMES;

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

// --- What a title reads of a file and of the volume, as the stock kernel answered the conformance title (io.attributes, io.directory.record,
// io.set_information.sizes, io.times, io.volume.values)

namespace {

// NtSetInformationFile's FileBasicInformation: a time of 0 leaves that time as it is, attributes of 0 leave the attributes.
struct BASIC_INFORMATION {
    LARGE_INTEGER CreationTime, LastAccessTime, LastWriteTime, ChangeTime;
    ULONG FileAttributes;
};

constexpr NTSTATUS INVALID_PARAMETER = (NTSTATUS)0xC000000D;
// 2003-02-01 01:02:03, 2005-06-15 12:34:57.123 and 2004-03-04 05:06:08 as the kernel counts time (100 ns units), and a second in those units.
constexpr LONGLONG ODD_SECOND = 0x01C2C98D880E3780, BETWEEN_STEPS = 0x01C571A6A37BB330, EVEN_SECOND = 0x01C401A66726A000, SECOND = 10000000;

// The times, sizes and attributes of the file or folder at Path.
FILE_NETWORK_OPEN_INFORMATION Query(const std::string &path) {
    OBJECT_STRING name = {(USHORT)path.size(), (USHORT)path.size(), (PCHAR)path.data()};
    OBJECT_ATTRIBUTES attributes = {nullptr, &name, OBJ_CASE_INSENSITIVE};
    FILE_NETWORK_OPEN_INFORMATION information = {};
    EXPECT_EQ(NtQueryFullAttributesFile(&attributes, &information), STATUS_SUCCESS) << path;
    return information;
}

// Through a handle with the right to write attributes only: a read-only file gives no other.
NTSTATUS SetBasic(const std::string &path, const BASIC_INFORMATION &basic) {
    constexpr ACCESS_MASK WRITE_ATTRIBUTES = 0x0100;
    OBJECT_STRING name = {(USHORT)path.size(), (USHORT)path.size(), (PCHAR)path.data()};
    OBJECT_ATTRIBUTES attributes = {nullptr, &name, OBJ_CASE_INSENSITIVE};
    HANDLE file = nullptr;
    IO_STATUS_BLOCK iosb;
    EXPECT_EQ(NtOpenFile(&file, WRITE_ATTRIBUTES | SYNCHRONIZE, &attributes, &iosb, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_SYNCHRONOUS_IO_NONALERT),
              STATUS_SUCCESS)
        << path;
    NTSTATUS status = NtSetInformationFile(file, &iosb, (PVOID)&basic, sizeof(basic), FileBasicInformation);
    NtClose(file);
    return status;
}

NTSTATUS SetWriteTime(const std::string &path, LONGLONG time) {
    BASIC_INFORMATION basic = {};
    basic.LastWriteTime.QuadPart = time;
    return SetBasic(path, basic);
}

} // namespace

// An allocation over more FAT blocks (19) than the driver keeps mapped at once (12), after a title asked for a cache of one page.
TEST_F(HddfsFatx, SmallestCache) {
    ASSERT_EQ(host::EjectDisk(), 0u);
    Format(LARGE_VOLUME);
    ULONG before = FscGetCacheSize();
    ASSERT_EQ(FscSetCacheSize(1), STATUS_SUCCESS);
    HANDLE file;
    ASSERT_EQ(CreateFile(E + "\\large.bin", FILE_CREATE, &file), STATUS_SUCCESS);
    EXPECT_EQ(SetEndOfFile(file, 300u << 20), STATUS_SUCCESS);
    NtClose(file);
    EXPECT_EQ(FscSetCacheSize(before), STATUS_SUCCESS);
}

// A write leaves the attributes as they are.
TEST_F(HddfsFatx, WriteKeepsAttributes) {
    // The stock kernel never sets the archive attribute on FATX: a file made with none and written to reports FILE_ATTRIBUTE_NORMAL, and so does one
    // that an overwriting open emptied. (Until 2026-12-11 every write and every overwrite added the archive bit, in the answer and on the disk. On
    // exFAT they still do, as a PC does: test_hddfs_exfat.cpp.)
    MakeFile(E + "\\a.bin", MakePatternData(5, 1));
    EXPECT_EQ(Query(E + "\\a.bin").FileAttributes, (ULONG)FILE_ATTRIBUTE_NORMAL);
    HANDLE file;
    ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OVERWRITE_IF, &file), STATUS_SUCCESS);
    EXPECT_EQ(WriteFile(file, 0, MakePatternData(7, 2)), STATUS_SUCCESS);
    NtClose(file);
    EXPECT_EQ(Query(E + "\\a.bin").FileAttributes, (ULONG)FILE_ATTRIBUTE_NORMAL);
    EXPECT_EQ(Disk.Bytes(Volume.Check(Disk).Files["\\a.bin"].EntryOffset, 2)[1], 0) << "the attribute byte of its directory entry";
}

// The directory attribute is left out for a file.
TEST_F(HddfsFatx, DirectoryAttributeDropped) {
    // The stock kernel refuses the call (STATUS_INVALID_PARAMETER). OXOS refuses nothing that it can serve: the other attributes are set, and the file
    // stays a file.
    MakeFile(E + "\\a.bin", MakePatternData(5, 1));
    BASIC_INFORMATION basic = {};
    basic.FileAttributes = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_DIRECTORY;
    EXPECT_EQ(SetBasic(E + "\\a.bin", basic), STATUS_SUCCESS);
    EXPECT_EQ(Query(E + "\\a.bin").FileAttributes, (ULONG)FILE_ATTRIBUTE_READONLY);
}

// A file's allocation size is its length.
TEST_F(HddfsFatx, AllocationSize) {
    // The stock kernel reports a file's length as its allocation size, not the clusters it takes, in the file's own record and in a folder's listing; and
    // a listing's entries carry no index.
    MakeFolder(E + "\\folder");
    MakeFolder(E + "\\folder\\inner");
    MakeFile(E + "\\folder\\a.bin", MakePatternData(10, 1));
    FILE_NETWORK_OPEN_INFORMATION information = Query(E + "\\folder\\a.bin");
    EXPECT_EQ(information.EndOfFile.QuadPart, 10);
    EXPECT_EQ(information.AllocationSize.QuadPart, 10);
    HANDLE folder;
    ASSERT_EQ(CreateFile(E + "\\folder", FILE_OPEN, &folder, FILE_DIRECTORY_FILE), STATUS_SUCCESS);
    int files = 0, folders = 0;
    for (;;) {
        alignas(8) UCHAR record[0x40 + 64] = {};
        IO_STATUS_BLOCK iosb;
        if (NtQueryDirectoryFile(folder, nullptr, nullptr, nullptr, &iosb, record, sizeof(record), FileDirectoryInformation, nullptr, FALSE) != STATUS_SUCCESS)
            break;
        EXPECT_EQ(*(PULONG)(record + 4), 0u) << "FileIndex";
        if (*(PULONG)(record + 0x38) & FILE_ATTRIBUTE_DIRECTORY) {
            folders++;
            EXPECT_EQ(*(ULONGLONG *)(record + 0x30), 0u) << "a folder's allocation size";
        } else {
            files++;
            EXPECT_EQ(*(ULONGLONG *)(record + 0x28), 10u) << "the file's length";
            EXPECT_EQ(*(ULONGLONG *)(record + 0x30), 10u) << "the file's allocation size";
        }
    }
    NtClose(folder);
    EXPECT_EQ(files, 1);
    EXPECT_EQ(folders, 1);
}

// An allocation size below the length cuts the file to that size.
TEST_F(HddfsFatx, AllocationSizeCuts) {
    // FileAllocationInformation with less than the file's length cuts the file to the size given; one above the length changes no length. (The stock
    // kernel leaves the whole clusters that the size needs: 0x1000 on a file of 0x5000 bytes in 16 KB clusters leaves 0x4000. OXOS keeps its own rule:
    // nothing reads the difference.)
    std::vector<UCHAR> data = MakePatternData(0x5000, 1);
    MakeFile(E + "\\a.bin", data);
    auto setAllocation = [&](LONGLONG size) {
        HANDLE file;
        EXPECT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        IO_STATUS_BLOCK iosb;
        LARGE_INTEGER allocation;
        allocation.QuadPart = size;
        NTSTATUS status = NtSetInformationFile(file, &iosb, &allocation, sizeof(allocation), FileAllocationInformation);
        NtClose(file);
        return status;
    };
    EXPECT_EQ(setAllocation(0x8000), STATUS_SUCCESS);
    EXPECT_EQ(Query(E + "\\a.bin").EndOfFile.QuadPart, 0x5000);
    EXPECT_EQ(setAllocation(0x1000), STATUS_SUCCESS);
    EXPECT_EQ(Query(E + "\\a.bin").EndOfFile.QuadPart, 0x1000);
    ExpectFileHolds(E + "\\a.bin", std::vector<UCHAR>(data.begin(), data.begin() + 0x1000));
    EXPECT_EQ(Volume.Check(Disk).Leaks, std::vector<std::string>{});
}

// A time is stored as the next two-second step.
TEST_F(HddfsFatx, TimeRoundsUp) {
    // A directory entry's times go in steps of two seconds. The stock kernel stores a time between two steps as the later one, so a file's time is never
    // before the moment it names; OXOS stored the earlier one.
    MakeFile(E + "\\a.bin", MakePatternData(5, 1));
    BASIC_INFORMATION basic = {};
    basic.CreationTime.QuadPart = ODD_SECOND;
    basic.LastWriteTime.QuadPart = BETWEEN_STEPS;
    basic.LastAccessTime.QuadPart = EVEN_SECOND;
    EXPECT_EQ(SetBasic(E + "\\a.bin", basic), STATUS_SUCCESS);
    FILE_NETWORK_OPEN_INFORMATION information = Query(E + "\\a.bin");
    EXPECT_EQ(information.CreationTime.QuadPart - ODD_SECOND, SECOND);
    EXPECT_EQ(information.LastWriteTime.QuadPart - BETWEEN_STEPS, 8770000) << "12:34:57.123 becomes 12:34:58";
    EXPECT_EQ(information.LastAccessTime.QuadPart - EVEN_SECOND, 0);
    EXPECT_EQ(information.ChangeTime.QuadPart, information.LastWriteTime.QuadPart);
}

// A time of minus one leaves the stored time.
TEST_F(HddfsFatx, TimeMinusOne) {
    MakeFile(E + "\\a.bin", MakePatternData(5, 1));
    ASSERT_EQ(SetWriteTime(E + "\\a.bin", EVEN_SECOND), STATUS_SUCCESS);
    EXPECT_EQ(SetWriteTime(E + "\\a.bin", -1), STATUS_SUCCESS);
    EXPECT_EQ(Query(E + "\\a.bin").LastWriteTime.QuadPart, EVEN_SECOND);
}

// A time the entry cannot hold is stored as the nearest one it can.
TEST_F(HddfsFatx, TimeOutOfRange) {
    // A directory entry holds the years 2000 to 2127. The stock kernel refuses a time outside them (STATUS_INVALID_PARAMETER); OXOS refuses nothing that
    // it can serve and stores the first or the last time an entry holds. 1999-12-31 23:59:58 and 2200-01-01 00:00:00, and the times 1 and -2 (the year 1601).
    constexpr LONGLONG BEFORE_2000 = 0x01BF53EB243C1300, YEAR_2200 = 0x029F8E129EF10000;
    TIME_FIELDS first = {2000, 1, 1, 0, 0, 0, 0, 0}, last = {2127, 12, 31, 23, 59, 58, 0, 0};
    LARGE_INTEGER firstTime, lastTime;
    ASSERT_TRUE(RtlTimeFieldsToTime(&first, &firstTime));
    ASSERT_TRUE(RtlTimeFieldsToTime(&last, &lastTime));
    MakeFile(E + "\\a.bin", MakePatternData(5, 1));
    for (LONGLONG time : {BEFORE_2000, (LONGLONG)1, (LONGLONG)-2}) {
        EXPECT_EQ(SetWriteTime(E + "\\a.bin", time), STATUS_SUCCESS) << time;
        EXPECT_EQ(Query(E + "\\a.bin").LastWriteTime.QuadPart, firstTime.QuadPart) << time;
    }
    EXPECT_EQ(SetWriteTime(E + "\\a.bin", YEAR_2200), STATUS_SUCCESS);
    EXPECT_EQ(Query(E + "\\a.bin").LastWriteTime.QuadPart, lastTime.QuadPart);
}

// A file whose delete is pending can still be opened.
TEST_F(HddfsFatx, OpenDeletePending) {
    // A file deleted while a handle has it open goes when that handle is closed. Until then the stock kernel opens it for anybody who asks (the
    // conformance title's io.delete_file); OXOS answered STATUS_DELETE_PENDING, as a PC does, and so refused an open that the stock kernel serves.
    std::vector<UCHAR> data = MakePatternData(100, 1);
    MakeFile(E + "\\a.bin", data);
    auto open = [&](HANDLE *file) {
        std::string path = E + "\\a.bin";
        OBJECT_STRING name = {(USHORT)path.size(), (USHORT)path.size(), (PCHAR)path.data()};
        OBJECT_ATTRIBUTES attributes = {nullptr, &name, OBJ_CASE_INSENSITIVE};
        IO_STATUS_BLOCK iosb;
        return NtOpenFile(file, GENERIC_READ | SYNCHRONIZE, &attributes, &iosb, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
    };
    HANDLE holder = nullptr, second = nullptr, third = nullptr;
    ASSERT_EQ(open(&holder), STATUS_SUCCESS);
    ASSERT_EQ(DeleteFile(E + "\\a.bin"), STATUS_SUCCESS);
    ASSERT_EQ(open(&second), STATUS_SUCCESS) << "while its delete is pending";
    std::vector<UCHAR> read;
    EXPECT_EQ(ReadFile(second, 0, 100, &read), STATUS_SUCCESS);
    EXPECT_TRUE(read == data);
    NtClose(holder);
    EXPECT_EQ(Volume.Check(Disk).Files.count("\\a.bin"), 1u) << "still there: the second handle has it open";
    NtClose(second);
    EXPECT_EQ(open(&third), (NTSTATUS)0xC0000034) << "STATUS_OBJECT_NAME_NOT_FOUND once the last handle is closed";
    host::VolumeCheck check = Volume.Check(Disk);
    EXPECT_EQ(check.Files.count("\\a.bin"), 0u);
    EXPECT_EQ(check.Leaks, std::vector<std::string>{});
}

// The volume reports no attribute flags.
TEST_F(HddfsFatx, VolumeAttributeFlags) {
    HANDLE volume;
    ASSERT_EQ(CreateFile(E + "\\", FILE_OPEN, &volume, FILE_DIRECTORY_FILE), STATUS_SUCCESS);
    ULONG attribute[8] = {0x55555555};
    IO_STATUS_BLOCK iosb;
    EXPECT_EQ(NtQueryVolumeInformationFile(volume, &iosb, attribute, sizeof(attribute), FileFsAttributeInformation), STATUS_SUCCESS);
    EXPECT_EQ(attribute[0], 0u) << "the file system's attribute flags";
    EXPECT_EQ(attribute[1], 42u) << "the longest name";
    EXPECT_EQ(attribute[3], 0x58544146u) << "FATX";
    NtClose(volume);
}

// --- Operations that a power cut may only turn into a leak

TEST_F(HddfsFatx, CreateWriteClose) {
    std::vector<UCHAR> data = MakePatternData(2 * Cluster + 1000, 1);
    PowerCutReport report = CutPower({}, [&] {
        MakeFile(E + "\\a.bin", data);
    });
    EXPECT_EQ(report.WorstState(), VolumeState::LEAK_ONLY) << report.Describe();
    ExpectFileHolds(E + "\\a.bin", data);
}

// Names may hold every byte from 0x7F up.
TEST_F(HddfsFatx, HighByteNames) {
    // The stock kernels accept the bytes from 0x7F up in a FATX name (4627 refuses 40 of them by accident; user, 2026-12-10: accept all).
    std::string name = E + "\\caf\xE9 \x7F\x80\xFF.txt";
    std::vector<UCHAR> data = MakePatternData(100, 3);
    MakeFile(name, data);
    ExpectFileHolds(name, data);
    EXPECT_EQ(DeleteFile(name), STATUS_SUCCESS);
}

// No request stays counted as in progress.
TEST_F(HddfsFatx, RequestCount) {
    // The power-off sequence waits for this count to reach 0 (spec/oxos_internal/58 §3): every way out of a request must give its count back.
    MakeFile(E + "\\a.bin", MakePatternData(2 * Cluster + 1000, 1));
    ExpectFileHolds(E + "\\a.bin", MakePatternData(2 * Cluster + 1000, 1));
    EXPECT_EQ(DeleteFile(E + "\\a.bin"), STATUS_SUCCESS);
    EXPECT_NE(DeleteFile(E + "\\not_there.bin"), STATUS_SUCCESS) << "a request that fails is counted out too";
    EXPECT_EQ(filesystems::HDDFSCallsInProgress, 0);
}

// NtFlushBuffersFile needs no write access (the stock kernel's answers to the conformance title's io.flush): on a handle opened for reading, a
// folder's and the volume's it succeeds, and the status block is written.
TEST_F(HddfsFatx, FlushAnyHandle) {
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
TEST_F(HddfsFatx, OverwriteOpenFile) {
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

// A handle that outlives a dismount serves nothing and writes nothing.
TEST_F(HddfsFatx, HandleAfterDismount) {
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

// A write through the volume handle is seen at once.
TEST_F(HddfsFatx, VolumeHandleWrite) {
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

// Append grows the file.
TEST_F(HddfsFatx, Append) {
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

// Create a folder.
TEST_F(HddfsFatx, CreateFolder) {
    PowerCutReport report = CutPower({}, [&] {
        MakeFolder(E + "\\folder");
    });
    EXPECT_EQ(report.WorstState(), VolumeState::LEAK_ONLY) << report.Describe();
    MakeFile(E + "\\folder\\a.bin", MakePatternData(Cluster, 1)); // the new folder takes a file
}

// Rename in its folder.
TEST_F(HddfsFatx, Rename) {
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

// Rename onto an existing file with replace.
TEST_F(HddfsFatx, RenameWithReplace) {
    std::vector<UCHAR> data = MakePatternData(3 * Cluster, 1);
    MakeFile(E + "\\a.bin", data);
    MakeFile(E + "\\b.bin", MakePatternData(2 * Cluster, 2));
    PowerCutReport report = CutPower({.Renames = {{"\\a.bin", "\\b.bin"}}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(RenameFile(file, "b.bin", true), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), TODAY_REPLACE) << report.Describe();
    ExpectFileHolds(E + "\\b.bin", data);
}

// Move onto an existing file in another folder, with replace.
TEST_F(HddfsFatx, MoveWithReplace) {
    std::vector<UCHAR> data = MakePatternData(3 * Cluster, 1);
    MakeFile(E + "\\a.bin", data);
    MakeFolder(E + "\\folder");
    MakeFile(E + "\\folder\\b.bin", MakePatternData(2 * Cluster, 2));
    PowerCutReport report = CutPower({.Renames = {{"\\a.bin", "\\folder\\b.bin"}}}, [&] {
        HANDLE file;
        ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
        EXPECT_EQ(RenameFile(file, E + "\\folder\\b.bin", true), STATUS_SUCCESS);
        NtClose(file);
    });
    EXPECT_EQ(report.WorstState(), TODAY_REPLACE) << report.Describe();
    ExpectFileHolds(E + "\\folder\\b.bin", data);
}

// A doubled separator is taken as one, also after a folder that is not open: a title saves its profile as "U:\<save>\\Profiles".
TEST_F(HddfsFatx, DoubledSeparator) {
    MakeFolder(E + "\\save");
    std::vector<UCHAR> data = MakePatternData(100, 1);
    HANDLE file;
    ASSERT_EQ(CreateFile(E + "\\save\\\\Profiles", FILE_OPEN_IF, &file), STATUS_SUCCESS);
    EXPECT_EQ(WriteFile(file, 0, data), STATUS_SUCCESS);
    NtClose(file);
    ExpectFileHolds(E + "\\save\\Profiles", data);
    ExpectFileHolds(E + "\\save\\\\\\Profiles", data); // three in a row too
}

// Doubled separators at the end of a name: a title opens its save folders as "U:\<save>\\". A file named so is still not a folder.
TEST_F(HddfsFatx, TrailingSeparators) {
    MakeFolder(E + "\\save");
    MakeFile(E + "\\a.bin", MakePatternData(100, 1));
    HANDLE file;
    for (const char *end : {"\\", "\\\\", "\\\\\\"}) {
        ASSERT_EQ(CreateFile(E + "\\save" + end, FILE_OPEN, &file, 0), STATUS_SUCCESS) << end;
        NtClose(file);
        EXPECT_EQ(CreateFile(E + "\\a.bin" + end, FILE_OPEN, &file, 0), (NTSTATUS)0xC0000103) << end; // STATUS_NOT_A_DIRECTORY
    }
}

// Rename to an empty name: refused, the file as it was.
TEST_F(HddfsFatx, RenameEmptyName) {
    std::vector<UCHAR> data = MakePatternData(Cluster, 1);
    MakeFile(E + "\\a.bin", data);
    HANDLE file;
    ASSERT_EQ(CreateFile(E + "\\a.bin", FILE_OPEN, &file), STATUS_SUCCESS);
    EXPECT_EQ(RenameFile(file, "", false), STATUS_INVALID_PARAMETER);
    NtClose(file);
    ExpectFileHolds(E + "\\a.bin", data);
}

// A file's life with 32-bit FAT entries.
TEST_F(HddfsFatx, WideFATEntries) {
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

// Overwrite-if on an existing file.
TEST_F(HddfsFatx, OverwriteIf) {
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

// Supersede an existing file.
TEST_F(HddfsFatx, Supersede) {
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

// Truncate to a smaller size.
TEST_F(HddfsFatx, Truncate) {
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

// A folder grows into a cluster that held data.
TEST_F(HddfsFatx, FolderIntoUsedCluster) {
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

// Move to another folder.
TEST_F(HddfsFatx, MoveToFolder) {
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

// --- The disk check (kernel/modules/disk_check.cpp, spec/oxos_internal/61): what a power cut leaves is found and mended, anything else is left alone

// The disk put back in the drive as it is in the image, and the volume checked (and mended, with Repair).
#define CHECK_DISK(Repair, Report)                                                                                                                         \
    do {                                                                                                                                                   \
        host::InsertFATXDisk(&Disk, 1, PARTITION_START, Volume.Sectors);                                                                                   \
        Report = {sizeof(OXOS_DISK_CHECK_REPORT)};                                                                                                         \
        ASSERT_EQ(modules::CheckDisk(E.c_str(), Repair ? OXOS_DISK_CHECK_REPAIR : 0, &Report), STATUS_SUCCESS);                                           \
        EXPECT_EQ(host::EjectDisk(), 0u);                                                                                                                  \
    } while (0)

// The disk check finds nothing on a clean volume.
TEST_F(HddfsFatx, DiskCheckCleanVolume) {
    MakeFolder(E + "\\folder");
    MakeFile(E + "\\folder\\a.bin", MakePatternData(3 * Cluster + 5, 1));
    MakeFile(E + "\\empty.bin", {});
    EXPECT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck before = Volume.Check(Disk);
    OXOS_DISK_CHECK_REPORT report;
    CHECK_DISK(true, report);
    EXPECT_EQ(report.Entries, 3u);
    EXPECT_EQ(report.LostClusters + report.SecondNames + report.UnmarkedClusters + report.Damage + report.Repaired, 0u);
    EXPECT_EQ(report.WholeDisk + report.NotClosed, 0u) << "a FATX volume is checked alone, and has no flag";
    EXPECT_EQ(host::JudgeVolume(before, Volume.Check(Disk), {}).State, VolumeState::CLEAN);
}

// The disk check frees clusters nothing owns.
TEST_F(HddfsFatx, DiskCheckLostClusters) {
    MakeFile(E + "\\a.bin", MakePatternData(3 * Cluster, 1));
    EXPECT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck clean = Volume.Check(Disk);
    uint32_t last = clean.Files["\\a.bin"].Clusters[2];
    // A chain of two clusters that no entry names: what a cut between the FAT's write and the entry's leaves.
    SetFatEntry(last + 5, last + 6);
    SetFatEntry(last + 6, filesystems::HDDFS_CLUSTER_LAST);
    OXOS_DISK_CHECK_REPORT report;
    CHECK_DISK(false, report);
    EXPECT_EQ(report.LostClusters, 2u);
    EXPECT_EQ(report.Repaired, 0u);
    EXPECT_EQ(host::JudgeVolume(clean, Volume.Check(Disk), {}).State, VolumeState::LEAK_ONLY) << "a check without a repair changes nothing";
    CHECK_DISK(true, report);
    EXPECT_EQ(report.LostClusters, 2u);
    EXPECT_EQ(report.Damage, 0u);
    EXPECT_EQ(report.Repaired, 1u);
    EXPECT_EQ(host::JudgeVolume(clean, Volume.Check(Disk), {}).State, VolumeState::CLEAN);
    // The clusters can be used again, and the file is what it was.
    host::InsertFATXDisk(&Disk, 1, PARTITION_START, Volume.Sectors);
    ExpectFileHolds(E + "\\a.bin", MakePatternData(3 * Cluster, 1));
}

// The disk check removes the second name of a file.
TEST_F(HddfsFatx, DiskCheckSecondName) {
    MakeFolder(E + "\\folder");
    MakeFile(E + "\\folder\\a.bin", MakePatternData(2 * Cluster, 1));
    MakeFile(E + "\\b.bin", MakePatternData(2 * Cluster, 2));
    EXPECT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck clean = Volume.Check(Disk);
    // b.bin's entry made a.bin's, as a move of a.bin to \b.bin that was cut after the new entry's write leaves it; b.bin's own clusters are lost.
    const host::CheckedFile a = clean.Files["\\folder\\a.bin"], b = clean.Files["\\b.bin"];
    Disk.Write(b.EntryOffset + offsetof(filesystems::FATX_DIRENT, FirstCluster), &a.FirstCluster, sizeof(ULONG));
    OXOS_DISK_CHECK_REPORT report;
    CHECK_DISK(true, report);
    EXPECT_EQ(report.SecondNames, 1u);
    EXPECT_EQ(report.LostClusters, 2u) << "b.bin's own two clusters";
    EXPECT_EQ(report.Damage, 0u);
    EXPECT_EQ(report.Repaired, 1u);
    host::VolumeCheck mended = Volume.Check(Disk);
    EXPECT_EQ(host::JudgeVolume(clean, mended, {.Deletes = {"\\b.bin"}}).State, VolumeState::CLEAN);
    EXPECT_EQ(mended.Files.count("\\b.bin") + mended.Files.count("\\folder\\a.bin"), 1u) << "one of the two names is left";
    host::InsertFATXDisk(&Disk, 1, PARTITION_START, Volume.Sectors);
    ExpectFileHolds(E + (mended.Files.count("\\b.bin") ? "\\b.bin" : "\\folder\\a.bin"), MakePatternData(2 * Cluster, 1));
}

// The disk check leaves damage it cannot mend alone.
TEST_F(HddfsFatx, DiskCheckDamage) {
    MakeFile(E + "\\a.bin", MakePatternData(3 * Cluster, 1));
    MakeFile(E + "\\b.bin", MakePatternData(Cluster, 2));
    EXPECT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck clean = Volume.Check(Disk);
    // b.bin starts in a.bin's first cluster with another length: two files in one cluster. And a chain nothing owns.
    Disk.Write(clean.Files["\\b.bin"].EntryOffset + offsetof(filesystems::FATX_DIRENT, FirstCluster), &clean.Files["\\a.bin"].FirstCluster, sizeof(ULONG));
    uint32_t stray = clean.Files["\\a.bin"].Clusters[2] + 9;
    SetFatEntry(stray, filesystems::HDDFS_CLUSTER_LAST);
    host::VolumeCheck damaged = Volume.Check(Disk);
    OXOS_DISK_CHECK_REPORT report;
    CHECK_DISK(true, report);
    EXPECT_GE(report.Damage, 1u);
    EXPECT_EQ(report.SecondNames, 0u);
    EXPECT_EQ(report.Repaired, 0u);
    host::VolumeCheck after = Volume.Check(Disk);
    EXPECT_EQ(after.Files.size(), damaged.Files.size());
    EXPECT_EQ(after.Leaks, damaged.Leaks) << "nothing was freed";
    // A chain that reaches a cluster the FAT has free is damage too.
    Disk.Write(clean.Files["\\b.bin"].EntryOffset + offsetof(filesystems::FATX_DIRENT, FirstCluster), &clean.Files["\\b.bin"].FirstCluster, sizeof(ULONG));
    SetFatEntry(clean.Files["\\a.bin"].Clusters[1], filesystems::HDDFS_CLUSTER_FREE);
    CHECK_DISK(true, report);
    EXPECT_GE(report.Damage, 1u);
    EXPECT_EQ(report.Repaired, 0u);
}

// The disk put back in the drive as it is in the image, and the files of Report's TruncateMask cut at their break (the report as the last check left it).
#define TRUNCATE_DISK(Report)                                                                                                                              \
    do {                                                                                                                                                   \
        host::InsertFATXDisk(&Disk, 1, PARTITION_START, Volume.Sectors);                                                                                   \
        ASSERT_EQ(modules::CheckDisk(E.c_str(), OXOS_DISK_CHECK_REPAIR | OXOS_DISK_CHECK_TRUNCATE, &Report), STATUS_SUCCESS);                              \
        EXPECT_EQ(host::EjectDisk(), 0u);                                                                                                                  \
    } while (0)

// A file whose chain is broken is named, left as it is unless asked, and cut at the break on request: what is before the break stays the file's.
TEST_F(HddfsFatx, DiskCheckTruncate) {
    MakeFolder(E + "\\folder");
    std::vector<UCHAR> data = MakePatternData(4 * Cluster, 1);
    MakeFile(E + "\\folder\\a.bin", data);
    MakeFile(E + "\\b.bin", MakePatternData(3 * Cluster, 2));
    EXPECT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck clean = Volume.Check(Disk);
    std::vector<uint32_t> a = clean.Files["\\folder\\a.bin"].Clusters, b = clean.Files["\\b.bin"].Clusters;
    ASSERT_EQ(a.size(), 4u);
    ASSERT_EQ(b.size(), 3u);
    // a.bin's third cluster is free in the FAT: its chain breaks after two, and its fourth stays marked with no owner. b.bin's chain ends after one
    // cluster, where its length needs three.
    SetFatEntry(a[2], filesystems::HDDFS_CLUSTER_FREE);
    SetFatEntry(b[0], filesystems::HDDFS_CLUSTER_LAST);
    OXOS_DISK_CHECK_REPORT report;
    CHECK_DISK(true, report);
    EXPECT_EQ(report.Damage, 2u);
    ASSERT_EQ(report.BrokenFiles, 2u);
    EXPECT_STREQ(report.Files[0], "\\folder\\a.bin");
    EXPECT_STREQ(report.Files[1], "\\b.bin");
    EXPECT_EQ(report.Truncated, 0u);
    EXPECT_EQ(report.Repaired, 0u) << "nothing is cut unasked, and nothing is freed beside damage";
    // Only a.bin is cut: b.bin stays as it is and is named again, and with damage left nothing is freed yet.
    report.TruncateMask = 1;
    TRUNCATE_DISK(report);
    EXPECT_EQ(report.Truncated, 1u);
    EXPECT_EQ(report.Damage, 1u);
    ASSERT_EQ(report.BrokenFiles, 1u);
    EXPECT_STREQ(report.Files[0], "\\b.bin");
    host::VolumeCheck half = Volume.Check(Disk);
    EXPECT_EQ(half.Files["\\folder\\a.bin"].Clusters, (std::vector<uint32_t>{a[0], a[1]}));
    EXPECT_EQ(half.Files["\\folder\\a.bin"].Size, 2ull * Cluster);
    EXPECT_FALSE(half.Leaks.empty()) << "the clusters past a.bin's break wait for a volume without damage";
    // Then b.bin: the volume is whole, and the clusters past both breaks are free.
    report.TruncateMask = 1;
    TRUNCATE_DISK(report);
    EXPECT_EQ(report.Truncated, 1u);
    EXPECT_EQ(report.Damage, 0u);
    EXPECT_EQ(report.BrokenFiles, 0u);
    EXPECT_EQ(report.Repaired, 1u);
    host::VolumeCheck after = Volume.Check(Disk);
    EXPECT_TRUE(after.Damage.empty());
    EXPECT_TRUE(after.Leaks.empty());
    EXPECT_TRUE(after.Shared.empty());
    EXPECT_EQ(after.Files["\\b.bin"].Size, 1ull * Cluster);
    host::InsertFATXDisk(&Disk, 1, PARTITION_START, Volume.Sectors);
    ExpectFileHolds(E + "\\folder\\a.bin", std::vector<UCHAR>(data.begin(), data.begin() + 2 * Cluster));
    EXPECT_EQ(host::EjectDisk(), 0u);
}

// A file that starts in another file's cluster is cut to an empty file; a mask that names no file with a break cuts nothing.
TEST_F(HddfsFatx, DiskCheckTruncateShared) {
    MakeFile(E + "\\a.bin", MakePatternData(3 * Cluster, 1));
    MakeFile(E + "\\b.bin", MakePatternData(Cluster, 2));
    EXPECT_EQ(host::EjectDisk(), 0u);
    host::VolumeCheck clean = Volume.Check(Disk);
    Disk.Write(clean.Files["\\b.bin"].EntryOffset + offsetof(filesystems::FATX_DIRENT, FirstCluster), &clean.Files["\\a.bin"].FirstCluster, sizeof(ULONG));
    OXOS_DISK_CHECK_REPORT report;
    CHECK_DISK(true, report);
    EXPECT_EQ(report.Damage, 1u);
    ASSERT_EQ(report.BrokenFiles, 1u);
    EXPECT_STREQ(report.Files[0], "\\b.bin");
    // A key that is not the file's: nothing is cut.
    OXOS_DISK_CHECK_REPORT other = report;
    other.TruncateMask = 1;
    other.FileKeys[0] ^= 0x100;
    TRUNCATE_DISK(other);
    EXPECT_EQ(other.Truncated, 0u);
    EXPECT_EQ(other.Damage, 1u);
    report.TruncateMask = 1;
    TRUNCATE_DISK(report);
    EXPECT_EQ(report.Truncated, 1u);
    EXPECT_EQ(report.Damage, 0u);
    host::VolumeCheck after = Volume.Check(Disk);
    EXPECT_TRUE(after.Damage.empty());
    EXPECT_TRUE(after.Shared.empty());
    EXPECT_TRUE(after.Leaks.empty()) << "b.bin's own cluster, which nothing names any more, was freed";
    EXPECT_EQ(after.Files["\\b.bin"].Size, 0u);
    EXPECT_EQ(after.Files["\\a.bin"].Clusters, clean.Files["\\a.bin"].Clusters);
}

// The harness's own volume check finds a leak, a free cluster and a short chain.
TEST_F(HddfsFatx, VolumeCheckFindings) {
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

// The harness's own volume check tells a file under two names from two files in one cluster.
TEST_F(HddfsFatx, VolumeCheckTwoNames) {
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
    host::Verdict verdict = host::JudgeVolume(clean, shared, {.Renames = {{"\\a.bin", "\\b.bin"}}});
    EXPECT_EQ(verdict.State, VolumeState::TWO_NAMES);
}
