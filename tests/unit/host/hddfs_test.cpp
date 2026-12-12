// The file calls and the power-cut check of the hard disk file system tests (../hddfs_test.h).
#include "../hddfs_test.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <set>

#include <fcntl.h>
#include <unistd.h>

namespace hddfs_test {

// --- Files

std::vector<UCHAR> MakePatternData(size_t Length, UCHAR Seed) {
    std::vector<UCHAR> data(Length);
    for (size_t i = 0; i < Length; i++)
        data[i] = (UCHAR)(Seed + i * 7 + (i >> 9));
    return data;
}

NTSTATUS CreateFile(const std::string &Path, ULONG Disposition, HANDLE *File, ULONG Options) {
    OBJECT_STRING name = {(USHORT)Path.size(), (USHORT)Path.size(), (PCHAR)Path.data()};
    OBJECT_ATTRIBUTES attributes = {nullptr, &name, OBJ_CASE_INSENSITIVE};
    IO_STATUS_BLOCK iosb;
    return NtCreateFile(File, GENERIC_READ | GENERIC_WRITE | DELETE | SYNCHRONIZE, &attributes, &iosb, nullptr, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                        Disposition, Options | FILE_SYNCHRONOUS_IO_NONALERT);
}

NTSTATUS WriteFile(HANDLE File, ULONGLONG Offset, const std::vector<UCHAR> &Data) {
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER at;
    at.QuadPart = (LONGLONG)Offset;
    return NtWriteFile(File, nullptr, nullptr, nullptr, &iosb, (PVOID)Data.data(), (ULONG)Data.size(), &at);
}

NTSTATUS ReadFile(HANDLE File, ULONGLONG Offset, ULONG Length, std::vector<UCHAR> *Data) {
    IO_STATUS_BLOCK iosb = {};
    LARGE_INTEGER at;
    at.QuadPart = (LONGLONG)Offset;
    Data->resize(Length);
    NTSTATUS status = NtReadFile(File, nullptr, nullptr, nullptr, &iosb, Data->data(), Length, &at);
    Data->resize(NT_SUCCESS(status) ? iosb.Information : 0);
    return status;
}

NTSTATUS SetEndOfFile(HANDLE File, ULONGLONG Size) {
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER size;
    size.QuadPart = (LONGLONG)Size;
    return NtSetInformationFile(File, &iosb, &size, sizeof(size), FileEndOfFileInformation);
}

NTSTATUS RenameFile(HANDLE File, const std::string &Name, bool Replace) {
    FILE_RENAME_INFORMATION rename = {Replace, nullptr, {(USHORT)Name.size(), (USHORT)Name.size(), (PCHAR)Name.data()}};
    IO_STATUS_BLOCK iosb;
    return NtSetInformationFile(File, &iosb, &rename, sizeof(rename), FileRenameInformation);
}

NTSTATUS DeleteFile(const std::string &Path) {
    OBJECT_STRING name = {(USHORT)Path.size(), (USHORT)Path.size(), (PCHAR)Path.data()};
    OBJECT_ATTRIBUTES attributes = {nullptr, &name, OBJ_CASE_INSENSITIVE};
    return NtDeleteFile(&attributes);
}

void MakeFile(const std::string &Path, const std::vector<UCHAR> &Data) {
    HANDLE file;
    ASSERT_EQ(CreateFile(Path, FILE_CREATE, &file), STATUS_SUCCESS) << Path;
    if (!Data.empty())
        EXPECT_EQ(WriteFile(file, 0, Data), STATUS_SUCCESS) << Path;
    EXPECT_EQ(NtClose(file), STATUS_SUCCESS) << Path;
}

void MakeFolder(const std::string &Path) {
    HANDLE folder;
    ASSERT_EQ(CreateFile(Path, FILE_CREATE, &folder, FILE_DIRECTORY_FILE), STATUS_SUCCESS) << Path;
    EXPECT_EQ(NtClose(folder), STATUS_SUCCESS) << Path;
}

void ExpectFileHolds(const std::string &Path, const std::vector<UCHAR> &Data) {
    HANDLE file;
    ASSERT_EQ(CreateFile(Path, FILE_OPEN, &file), STATUS_SUCCESS) << Path;
    std::vector<UCHAR> held;
    NTSTATUS status = ReadFile(file, 0, (ULONG)Data.size() + 1, &held); // one byte more: a longer file shows
    EXPECT_EQ(status, Data.empty() ? STATUS_END_OF_FILE : STATUS_SUCCESS) << Path;
    EXPECT_TRUE(held == Data) << Path << " holds " << held.size() << " bytes that are not the " << Data.size() << " expected";
    NtClose(file);
}

bool IsTestLogOn() {
    const char *log = getenv("OXOS_TEST_LOG");
    return log && *log;
}

// --- The host's tools: fsck.exfat for a volume, addr2line for the lines behind a write

namespace {

bool IsInstalled(const char *tool) {
    std::string command = std::string("PATH=$PATH:/usr/sbin command -v ") + tool + " >/dev/null 2>&1";
    return system(command.c_str()) == 0;
}

// An exFAT volume as a file for fsck.exfat: written once from an image, then kept in step with the writes replayed on the image.
class FsckVolume {
  public:
    FsckVolume(const host::DiskImage &image, uint64_t startSector, uint64_t sectors) : StartSector(startSector), Sectors(sectors) {
        char folder[] = "/tmp/oxos-hddfs-XXXXXX";
        Folder = mkdtemp(folder);
        Volume = Folder + "/volume.img";
        Report = Folder + "/fsck.txt";
        EXPECT_TRUE(image.Save(Volume, startSector, sectors)) << Volume;
        File = open(Volume.c_str(), O_WRONLY | O_LARGEFILE);
        EXPECT_GE(File, 0) << Volume;
    }

