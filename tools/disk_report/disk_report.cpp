// OXOS disk report (XODK, tools/xodk_app.mk, title XK-1103): reads the hard disk's sectors and the structures OXOS's disk layout code looks at, mounts the
// partitions through XODK as the dashboard and its FTP server do, and writes everything to OXOS_disk_report.zip for diagnosing a disk OXOS does not mount
// (spec/oxos_internal/45, 05_exfat_storage_spec.md). Reads only: no sector, table or setting is written; the archive goes next to the title or on E:/C:.
#include <oxos_kernel.h>
#include <xodk.hpp>

#include <cstdio>
#include <cstring>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "disk_probe.h"
#include <xodk/ui/ui.hpp>

#include "../../apps/oxos_theme/oxos_theme.hpp"

namespace {

namespace probe = disk_report;
namespace storage = xodk::console::storage;
namespace zip = xodk::runtime::files::zip;

constexpr const char *REPORT_TITLE = "OXOS disk report";
constexpr const char *REPORT_FILE = "OXOS_disk_report.zip";
constexpr const char *PARTINFO_MAGIC = "****PARTINFO****";

struct ARCHIVE_FILE {
    std::string Path;
    std::vector<uint8_t> Data;
};

struct DRIVE_INFO {
    char Letter;
    std::string Target, FileSystem;
    bool SpaceOk;
    uint64_t FreeBytes, TotalBytes;
    storage::ListResult ListResult;
    std::vector<storage::DirectoryEntry> Entries;
};

struct LENGTH_CANDIDATE {
    uint64_t LengthSectors;
    std::string Source;
};

// One sector address probed for a volume or partition table, with every length a caller or OXOS could give the volume at it.
struct START_CANDIDATE {
    uint64_t Lba;
    std::string Source;
    std::vector<LENGTH_CANDIDATE> Lengths;
    bool ReadOk;
    NTSTATUS ReadStatus;
    std::string Kind;
    probe::FATX_SUPERBLOCK Fatx;
    probe::EXFAT_INFO Exfat;
    std::vector<probe::FATX_CHECK> Checks;
    std::string RootNameSample;
};

std::string LbaText(uint64_t Lba) {
    char buffer[32];
    snprintf(buffer, sizeof(buffer), "%08llx", static_cast<unsigned long long>(Lba));
    return buffer;
}

void SaveFile(std::vector<ARCHIVE_FILE> &Files, const std::string &Name, const std::vector<uint8_t> &Data) {
    if (Data.empty())
        return;
    for (auto &f : Files) {
        if (f.Path == Name) {
            f.Data = Data;
            return;
        }
    }
    Files.push_back({Name, Data});
}


void AddLine(std::string &Text, const char *Format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, Format);
    vsnprintf(buffer, sizeof(buffer), Format, args);
    va_end(args);
    Text += buffer;
    Text += '\n';
}

std::string HexBytes(const void *Data, size_t Size) {
    const auto *p = static_cast<const uint8_t *>(Data);
    std::string text;
    const char *digits = "0123456789abcdef";
    for (size_t i = 0; i < Size; i++) {
        text.push_back(digits[p[i] >> 4]);
        text.push_back(digits[p[i] & 15]);
    }
    return text;
}

std::string AsciiBytes(const void *Data, size_t Size) {
    const auto *p = static_cast<const uint8_t *>(Data);
    std::string text;
    for (size_t i = 0; i < Size; i++)
        text.push_back(p[i] >= 0x20 && p[i] < 0x7F ? static_cast<char>(p[i]) : '.');
    return text;
}

std::string StatusText(NTSTATUS Status) {
    char buffer[32];
    snprintf(buffer, sizeof(buffer), "0x%08lx", static_cast<unsigned long>(Status));
    return buffer;
}

std::string GuidText(const uint8_t Guid[16]) {
    return "{" + HexBytes(Guid, 4) + "-" + HexBytes(Guid + 4, 2) + "-" + HexBytes(Guid + 6, 2) + "-" + HexBytes(Guid + 8, 2) + "-" +
           HexBytes(Guid + 10, 6) + "}";
}

// The sector cache: one read per LBA, and the archive copies saved for the files the analyst may need.
class SECTOR_STORE {
public:
    explicit SECTOR_STORE(probe::RawDisk &Disk) : disk(Disk) {}

    bool Get(uint64_t Lba, std::vector<uint8_t> &Out, NTSTATUS &Status) {
        auto it = cache.find(Lba);
        if (it != cache.end()) {
            Out = it->second;
            Status = statuses[Lba];
            return true;
        }
        uint32_t info = 0;
        Status = disk.ReadSector(Lba, Out, &info);
        cache[Lba] = Out;
        statuses[Lba] = Status;
        return NT_SUCCESS(Status);
    }

    bool Get(uint64_t Lba, std::vector<uint8_t> &Out) {
        NTSTATUS status;
        return Get(Lba, Out, status);
    }

    void Save(std::vector<ARCHIVE_FILE> &Files, const std::string &Name, const std::vector<uint8_t> &Data) { SaveFile(Files, Name, Data); }

private:
    probe::RawDisk &disk;
    std::map<uint64_t, std::vector<uint8_t>> cache;
    std::map<uint64_t, NTSTATUS> statuses;
};

START_CANDIDATE &CandidateAt(std::vector<START_CANDIDATE> &Candidates, uint64_t Lba, const std::string &Source) {
    for (auto &c : Candidates) {
        if (c.Lba == Lba) {
            if (Source.size() && c.Source.find(Source) == std::string::npos)
                c.Source += "; " + Source;
            return c;
        }
    }
    START_CANDIDATE c = {};
    c.Lba = Lba;
    c.Source = Source;
    Candidates.push_back(c);
    return Candidates.back();
}

