// Shared by the tests of the hard disk's file system driver (test_hddfs_exfat.cpp, test_hddfs_fatx.cpp; kernel/src/filesystems/hddfs/): files on the fake disk
// through the calls titles make, and the power-cut check, which records an operation's writes and judges the volume as each number of them would have left
// it (tests/unit/README.md).
#pragma once
#include "kernel_test.h"

#include "fake_disk.h"
#include "volume_check.h"

#include <functional>
#include <string>
#include <vector>

#include <io/io.h>

namespace hddfs_test {

// --- Files, by the path a title gives ("\Device\Harddisk0\Partition1\folder\name"). The calls return the kernel's status.

// Length bytes of test data: a different sequence for each Seed.
std::vector<UCHAR> MakePatternData(size_t Length, UCHAR Seed);
// NtCreateFile for reading, writing and deleting, synchronous: Disposition FILE_CREATE, FILE_OPEN, FILE_OVERWRITE_IF, FILE_SUPERSEDE, ...; Options
// FILE_NON_DIRECTORY_FILE or FILE_DIRECTORY_FILE.
NTSTATUS CreateFile(const std::string &Path, ULONG Disposition, HANDLE *File, ULONG Options = FILE_NON_DIRECTORY_FILE);
NTSTATUS WriteFile(HANDLE File, ULONGLONG Offset, const std::vector<UCHAR> &Data);
NTSTATUS ReadFile(HANDLE File, ULONGLONG Offset, ULONG Length, std::vector<UCHAR> *Data);
// FileEndOfFileInformation.
NTSTATUS SetEndOfFile(HANDLE File, ULONGLONG Size);
// FileRenameInformation: a plain Name renames in its folder, a full path moves.
NTSTATUS RenameFile(HANDLE File, const std::string &Name, bool Replace);
NTSTATUS DeleteFile(const std::string &Path);
// A new file holding Data, and a new folder: created, written and closed. A failure fails the test.
void MakeFile(const std::string &Path, const std::vector<UCHAR> &Data);
void MakeFolder(const std::string &Path);
// Expects the file at Path to hold exactly Data, read back through the driver.
void ExpectFileHolds(const std::string &Path, const std::vector<UCHAR> &Data);

// OXOS_TEST_LOG is set: the tests print what they found (the power-cut reports), as the harness prints the kernel's log.
bool IsTestLogOn();

// --- The power-cut check

// The volume under test: where it is on the fake disk's image and which format's check reads it.
struct TestVolume {
    host::DiskImage *Disk;
    uint64_t StartSector, Sectors;
    bool IsEXFAT;
    host::VolumeCheck Check(const host::DiskImage &Image) const;
};

// What CutPowerAtEveryWrite found.
struct PowerCutReport {
    std::vector<host::DiskWrite> Writes;   // the operation's writes, in order
    std::vector<std::string> Places;       // where each went: "FAT", "allocation bitmap", "cluster 12 (\E\a.bin)", ...
    std::vector<host::Verdict> Prefixes;   // Prefixes[n]: the volume with the first n writes on the disk; n = 0 to Writes.size()
    std::vector<std::string> FsckFindings; // exFAT with fsck.exfat installed: what it said of each prefix (empty: clean)
    bool FsckRan = false;                  // fsck.exfat checked each prefix

    host::VolumeState WorstState() const;
    // The number of prefixes in State.
    size_t CountPrefixes(host::VolumeState State) const;
    // "12 prefixes: worst damage (clean 3, leak only 8, damage 1)".
    std::string Summarize() const;
    // The summary, then each write with its place and the driver's lines that made it, and each prefix with its findings: for a failed expectation's message.
    std::string Describe() const;
};

// The driver's functions and source lines in each write's call chain, nearest first ("HDDFSWriteChanged volume.cpp:61 < HDDFSEndBatch volume.cpp:114 <
// ..."), from the test binary's debug information through the host's addr2line; the bare return addresses where there is none.
std::vector<std::string> NameCallers(const std::vector<host::DiskWrite> &Writes);

// Runs Operation with the fake disk's write log on, then, for every n from 0 to the number of writes it made, rebuilds the disk as it was before the operation
// plus the first n writes (the disk a power cut after n writes leaves), checks the volume and judges it against the volume before the operation
// (host::JudgeVolume with Effect). An exFAT volume is also given to the host's fsck.exfat -n when that is installed: it may find a problem only where the
// check does. With OXOS_TEST_LOG set the report's text is printed.
PowerCutReport CutPowerAtEveryWrite(const TestVolume &Volume, const host::OperationEffect &Effect, const std::function<void()> &Operation);

// Whether the host has fsck.exfat.
bool IsFsckInstalled();

// --- Writes that land where they should not

// Bytes of the disk, from its start.
struct ByteRange {
    uint64_t Offset, Length;
};

// The bytes Writes changed outside the Allowed ranges, as runs: each write is compared with the disk before it (Before, then the earlier writes), so bytes
// that a write only repeats do not count.
std::vector<ByteRange> FindChangesOutside(const host::DiskImage &Before, const std::vector<host::DiskWrite> &Writes, const std::vector<ByteRange> &Allowed);
// Where Changes are in the volume's layout as Before holds it: a line for each place with the number of bytes changed there ("4 bytes changed in cluster
// 13 (\E\victim.bin)").
std::string DescribeChanges(const TestVolume &Volume, const host::DiskImage &Before, const std::vector<ByteRange> &Changes);

} // namespace hddfs_test