    ~FsckVolume() {
        close(File);
        unlink(Volume.c_str());
        unlink(Report.c_str());
        rmdir(Folder.c_str());
    }

    // The part of the write that is inside the volume.
    void Apply(const host::DiskWrite &write) {
        for (uint32_t i = 0; i < write.Count; i++) {
            uint64_t sector = write.Sector + i;
            if (sector < StartSector || sector >= StartSector + Sectors)
                continue;
            EXPECT_EQ(pwrite64(File, &write.Data[(size_t)i * host::DISK_SECTOR_SIZE], host::DISK_SECTOR_SIZE,
                               (off64_t)((sector - StartSector) * host::DISK_SECTOR_SIZE)),
                      (ssize_t)host::DISK_SECTOR_SIZE);
        }
    }

    // fsck.exfat -n on the volume: empty when it finds the volume clean, else its exit code and what it printed.
    std::string Run() {
        std::string command = "PATH=$PATH:/usr/sbin fsck.exfat -n " + Volume + " >" + Report + " 2>&1";
        int code = system(command.c_str());
        if (code == 0)
            return "";
        std::string said = "exit " + std::to_string(WEXITSTATUS(code));
        FILE *report = fopen(Report.c_str(), "r");
        char line[300];
        while (report && fgets(line, sizeof(line), report)) {
            std::string text = line;
            while (!text.empty() && (text.back() == '\n' || text.back() == ' '))
                text.pop_back();
            if (!text.empty() && text.find("exfatprogs version") == std::string::npos)
                said += "; " + text;
        }
        if (report)
            fclose(report);
        return said;
    }