void AddLength(START_CANDIDATE &Candidate, uint64_t Length, const std::string &Source) {
    if (!Length)
        return;
    for (auto &l : Candidate.Lengths) {
        if (l.LengthSectors == Length) {
            if (Source.size() && l.Source.find(Source) == std::string::npos)
                l.Source += "; " + Source;
            return;
        }
    }
    Candidate.Lengths.push_back({Length, Source});
}

// The FATX fixed partitions OXOS assumes when the disk carries no table (spec/oxos_internal/45 §5 rule 4).
void AddFixedCandidates(std::vector<START_CANDIDATE> &Candidates, uint64_t DiskSectors) {
    AddLength(CandidateAt(Candidates, 0x400, "fixed X:"), 0x177000, "OXOS fixed X");
    AddLength(CandidateAt(Candidates, 0x465400, "fixed C:"), 0xFA000, "OXOS fixed C");
    AddLength(CandidateAt(Candidates, 0x55F400, "fixed E:"), 0x9896B0, "OXOS fixed E");
    AddLength(CandidateAt(Candidates, 0x177400, "fixed Y:"), 0x177000, "OXOS fixed Y");
    AddLength(CandidateAt(Candidates, 0x2EE400, "fixed Z:"), 0x177000, "OXOS fixed Z");
    constexpr uint64_t RETAIL_END = 0xEE8AB0, LBA28_END = 0x0FFFFFFF, CAP = 0x74000000, MIN = 0x200000, FULL_END = 0x7FFFFFFF8ULL;
    uint64_t n = DiskSectors;
    if (n > RETAIL_END) {
        START_CANDIDATE &f = CandidateAt(Candidates, RETAIL_END, "fixed F:");
        uint64_t endDefault = n < LBA28_END ? n : LBA28_END;
        uint64_t lenDefault = endDefault > RETAIL_END ? endDefault - RETAIL_END : 0;
        uint64_t capped = lenDefault > CAP ? CAP : lenDefault;
        if (capped)
            AddLength(f, capped, capped > MIN ? "OXOS default F (cap 0x74000000)" : "OXOS default F length (too small for a partition)");
        if (lenDefault)
            AddLength(f, lenDefault, "to sector 0x0FFFFFFF (F small layout)");
        uint64_t endFull = n < FULL_END ? n : FULL_END;
        if (endFull > RETAIL_END)
            AddLength(f, endFull - RETAIL_END, "to disk end (cap 0x7FFFFFFF8)");
        if (n > RETAIL_END)
            AddLength(f, n - RETAIL_END, "to disk end");
        if (n > LBA28_END) {
            START_CANDIDATE &g = CandidateAt(Candidates, LBA28_END, "fixed G:");
            uint64_t endG = n < 0xFFFFFFFFULL ? n : 0xFFFFFFFFULL;
            uint64_t lenG = endG > LBA28_END ? endG - LBA28_END : 0;
            uint64_t gCapped = lenG > CAP ? CAP : lenG;
            if (gCapped)
                AddLength(g, gCapped, "OXOS default G (cap 0x74000000)");
            if (lenG)
                AddLength(g, lenG, "to min(disk end, 0xFFFFFFFF) (G to-end layout)");
            if (n > endG)
                AddLength(g, n - LBA28_END, "to disk end");
        }
    }
}

void CollectDrives(std::vector<DRIVE_INFO> &Drives, std::string &MountedResult, std::string &MountedLetters) {
    MountedResult = storage::MountHardDiskDrives();
    MountedLetters = storage::GetMountedDriveLetters();
    for (const char *letter : {"E", "C", "D", "F", "G", "X", "Y", "Z"}) {
        char drive = letter[0];
        if (!storage::IsDriveMounted(drive))
            continue;
        DRIVE_INFO info = {};
        info.Letter = drive;
        info.Target = storage::GetDriveTarget(drive);
        std::string root = std::string(1, drive) + ":\\";
        info.FileSystem = storage::GetFileSystemName(root.c_str());
        auto space = storage::GetDriveSpace(root.c_str());
        info.SpaceOk = space.has_value();
        if (info.SpaceOk) {
            info.FreeBytes = space->freeBytes;
            info.TotalBytes = space->totalBytes;
        }
        info.ListResult = storage::ListDirectory(root.c_str(), &info.Entries);
        Drives.push_back(info);
    }
}

struct LAYOUT_OBSERVATIONS {
    bool sector0Partinfo;
    bool sector0Mbr;
    bool protectiveMbr;
    bool mbrType07;
    std::string mbrType07Entry;
    bool mbrExfat;
    std::string mbrExfatEntry;
    bool gptExfat;
    std::string gptExfatEntry;
    bool diskHasFatx;
    std::string expected;
};

LAYOUT_OBSERVATIONS ObserveLayout(SECTOR_STORE &Sectors, uint64_t DiskSectors, const std::vector<uint8_t> &Sector0, const probe::MBR_ENTRY Mbr[4],
                                  bool MbrValid, const probe::GPT_HEADER &GptPrimary, const probe::GPT_HEADER &GptBackup) {
    LAYOUT_OBSERVATIONS out = {};
    if (Sector0.empty()) {
        out.expected = "sector 0 could not be read";
        return out;
    }
    out.sector0Partinfo = memcmp(Sector0.data(), PARTINFO_MAGIC, 16) == 0;
    out.sector0Mbr = MbrValid && !out.sector0Partinfo;
    if (out.sector0Mbr)
        out.protectiveMbr = Mbr[0].Type == 0xEE;
    if (out.sector0Mbr && !out.protectiveMbr) {
        for (int i = 0; i < 4; i++) {
            if (!Mbr[i].Type || !Mbr[i].Sectors)
                continue;
            if (Mbr[i].Type == 0x07 && !out.mbrType07) {
                out.mbrType07 = true;
                out.mbrType07Entry = "entry " + std::to_string(i);
            }
            std::vector<uint8_t> first;
            if (Mbr[i].Start < DiskSectors && Sectors.Get(Mbr[i].Start, first) && memcmp(first.data() + 3, "EXFAT   ", 8) == 0 &&
                probe::FitsInDisk(Mbr[i].Start, Mbr[i].Sectors, DiskSectors)) {
                probe::EXFAT_INFO e = probe::ParseExfat(first);
                if (e.OxosReservedAreaLeavesData(Mbr[i].Start) && !out.mbrExfat) {
                    out.mbrExfat = true;
                    out.mbrExfatEntry = "entry " + std::to_string(i);
                }
            }
        }
    }
    for (const probe::GPT_HEADER *gpt : {&GptPrimary, &GptBackup}) {
        if (!gpt->Present || !gpt->HeaderCrcOk)
            continue;
        for (const auto &e : gpt->Entries) {
            std::vector<uint8_t> first;
            if (e.Start && e.Last >= e.Start && e.Last < DiskSectors && e.Start < DiskSectors && Sectors.Get(e.Start, first) &&
                memcmp(first.data() + 3, "EXFAT   ", 8) == 0) {
                probe::EXFAT_INFO ex = probe::ParseExfat(first);
                if (ex.OxosReservedAreaLeavesData(e.Start) && !out.gptExfat) {
                    out.gptExfat = true;
                    out.gptExfatEntry = e.Name;
                }
            }
        }
    }
    std::vector<uint8_t> cOrE;
    for (uint64_t lba : {0x465400ULL, 0x55F400ULL}) {
        if (lba < DiskSectors && Sectors.Get(lba, cOrE) && probe::Le32(cOrE.data()) == 0x58544146)
            out.diskHasFatx = true;
    }
    bool exfat = out.gptExfat || out.mbrExfat || memcmp(Sector0.data() + 3, "EXFAT   ", 8) == 0;
    if (exfat)
        out.expected = "OXOS's DiskReadLayout takes an exFAT layout (GPT, MBR or whole-disk exFAT volume)";
    else if (out.sector0Mbr && out.protectiveMbr)
        out.expected = "protective MBR with GPT: no usable exFAT partition, so OXOS sets DiskHasForeignLayout (no partitions created)";
    else if (out.sector0Mbr && out.mbrType07)
        out.expected = "MBR with a type-0x07 entry and no usable exFAT partition: OXOS sets DiskHasForeignLayout (no partitions created)";
    else if (out.sector0Partinfo)
        out.expected = "PARTINFO table at sector 0: OXOS's partitions 1-14 are its in-use, in-range entries only";
    else if (out.sector0Mbr)
        out.expected = "MBR without type 0x07 and without exFAT: OXOS ignores the MBR entries and uses PARTINFO/end-table or the default FATX layout";
    else
        out.expected = "no PARTINFO or PC table at sector 0: OXOS uses a table at the disk's end if found, else the default FATX layout "
                       "(cold-boot volume checks may change F:/G:)";
    return out;
}

// Checks a candidate start, calls AnalyzeFatx for each length and keeps the archive copies for every volume that checks out.
void ProbeCandidate(probe::RawDisk &Disk, SECTOR_STORE &Sectors, START_CANDIDATE &C, std::vector<ARCHIVE_FILE> &Files) {
    std::vector<uint8_t> sector;
    C.ReadOk = Sectors.Get(C.Lba, sector, C.ReadStatus);
    if (!C.ReadOk)
        return;
    C.Kind = probe::SectorKind(sector.data());
    Sectors.Save(Files, "starts/lba_" + LbaText(C.Lba) + "_sector0.bin", sector);
    C.Fatx = probe::ParseFatxSuperblock(sector);
    C.Exfat = probe::ParseExfat(sector);
    bool savedRaw = false;
    for (const auto &l : C.Lengths) {
        probe::FATX_CHECK check = {};
        if (C.Fatx.Present)
            probe::AnalyzeFatx(Disk, C.Lba, C.Fatx, l.LengthSectors, l.Source, check);
        else {
            check.LengthSectors = l.LengthSectors;
            check.Source = l.Source;
            check.CheckDetail = "not a FATX superblock";
            check.MountDetail = "not a FATX superblock";
        }
        if ((check.MountOk || check.CheckOk) && !savedRaw) {
            savedRaw = true;
            std::string base = "fatx/lba_" + LbaText(C.Lba);
            SaveFile(Files, base + "_superblock.bin", sector);
            if (!check.FatHead.empty())
                SaveFile(Files, base + "_fat.bin", check.FatHead);
            if (!check.Root.empty())
                SaveFile(Files, base + "_root.bin", check.Root);
            C.RootNameSample.clear();
            for (size_t i = 0; i < check.RootNames.size() && i < 12; i++) {
                if (i)
                    C.RootNameSample += "; ";
                C.RootNameSample += check.RootNames[i];
            }
        }
        C.Checks.push_back(check);
    }
}