  private:
    uint64_t StartSector, Sectors;      // the volume's place on the disk
    std::string Folder, Volume, Report; // a folder of its own under /tmp, with the volume's file and fsck's output in it
    int File = -1;                      // the volume's file, open for the replayed writes
};

} // namespace

bool IsFsckInstalled() {
    static const bool installed = IsInstalled("fsck.exfat");
    return installed;
}

std::vector<std::string> NameCallers(const std::vector<host::DiskWrite> &Writes) {
    std::vector<std::string> names(Writes.size());
    const char *tool = IsInstalled("llvm-addr2line") ? "llvm-addr2line" : IsInstalled("addr2line") ? "addr2line" : nullptr;
    char binary[1024] = {};
    if (readlink("/proc/self/exe", binary, sizeof(binary) - 1) <= 0)
        tool = nullptr;
    // One run for every address: -a prints each address before its functions and lines (-i: with the functions inlined there). An address is a return
    // address: the byte before it is in the call.
    std::string command = std::string(tool ? tool : "") + " -e " + binary + " -a -f -i -C";
    std::set<uintptr_t> asked; // the addresses in the command
    char number[24];
    for (const host::DiskWrite &write : Writes) {
        for (uintptr_t caller : write.Callers) {
            snprintf(number, sizeof(number), " %#lx", (unsigned long)(caller - 1));
            if (asked.insert(caller - 1).second)
                command += number;
        }
    }
    std::map<uintptr_t, std::string> resolved; // each address's driver functions and lines
    FILE *output = tool ? popen((command + " 2>/dev/null").c_str(), "r") : nullptr;
    char line[1000];
    uintptr_t address = 0;
    std::string function;
    while (output && fgets(line, sizeof(line), output)) {
        std::string text = line;
        while (!text.empty() && text.back() == '\n')
            text.pop_back();
        if (text.compare(0, 2, "0x") == 0) {
            address = (uintptr_t)strtoul(text.c_str(), nullptr, 16);
            function.clear();
        } else if (function.empty()) {
            function = text.substr(0, text.find('('));
            function = function.substr(function.rfind("::") == std::string::npos ? 0 : function.rfind("::") + 2);
        } else {
            // "path/to/file.cpp:123 (discriminator 1)": the driver's and the file system cache's files only; a line of 0 or ? is one the compiler gave
            // no line (code it merged), and is left out.
            if (text.find("/filesystems/") != std::string::npos) {
                std::string place = text.substr(text.rfind('/') + 1);
                place = place.substr(0, place.find(' '));
                if (place.size() > 2 && (place.compare(place.size() - 2, 2, ":0") == 0 || place.compare(place.size() - 2, 2, ":?") == 0))
                    place.resize(place.size() - 2);
                resolved[address] += (resolved[address].empty() ? "" : " < ") + function + " " + place;
            }
            function.clear();
        }
    }
    if (output)
        pclose(output);
    for (size_t i = 0; i < Writes.size(); i++) {
        for (uintptr_t caller : Writes[i].Callers) {
            auto found = resolved.find(caller - 1);
            snprintf(number, sizeof(number), "%#lx", (unsigned long)caller);
            if (found != resolved.end())
                names[i] += (names[i].empty() ? "" : " < ") + found->second;
            else if (!tool)
                names[i] += (names[i].empty() ? "" : " ") + std::string(number);
        }
    }
    return names;
}

// --- The power-cut check

namespace {

// Names the places of a volume: where bytes of the disk are in its layout, and whose clusters they are.
class VolumePlaces {
  public:
    // The layout is read from Image, and so are the clusters' owners.
    VolumePlaces(const TestVolume &volume, const host::DiskImage &image) : Volume(volume) {
        Readable = volume.IsEXFAT ? host::ReadEXFATGeometry(image, volume.StartSector, &EXFAT)
                                  : host::ReadFATXGeometry(image, volume.StartSector, volume.Sectors, &FATX);
        AddOwners(volume.Check(image));
    }

    // The owners another state of the volume gives its clusters (files that an operation made).
    void AddOwners(const host::VolumeCheck &check) {
        for (const auto &[cluster, name] : check.Owners)
            Owners.emplace(cluster, name);
    }

    // "FAT", "allocation bitmap", "cluster 12 (\E\a.bin)", "clusters 12-14 (\E\a.bin, no file)": where Length bytes from byte Offset of the disk are.
    std::string Describe(uint64_t offset, uint64_t length) const {
        uint64_t start = Volume.StartSector * host::DISK_SECTOR_SIZE, end = start + Volume.Sectors * host::DISK_SECTOR_SIZE;
        if (offset < start || offset + length > end)
            return "outside the volume";
        if (!Readable)
            return "an unreadable volume";
        if (!Volume.IsEXFAT) {
            if (offset < FATX.FatOffset)
                return "the volume's header";
            if (offset < FATX.DataOffset)
                return (offset - FATX.FatOffset) / FATX.FatEntryBytes > FATX.ClusterCount ? "FAT, after the last cluster's entry" : "FAT";
            return DescribeClusters(offset, length, FATX.DataOffset, FATX.ClusterBytes, 1);
        }
        if (offset < EXFAT.FatOffset)
            return "the boot region";
        if (offset < EXFAT.HeapOffset)
            return (offset - EXFAT.FatOffset) / 4 >= EXFAT.ClusterCount + 2 ? "FAT, after the last cluster's entry" : "FAT";
        if (offset >= EXFAT.BitmapOffset && offset + length <= EXFAT.BitmapOffset + EXFAT.ClusterBytes) {
            bool inBitmap = offset < EXFAT.BitmapOffset + (EXFAT.ClusterCount + 7) / 8;
            return inBitmap ? "allocation bitmap" : "the allocation bitmap's cluster, after the bitmap's last byte";
        }
        return DescribeClusters(offset, length, EXFAT.HeapOffset, EXFAT.ClusterBytes, 2);
    }