void AddPartitionTables(probe::RawDisk &Disk, SECTOR_STORE &Sectors, uint64_t DiskSectors, std::vector<START_CANDIDATE> &Candidates,
                        std::vector<ARCHIVE_FILE> &Files, probe::PARTINFO_TABLE &Table0, probe::PARTINFO_TABLE &TableEnd8,
                        probe::PARTINFO_TABLE &TableLast, bool &MbrValid, probe::MBR_ENTRY Mbr[4], probe::GPT_HEADER &GptPrimary,
                        probe::GPT_HEADER &GptBackup) {
    std::vector<uint8_t> sector0, end8, last;
    Sectors.Get(0, sector0);
    Sectors.Get(DiskSectors - 8, end8);
    Sectors.Get(DiskSectors - 1, last);
    Sectors.Save(Files, "sector_0000.bin", sector0);
    Sectors.Save(Files, "sector_end_minus_8.bin", end8);
    Sectors.Save(Files, "sector_last.bin", last);
    probe::ParsePartInfo(sector0, 0, "sector 0", DiskSectors, Table0);
    probe::ParsePartInfo(end8, DiskSectors - 8, "disk_sectors - 8", DiskSectors, TableEnd8);
    probe::ParsePartInfo(last, DiskSectors - 1, "last sector", DiskSectors, TableLast);
    if (Table0.Present) {
        for (ULONG i = 0; i < Table0.Entries.size(); i++)
            if (Table0.Entries[i].Accepted)
                AddLength(CandidateAt(Candidates, Table0.Entries[i].Start, "PARTINFO sector 0 entry " + std::to_string(i + 1)), Table0.Entries[i].Length,
                          "PARTINFO sector 0 entry " + std::to_string(i + 1));
    }
    if (TableEnd8.Present) {
        for (ULONG i = 0; i < TableEnd8.Entries.size(); i++)
            if (TableEnd8.Entries[i].Accepted)
                AddLength(CandidateAt(Candidates, TableEnd8.Entries[i].Start, "PARTINFO end-8 entry " + std::to_string(i + 1)),
                          TableEnd8.Entries[i].Length, "PARTINFO end-8 entry " + std::to_string(i + 1));
    }
    if (TableLast.Present) {
        for (ULONG i = 0; i < TableLast.Entries.size(); i++)
            if (TableLast.Entries[i].Accepted)
                AddLength(CandidateAt(Candidates, TableLast.Entries[i].Start, "PARTINFO last entry " + std::to_string(i + 1)),
                          TableLast.Entries[i].Length, "PARTINFO last entry " + std::to_string(i + 1));
    }
    MbrValid = !sector0.empty() && probe::ParseMbr(sector0, Mbr);
    if (MbrValid) {
        for (int i = 0; i < 4; i++) {
            if (!Mbr[i].Type || !Mbr[i].Sectors)
                continue;
            START_CANDIDATE &c = CandidateAt(Candidates, Mbr[i].Start, "MBR entry " + std::to_string(i));
            if (probe::FitsInDisk(Mbr[i].Start, Mbr[i].Sectors, DiskSectors))
                AddLength(c, Mbr[i].Sectors, "MBR entry " + std::to_string(i));
        }
    }
    probe::ParseGpt(Disk, 1, GptPrimary);
    probe::ParseGpt(Disk, DiskSectors - 1, GptBackup);
    if (!GptPrimary.EntriesRaw.empty())
        Sectors.Save(Files, "gpt_primary_entries.bin", GptPrimary.EntriesRaw);
    if (!GptBackup.EntriesRaw.empty())
        Sectors.Save(Files, "gpt_backup_entries.bin", GptBackup.EntriesRaw);
    for (int which = 0; which < 2; which++) {
        const probe::GPT_HEADER &gpt = which == 0 ? GptPrimary : GptBackup;
        if (!gpt.Present)
            continue;
        const char *name = which == 0 ? "GPT primary" : "GPT backup";
        for (size_t i = 0; i < gpt.Entries.size(); i++) {
            const auto &e = gpt.Entries[i];
            if (!e.Start || e.Last < e.Start)
                continue;
            START_CANDIDATE &c = CandidateAt(Candidates, e.Start, std::string(name) + " entry " + std::to_string(i));
            if (probe::FitsInDisk(e.Start, e.Last - e.Start + 1, DiskSectors))
                AddLength(c, e.Last - e.Start + 1, std::string(name) + " entry " + std::to_string(i));
        }
    }
}

void SaveReport(std::string &Text, const probe::RawDisk &Disk, const probe::IDENTIFY_INFO &Identify, const std::vector<DRIVE_INFO> &Drives,
                const std::string &MountedResult, const std::string &MountedLetters, const std::vector<probe::PARTITION_PROBE> &Partitions,
                const std::vector<uint8_t> &Sector0, const probe::PARTINFO_TABLE &Table0, const probe::PARTINFO_TABLE &TableEnd8,
                const probe::PARTINFO_TABLE &TableLast, bool MbrValid, const probe::MBR_ENTRY Mbr[4], const probe::GPT_HEADER &GptPrimary,
                const probe::GPT_HEADER &GptBackup, const LAYOUT_OBSERVATIONS &Layout, const std::vector<START_CANDIDATE> &Candidates,
                const std::vector<ARCHIVE_FILE> &Files, const std::string &TitlePath, const std::string &TitleDrive,
                const std::string &KernelVersionText, const std::string &KernelVersionStock) {
    AddLine(Text, "OXOS disk report");
    AddLine(Text, "tool: tools/disk_report (title XK-1103)");
    AddLine(Text, "kernel_version_text: %s", KernelVersionText.c_str());
    AddLine(Text, "kernel_version_reported: %s", KernelVersionStock.c_str());
    AddLine(Text, "title_image: %s", TitlePath.c_str());
    AddLine(Text, "title_drive: %s", TitleDrive.c_str());
    AddLine(Text, "uptime_ms: %lu", static_cast<unsigned long>(KeTickCount));
    AddLine(Text, "partition0_open: %s", StatusText(Disk.HandleStatus()).c_str());
    AddLine(Text, "disk_geometry_status: %s bytes_per_sector=%lu sectors=%llu bytes=%llu", StatusText(Disk.GeometryStatus()).c_str(),
             static_cast<unsigned long>(Disk.Geometry().BytesPerSector), static_cast<unsigned long long>(Disk.Sectors()),
             static_cast<unsigned long long>(Disk.Sectors() * 512));
    AddLine(Text, "");
    AddLine(Text, "== ATA IDENTIFY DEVICE ==");
    AddLine(Text, "ioctl_status: %s status_register: 0x%02x error_register: 0x%02x present: %d", StatusText(Identify.IoctlStatus).c_str(),
             Identify.StatusRegister, Identify.ErrorRegister, Identify.Present ? 1 : 0);
    AddLine(Text, "model: %s", Identify.Model.c_str());
    AddLine(Text, "serial: %s", Identify.Serial.c_str());
    AddLine(Text, "firmware: %s", Identify.Firmware.c_str());
    AddLine(Text, "lba28_sectors: %llu lba48_sectors: %llu", static_cast<unsigned long long>(Identify.Lba28Sectors),
             static_cast<unsigned long long>(Identify.Lba48Sectors));
    AddLine(Text, "word83=0x%04x (LBA bit10=%d) word86=0x%04x (LBA48 bit10=%d) word106=0x%04x word117=0x%04x word118=0x%04x", Identify.Word83,
             (Identify.Word83 >> 10) & 1, Identify.Word86, (Identify.Word86 >> 10) & 1, Identify.Word106, Identify.Word117, Identify.Word118);
    AddLine(Text, "");
    AddLine(Text, "== Mounted drives (XODK view) ==");
    AddLine(Text, "mount_hard_disk_drives: \"%s\"", MountedResult.c_str());
    AddLine(Text, "mounted_letters: \"%s\"", MountedLetters.c_str());
    for (const auto &d : Drives) {
        AddLine(Text, "drive %c: target=%s filesystem=%s space=%s free=%llu total=%llu list=%s entries=%zu", d.Letter, d.Target.c_str(),
                 d.FileSystem.c_str(), d.SpaceOk ? "ok" : "unknown", static_cast<unsigned long long>(d.FreeBytes),
                 static_cast<unsigned long long>(d.TotalBytes), storage::DescribeListResult(d.ListResult),
                 d.Entries.size());
        for (size_t i = 0; i < d.Entries.size() && i < 20; i++)
            AddLine(Text, "  entry: name=%s dir=%d size=%llu", d.Entries[i].name.c_str(), d.Entries[i].isDirectory ? 1 : 0,
                    static_cast<unsigned long long>(d.Entries[i].size));
    }
    AddLine(Text, "");
    AddLine(Text, "== Kernel partition devices (NtOpenFile + IOCTL) ==");
    for (const auto &p : Partitions) {
        if (!p.Opened) {
            AddLine(Text, "Partition%lu: open=%s", p.Number, StatusText(p.OpenStatus).c_str());
            continue;
        }
        AddLine(Text, "Partition%lu: open=ok info=%s start_bytes=%llu start_lba=%llu length_bytes=%llu length_sectors=%llu hidden=%lu "
                       "number=%lu type=0x%02x boot=%d recognized=%d read=%s info=%lu sector_kind=%s",
                p.Number, StatusText(p.InfoStatus).c_str(), static_cast<unsigned long long>(p.StartBytes),
                static_cast<unsigned long long>(p.StartBytes / 512), static_cast<unsigned long long>(p.LengthBytes),
                static_cast<unsigned long long>(p.LengthBytes / 512), static_cast<unsigned long>(p.HiddenSectors),
                static_cast<unsigned long>(p.PartitionNumber), p.PartitionType, p.BootIndicator ? 1 : 0, p.RecognizedPartition ? 1 : 0,
                StatusText(p.ReadStatus).c_str(), static_cast<unsigned long>(p.ReadInformation),
                p.FirstSector.size() >= 512 ? probe::SectorKind(p.FirstSector.data()) : "(none)");
    }
    AddLine(Text, "");
    AddLine(Text, "== Partition table request (device control 0xCAFEBABE on partition0, as XBMC sends it) ==");
    {
        char path[] = "\\Device\\Harddisk0\\partition0";
        ANSI_STRING name;
        RtlInitAnsiString(&name, path);
        OBJECT_ATTRIBUTES attributes = {nullptr, &name, OBJ_CASE_INSENSITIVE};
        IO_STATUS_BLOCK iosb = {};
        HANDLE handle = nullptr;
        NTSTATUS status = NtOpenFile(&handle, GENERIC_READ | SYNCHRONIZE, &attributes, &iosb, FILE_SHARE_READ | FILE_SHARE_WRITE, 0x10);
        AddLine(Text, "open: %s", StatusText(status).c_str());
        if (NT_SUCCESS(status)) {
            static unsigned int query[100], answer[100];
            memset(query, 0, sizeof(query));
            memset(answer, 0, sizeof(answer));
            status = NtDeviceIoControlFile(handle, nullptr, nullptr, nullptr, &iosb, 0xCAFEBABE, query, sizeof(query), answer, sizeof(answer));
            NtClose(handle);
            AddLine(Text, "request: %s answer: %08x %08x %08x %08x %08x %08x %08x", StatusText(status).c_str(), answer[0], answer[1], answer[2], answer[3],
                    answer[4], answer[5], answer[6]);
            if (status == 0 && answer[0] == 0xCAFEBABE && answer[1] == 0xBABEFACE) {
                const unsigned char *table = reinterpret_cast<const unsigned char *>(answer[3] + answer[6]);
                AddLine(Text, "table at 0x%08x: magic=\"%s\"", answer[3] + answer[6], AsciiBytes(table, 16).c_str());
                for (int i = 0; i < 14; i++) {
                    const unsigned char *entry = table + 0x30 + 0x20 * i;
                    unsigned int words[3];
                    memcpy(words, entry + 0x10, sizeof(words));
                    AddLine(Text, "  entry[%d] partition%d: name=\"%s\" flags=0x%08x start_lba=%u length_sectors=%u", i, i + 1,
                            AsciiBytes(entry, 16).c_str(), words[0], words[1], words[2]);
                }
            }
        }
    }
    AddLine(Text, "");
    AddLine(Text, "== Sector 0 and PC partition tables ==");
    AddLine(Text, "sector0_kind: %s", Sector0.size() >= 512 ? probe::SectorKind(Sector0.data()) : "(unreadable)");
    if (Sector0.size() >= 64)
        AddLine(Text, "sector0_first64_hex: %s ascii=\"%s\"", HexBytes(Sector0.data(), 64).c_str(), AsciiBytes(Sector0.data(), 64).c_str());
    AddLine(Text, "mbr_signature_55aa: %d", MbrValid ? 1 : 0);
    auto candidateKind = [&](uint64_t lba) -> std::string {
        for (const auto &c : Candidates) {
            if (c.Lba == lba)
                return c.ReadOk ? c.Kind : "read failed";
        }
        return "(not probed)";
    };
    if (MbrValid) {
        for (int i = 0; i < 4; i++)
            AddLine(Text, "  mbr[%d]: boot=0x%02x type=0x%02x start_lba=%lu sectors=%lu start_bytes=%llu length_bytes=%llu start_sector_kind=%s", i,
                    Mbr[i].Boot, Mbr[i].Type, static_cast<unsigned long>(Mbr[i].Start), static_cast<unsigned long>(Mbr[i].Sectors),
                    static_cast<unsigned long long>(Mbr[i].Start) * 512, static_cast<unsigned long long>(Mbr[i].Sectors) * 512,
                    candidateKind(Mbr[i].Start).c_str());
    }
    auto printGpt = [&](const char *Name, const probe::GPT_HEADER &gpt) {
        if (!gpt.Present) {
            AddLine(Text, "%s: absent", Name);
            return;
        }
        AddLine(Text, "%s: present header_size=%u header_crc=0x%08x computed=0x%08x crc_ok=%d current_lba=%llu backup_lba=%llu "
                       "first_usable=%llu last_usable=%llu entry_lba=%llu num_entries=%u entry_size=%u entries_crc=0x%08x "
                       "computed=0x%08x entries_crc_ok=%d disk_guid=%s",
                Name, gpt.HeaderSize, gpt.HeaderCrc, gpt.HeaderCrcComputed, gpt.HeaderCrcOk ? 1 : 0, static_cast<unsigned long long>(gpt.CurrentLba),
                static_cast<unsigned long long>(gpt.BackupLba), static_cast<unsigned long long>(gpt.FirstUsable),
                static_cast<unsigned long long>(gpt.LastUsable), static_cast<unsigned long long>(gpt.EntryLba), gpt.NumEntries, gpt.EntrySize,
                gpt.EntriesCrc, gpt.EntriesCrcComputed, gpt.EntriesCrcOk ? 1 : 0, GuidText(gpt.DiskGuid).c_str());
        for (size_t i = 0; i < gpt.Entries.size(); i++)
            AddLine(Text, "  gpt[%zu]: type=%s start_lba=%llu last_lba=%llu name=\"%s\" start_sector_kind=%s", i, GuidText(gpt.Entries[i].Type).c_str(),
                    static_cast<unsigned long long>(gpt.Entries[i].Start), static_cast<unsigned long long>(gpt.Entries[i].Last),
                    gpt.Entries[i].Name.c_str(), candidateKind(gpt.Entries[i].Start).c_str());
    };
    printGpt("gpt_primary", GptPrimary);
    printGpt("gpt_backup", GptBackup);
    auto printTable = [&](const char *Name, const probe::PARTINFO_TABLE &t) {
        AddLine(Text, "%s: present=%d where=%s lba=%llu", Name, t.Present ? 1 : 0, t.Where.c_str(), static_cast<unsigned long long>(t.Lba));
        if (!t.Present)
            return;
        for (size_t i = 0; i < t.Entries.size(); i++)
            AddLine(Text, "  entry[%zu] partition%zu: name=\"%s\" flags=0x%08x in_use=%d accepted=%d start_lba=%llu length_sectors=%llu", i, i + 1,
                    t.Entries[i].Name.c_str(), t.Entries[i].Flags, t.Entries[i].InUse ? 1 : 0, t.Entries[i].Accepted ? 1 : 0,
                    static_cast<unsigned long long>(t.Entries[i].Start), static_cast<unsigned long long>(t.Entries[i].Length));
    };
    printTable("partinfo_sector0", Table0);
    printTable("partinfo_end_minus_8", TableEnd8);
    printTable("partinfo_last", TableLast);
    AddLine(Text, "");
    AddLine(Text, "== OXOS layout inference ==");
    AddLine(Text, "sector0_partinfo=%d sector0_mbr=%d protective_mbr=%d mbr_type07=%d (%s) mbr_exfat=%d (%s) gpt_exfat=%d (%s) disk_has_fatx_at_c_or_e=%d",
            Layout.sector0Partinfo ? 1 : 0, Layout.sector0Mbr ? 1 : 0, Layout.protectiveMbr ? 1 : 0, Layout.mbrType07 ? 1 : 0,
            Layout.mbrType07Entry.c_str(), Layout.mbrExfat ? 1 : 0, Layout.mbrExfatEntry.c_str(), Layout.gptExfat ? 1 : 0,
            Layout.gptExfatEntry.c_str(), Layout.diskHasFatx ? 1 : 0);
    AddLine(Text, "expected_oxos_layout: %s", Layout.expected.c_str());
    AddLine(Text, "disk_has_fatx_suppresses_autoformat_on_foreign: %d", Layout.diskHasFatx ? 1 : 0);
    bool restricted = false, exfatMounted = false;
    for (const auto &c : Candidates)
        restricted = restricted || c.ReadStatus == static_cast<NTSTATUS>(0xC000000D);
    for (const auto &d : Drives)
        exfatMounted = exfatMounted || d.FileSystem == "exFAT";
    AddLine(Text, "partition0_restricted_raw_reads=%d exfat_drive_mounted=%d", restricted ? 1 : 0, exfatMounted ? 1 : 0);
    if (restricted && exfatMounted)
        AddLine(Text, "note: OXOS maps Partition0 to the exFAT reserved area (disk sectors 1024-2047) and refuses other offsets; raw disk "
                       "sectors are not readable through Partition0 on this layout");
    AddLine(Text, "");
    AddLine(Text, "== Candidate starts and FATX/exFAT volumes ==");
    for (const auto &c : Candidates) {
        AddLine(Text, "candidate lba=%llu (0x%llx) source=\"%s\" read=%s status=%s kind=%s", static_cast<unsigned long long>(c.Lba),
                static_cast<unsigned long long>(c.Lba), c.Source.c_str(), c.ReadOk ? "ok" : "failed", StatusText(c.ReadStatus).c_str(),
                c.Kind.c_str());
        if (c.Fatx.Present) {
            AddLine(Text, "  fatx_superblock: serial=0x%08x sectors_per_cluster=%lu root_cluster=%lu", c.Fatx.Serial,
                    static_cast<unsigned long>(c.Fatx.SectorsPerCluster), static_cast<unsigned long>(c.Fatx.RootCluster));
        }
        if (c.Exfat.Present) {
            AddLine(Text, "  exfat_boot: volume_length=%llu fat_offset=%lu fat_length=%lu cluster_heap=%lu cluster_count=%lu root_cluster=%lu "
                           "serial=0x%08x shifts=(%u,%u) fats=%u flags=0x%04x reserved_area_ok=%d",
                    static_cast<unsigned long long>(c.Exfat.VolumeLength), static_cast<unsigned long>(c.Exfat.FatOffset),
                    static_cast<unsigned long>(c.Exfat.FatLength), static_cast<unsigned long>(c.Exfat.ClusterHeapOffset),
                    static_cast<unsigned long>(c.Exfat.ClusterCount), static_cast<unsigned long>(c.Exfat.RootCluster), c.Exfat.Serial,
                    c.Exfat.BytesPerSectorShift, c.Exfat.SectorsPerClusterShift, c.Exfat.NumberOfFats, c.Exfat.VolumeFlags,
                    c.Exfat.OxosReservedAreaLeavesData(c.Lba) ? 1 : 0);
        }
        for (size_t i = 0; i < c.Checks.size(); i++) {
            const auto &chk = c.Checks[i];
            AddLine(Text, "  length=%llu sectors (%llu bytes) source=\"%s\": check_ok=%d check_detail=\"%s\" mount_ok=%d mount_detail=\"%s\"",
                    static_cast<unsigned long long>(chk.LengthSectors), static_cast<unsigned long long>(chk.LengthSectors * 512),
                    chk.Source.c_str(), chk.CheckOk ? 1 : 0, chk.CheckDetail.c_str(), chk.MountOk ? 1 : 0, chk.MountDetail.c_str());
        }
        if (c.Checks.empty() && c.Fatx.Present)
            AddLine(Text, "  (no length candidate for this FATX start)");
        if (!c.RootNameSample.empty())
            AddLine(Text, "  root_entries: %s", c.RootNameSample.c_str());
    }
    AddLine(Text, "");
    AddLine(Text, "== Files in this archive ==");
    AddLine(Text, "report.txt");
    for (const auto &f : Files)
        AddLine(Text, "%s (%zu bytes)", f.Path.c_str(), f.Data.size());
}