  private:
    // The clusters holding the bytes, where the clusters start at DataOffset and are numbered from FirstCluster, with each one's owner.
    std::string DescribeClusters(uint64_t offset, uint64_t length, uint64_t dataOffset, uint32_t clusterBytes, uint32_t firstCluster) const {
        uint32_t first = (uint32_t)((offset - dataOffset) / clusterBytes) + firstCluster;
        uint32_t last = (uint32_t)((offset + length - 1 - dataOffset) / clusterBytes) + firstCluster;
        std::string text = first == last ? "cluster " + std::to_string(first) : "clusters " + std::to_string(first) + "-" + std::to_string(last);
        std::string names;
        for (uint32_t cluster = first; cluster <= last; cluster++) {
            auto found = Owners.find(cluster);
            std::string name = found == Owners.end() ? "no file" : found->second;
            if (names.find(name) == std::string::npos)
                names += (names.empty() ? "" : ", ") + name;
        }
        return text + " (" + names + ")";
    }

    const TestVolume &Volume;               // the volume
    bool Readable = false;                  // its layout could be read
    host::EXFATGeometry EXFAT = {};         // an exFAT volume's layout
    host::FATXGeometry FATX = {};           // a FATX volume's layout
    std::map<uint32_t, std::string> Owners; // what names each cluster: a path, or one of the volume's own tables
};

} // namespace

host::VolumeCheck TestVolume::Check(const host::DiskImage &Image) const {
    return IsEXFAT ? host::CheckEXFATVolume(Image, StartSector) : host::CheckFATXVolume(Image, StartSector, Sectors);
}

host::VolumeState PowerCutReport::WorstState() const {
    host::VolumeState worst = host::VolumeState::CLEAN;
    for (const host::Verdict &prefix : Prefixes)
        worst = std::max(worst, prefix.State);
    return worst;
}

size_t PowerCutReport::CountPrefixes(host::VolumeState State) const {
    size_t count = 0;
    for (const host::Verdict &prefix : Prefixes)
        count += prefix.State == State;
    return count;
}

std::string PowerCutReport::Summarize() const {
    std::string text = std::to_string(Prefixes.size()) + " prefixes: worst " + host::VolumeStateName(WorstState()) + " (";
    bool first = true;
    for (host::VolumeState state : {host::VolumeState::CLEAN, host::VolumeState::LEAK_ONLY, host::VolumeState::TWO_NAMES, host::VolumeState::DAMAGE}) {
        if (!CountPrefixes(state))
            continue;
        text += std::string(first ? "" : ", ") + host::VolumeStateName(state) + " " + std::to_string(CountPrefixes(state));
        first = false;
    }
    return text + (FsckRan ? "), fsck.exfat on each" : "), no fsck.exfat");
}

std::string PowerCutReport::Describe() const {
    std::string text = Summarize() + "\n";
    std::vector<std::string> callers = NameCallers(Writes);
    for (size_t n = 0; n < Prefixes.size(); n++) {
        if (n) {
            const host::DiskWrite &write = Writes[n - 1];
            text += "  write " + std::to_string(n) + ": " + std::to_string(write.Count) + " sectors at " + std::to_string(write.Sector) + ", " + Places[n - 1] +
                    "\n      by " + callers[n - 1] + "\n";
        }
        text += "  with " + std::to_string(n) + (n == 1 ? " write: " : " writes: ") + host::VolumeStateName(Prefixes[n].State) + "\n";
        for (const std::string &finding : Prefixes[n].Findings)
            text += "      " + finding + "\n";
        if (n < FsckFindings.size() && !FsckFindings[n].empty())
            text += "      fsck.exfat: " + FsckFindings[n] + "\n";
    }
    return text;
}

PowerCutReport CutPowerAtEveryWrite(const TestVolume &Volume, const host::OperationEffect &Effect, const std::function<void()> &Operation) {
    PowerCutReport report;
    host::DiskImage image = *Volume.Disk; // the disk before the operation: the writes are replayed on it
    host::VolumeCheck before = Volume.Check(image);
    host::StartDiskLog();
    Operation();
    report.Writes = host::StopDiskLog();

    // The files of the volume before and after the operation name the clusters the writes went to.
    VolumePlaces places(Volume, image);
    places.AddOwners(Volume.Check(*Volume.Disk));
    report.FsckRan = Volume.IsEXFAT && IsFsckInstalled();
    std::optional<FsckVolume> fsck;
    if (report.FsckRan)
        fsck.emplace(image, Volume.StartSector, Volume.Sectors);
    for (size_t n = 0;; n++) {
        host::Verdict verdict = host::JudgeVolume(before, Volume.Check(image), Effect);
        if (fsck) {
            report.FsckFindings.push_back(fsck->Run());
            if (!report.FsckFindings.back().empty() && verdict.State == host::VolumeState::CLEAN) {
                ADD_FAILURE() << "with " << n << " writes fsck.exfat finds a problem and the test's own check finds none: "
                              << report.FsckFindings.back();
            }
        }
        report.Prefixes.push_back(verdict);
        if (n == report.Writes.size())
            break;
        const host::DiskWrite &write = report.Writes[n];
        report.Places.push_back(places.Describe(write.Sector * host::DISK_SECTOR_SIZE, (uint64_t)write.Count * host::DISK_SECTOR_SIZE));
        image.Apply(write);
        if (fsck)
            fsck->Apply(write);
    }
    if (IsTestLogOn())
        printf("[ power cut] %s: %s", host::CurrentTestName.c_str(), report.Describe().c_str());
    return report;
}

// --- Writes that land where they should not

std::vector<ByteRange> FindChangesOutside(const host::DiskImage &Before, const std::vector<host::DiskWrite> &Writes, const std::vector<ByteRange> &Allowed) {
    std::vector<ByteRange> changes;
    host::DiskImage image = Before;
    for (const host::DiskWrite &write : Writes) {
        uint64_t start = write.Sector * host::DISK_SECTOR_SIZE;
        std::vector<uint8_t> old = image.Bytes(start, write.Data.size());
        for (size_t i = 0; i < write.Data.size(); i++) {
            if (old[i] == write.Data[i])
                continue;
            uint64_t at = start + i;
            bool allowed = false;
            for (const ByteRange &range : Allowed)
                allowed = allowed || (at >= range.Offset && at - range.Offset < range.Length);
            if (allowed)
                continue;
            if (!changes.empty() && changes.back().Offset + changes.back().Length == at)
                changes.back().Length++;
            else
                changes.push_back({at, 1});
        }
        image.Apply(write);
    }
    return changes;
}

std::string DescribeChanges(const TestVolume &Volume, const host::DiskImage &Before, const std::vector<ByteRange> &Changes) {
    VolumePlaces places(Volume, Before);
    std::vector<std::pair<std::string, uint64_t>> counts; // the bytes changed in each place, in the order the places were met
    for (const ByteRange &change : Changes) {
        std::string place = places.Describe(change.Offset, change.Length);
        auto found = std::find_if(counts.begin(), counts.end(), [&](const auto &count) {
            return count.first == place;
        });
        if (found == counts.end())
            counts.emplace_back(place, change.Length);
        else
            found->second += change.Length;
    }
    std::string text;
    for (const auto &[place, bytes] : counts)
        text += std::to_string(bytes) + (bytes == 1 ? " byte" : " bytes") + " changed in " + place + "\n";
    return text;
}

} // namespace hddfs_test