// Add report.txt and every raw file to the archive at Path; false on any zip error (the writer's destructor removes the temporary file).
bool WriteArchive(const std::string &Path, const std::string &ReportText, const std::vector<ARCHIVE_FILE> &Files, zip::Result &OutResult) {
    zip::Writer writer;
    OutResult = zip::Writer::CreateFile(Path.c_str(), &writer);
    if (OutResult != zip::Result::SUCCESS)
        return false;
    writer.SetCompression(zip::Compression::DEFAULT);
    auto add = [&](const std::string &Name, const void *Data, size_t Size) -> bool {
        OutResult = writer.AddBytes(Name, std::span<const std::byte>(static_cast<const std::byte *>(Data), Size));
        return OutResult == zip::Result::SUCCESS;
    };
    if (!add("report.txt", ReportText.data(), ReportText.size()))
        return false;
    for (const auto &f : Files)
        if (!add(f.Path, f.Data.data(), f.Data.size()))
            return false;
    OutResult = writer.Finish();
    return OutResult == zip::Result::SUCCESS;
}

std::string SaveReportArchive(const std::string &ReportText, const std::vector<ARCHIVE_FILE> &Files) {
    std::vector<std::string> paths;
    for (char letter : {'E', 'C', 'D', 'F', 'G', 'X', 'Y', 'Z'}) {
        if (storage::IsDriveMounted(letter))
            paths.push_back(std::string(1, letter) + ":\\" + REPORT_FILE);
    }
    zip::Result last = zip::Result::WRITE_FAILED;
    for (const auto &path : paths) {
        zip::Result result = zip::Result::SUCCESS;
        if (WriteArchive(path, ReportText, Files, result)) {
            DbgPrint("disk report: saved %s\n", path.c_str());
            return path;
        }
        last = result;
        DbgPrint("disk report: %s failed: %s\n", path.c_str(), zip::DescribeResult(result));
    }
    DbgPrint("disk report: could not write the archive: %s\n", zip::DescribeResult(last));
    return "";
}

} // namespace

int main() {
    namespace ui = xodk::ui;
    const bool haveScreen = ui::Open(oxos_theme::Make());
    ui::Screen screen(REPORT_TITLE);
    screen.SetTextAsWritten(true);
    if (haveScreen) {
        oxos_theme::LoadFonts();
        screen.Show();
    }

    std::string kernelText = "(export 445 absent)";
    if (void *text = xodk::console::system::FindKernelExport(445))
        kernelText = static_cast<const char *>(text);
    std::string kernelStock = xodk::console::system::FormatKernelVersion(xodk::console::system::GetKernelVersion());
    char titleImage[300] = {};
    if (!xodk::title::GetImagePath(titleImage, sizeof(titleImage)))
        snprintf(titleImage, sizeof(titleImage), "(unknown)");
    std::string titleDrive = storage::DescribeTitleDrive();

    probe::RawDisk disk;
    NTSTATUS openStatus = disk.Open();
    probe::IDENTIFY_INFO identify = disk.ReadIdentify();
    uint64_t diskSectors = disk.Sectors();

    std::vector<ARCHIVE_FILE> files;
    if (identify.Present && !identify.Raw.empty())
        SaveFile(files, "identify.bin", identify.Raw);

    SECTOR_STORE sectors(disk);
    probe::PARTINFO_TABLE table0 = {}, tableEnd8 = {}, tableLast = {};
    bool mbrValid = false;
    probe::MBR_ENTRY mbr[4] = {};
    probe::GPT_HEADER gptPrimary = {}, gptBackup = {};
    std::vector<START_CANDIDATE> candidates;
    std::vector<uint8_t> sector0;
    if (NT_SUCCESS(openStatus) && diskSectors >= 16) {
        AddPartitionTables(disk, sectors, diskSectors, candidates, files, table0, tableEnd8, tableLast, mbrValid, mbr, gptPrimary, gptBackup);
        sectors.Get(0, sector0);
        for (uint64_t lba : {1ULL, 2ULL, 3ULL}) {
            std::vector<uint8_t> sec;
            if (lba < diskSectors && sectors.Get(lba, sec))
                SaveFile(files, "sector_" + LbaText(lba) + ".bin", sec);
        }
        std::vector<uint8_t> sec;
        if (diskSectors >= 2 && sectors.Get(diskSectors - 2, sec))
            SaveFile(files, "sector_last_minus_1.bin", sec);
        AddFixedCandidates(candidates, diskSectors);
    }

    std::vector<probe::PARTITION_PROBE> partitions;
    probe::ProbeKernelPartitions(partitions);
    for (const auto &p : partitions) {
        if (p.Opened && NT_SUCCESS(p.ReadStatus) && p.FirstSector.size() >= 512)
            SaveFile(files, "kernel_partition_" + std::to_string(p.Number) + "_sector0.bin", p.FirstSector);
        if (p.Opened && NT_SUCCESS(p.InfoStatus) && p.LengthBytes >= 512 && !(p.StartBytes & 511) && !(p.LengthBytes & 511))
            AddLength(CandidateAt(candidates, p.StartBytes / 512, "kernel Partition" + std::to_string(p.Number)), p.LengthBytes / 512,
                      "kernel Partition" + std::to_string(p.Number));
    }

    std::vector<DRIVE_INFO> drives;
    std::string mountedResult, mountedLetters;
    CollectDrives(drives, mountedResult, mountedLetters);

    if (NT_SUCCESS(openStatus) && diskSectors >= 16) {
        for (auto &c : candidates)
            ProbeCandidate(disk, sectors, c, files);
    }
    LAYOUT_OBSERVATIONS layout = {};
    if (NT_SUCCESS(openStatus) && diskSectors >= 16)
        layout = ObserveLayout(sectors, diskSectors, sector0, mbr, mbrValid, gptPrimary, gptBackup);
    else
        layout.expected = std::string("disk not readable: ") + StatusText(openStatus);

    std::string report;
    SaveReport(report, disk, identify, drives, mountedResult, mountedLetters, partitions, sector0, table0, tableEnd8, tableLast, mbrValid, mbr,
               gptPrimary, gptBackup, layout, candidates, files, titleImage, titleDrive, kernelText, kernelStock);
    std::string saved = SaveReportArchive(report, files);
    std::string resultLine = saved.empty() ? std::string("Could not write ") + REPORT_FILE : "Saved " + saved;
    DbgPrint("disk report: %s\n", resultLine.c_str());

    if (haveScreen) {
        screen.Print("%s\n", resultLine.c_str());
        static_cast<void>(screen.WaitForButton({xodk::input::gamepad::Button::A}, {{oxos_theme::GamepadGlyph(xodk::input::gamepad::Button::A), "EXIT"}}));
        ui::Close();
        std::string caller = xodk::title::GetCallerPath();
        if (!caller.empty())
            xodk::title::ReturnToCaller();
        xodk::title::QuickReboot();
    }
    return 0;
}
