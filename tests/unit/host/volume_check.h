// Checks of the file system on a disk image (tests/unit/README.md), written from the formats alone (exFAT: spec/oxos_internal/07 §1; FATX:
// spec/stock/04 §6, spec/stock/04b), not from the driver under test: what files a volume holds, which clusters each names, what is marked used without an
// owner (a leak) and what is damaged. JudgeVolume then says what a power cut inside an operation left, given the volume before it.
#pragma once
#include "fake_disk.h"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace host {

// How bad a volume's state is, least first.
enum class VolumeState {
    CLEAN,
    LEAK_ONLY, // clusters marked used that nothing references: space is lost, no file is harmed
    TWO_NAMES, // the file an operation renames is there under its old and its new name, both entries whole and naming the same clusters
    DAMAGE,    // an entry naming a free cluster or one outside the volume, a cluster in two files, a chain shorter than the length, a broken entry set, or
               // a file that was there before the operation and is gone or changed though the operation was not to delete or change it
};
const char *VolumeStateName(VolumeState State);

// A file or folder found on a volume.
struct CheckedFile {
    bool Directory;
    uint64_t Size;                  // files: the length; exFAT folders: the directory's length; FATX folders: 0
    uint32_t FirstCluster;          // as its entry gives it
    std::vector<uint32_t> Clusters; // its clusters in file order, as far as they could be followed
    uint64_t DataHash;              // files: a hash of the data in those clusters, up to Size (its first 4 MB)
    uint64_t EntryOffset;           // where its entry is on the disk (bytes): the exFAT set's file entry, the FATX directory entry
    uint32_t EntryCount;            // exFAT: the entries of its set
};

// Two entries that name the same cluster.
struct SharedCluster {
    std::string First, Second; // their paths
    uint32_t Cluster;          // the first cluster found in both
    bool SameFile;             // both give the same first cluster and the same size: one file under two names
};

// What a check found on a volume.
struct VolumeCheck {
    bool Recognised = false;                  // the volume's boot sector and tables were found
    std::map<std::string, CheckedFile> Files; // by path from the volume's root ("\E\a.bin" on exFAT, "\a.bin" on FATX)
    std::vector<std::string> Leaks;           // clusters marked used that nothing names, a line each
    std::vector<std::string> Damage;          // damage other than shared clusters, a line each
    std::vector<SharedCluster> Shared;        // each pair of entries with a cluster in common
    std::map<uint32_t, std::string> Owners;   // what names each cluster that has an owner: a file's or folder's path, or one of the volume's own tables
};

// An exFAT volume's places on the disk (bytes from the disk's start) and sizes, from its boot sector and its root's bitmap entry.
struct EXFATGeometry {
    uint64_t VolumeOffset, FatOffset, HeapOffset, BitmapOffset;
    uint32_t ClusterBytes, ClusterCount, RootCluster, BitmapCluster, BitmapBytes;
    uint64_t ClusterOffset(uint32_t Cluster) const;
};
bool ReadEXFATGeometry(const DiskImage &Image, uint64_t StartSector, EXFATGeometry *Geometry);
// The checksum of an entry set of Bytes bytes (its bytes 2 and 3, where the checksum is stored, are left out).
uint16_t ComputeEXFATSetChecksum(const uint8_t *Set, size_t Bytes);

// A FATX volume's places on the disk (bytes from the disk's start) and sizes, from its header and the partition's length.
struct FATXGeometry {
    uint64_t VolumeOffset, FatOffset, DataOffset;
    uint32_t FatEntryBytes, ClusterBytes, ClusterCount, RootCluster;
    uint64_t ClusterOffset(uint32_t Cluster) const;
};
bool ReadFATXGeometry(const DiskImage &Image, uint64_t StartSector, uint64_t Sectors, FATXGeometry *Geometry);

// The exFAT volume that starts at disk sector StartSector, and the FATX volume in the partition of Sectors sectors there.
VolumeCheck CheckEXFATVolume(const DiskImage &Image, uint64_t StartSector);
VolumeCheck CheckFATXVolume(const DiskImage &Image, uint64_t StartSector, uint64_t Sectors);

// What an operation does to the files that were on the volume before it, by path: everything it does not name must stay as it was.
struct OperationEffect {
    std::set<std::string> Deletes;              // may be gone afterwards (a file deleted)
    std::map<std::string, std::string> Renames; // old path to new path: there under one of them, with the data it had; a file that was at the new
                                                // path (a rename with replace) stays there, with its own data or the renamed file's
    std::set<std::string> Changes;              // stays, but its size and data may differ (written, truncated, overwritten)
};

// What a volume's state amounts to.
struct Verdict {
    VolumeState State = VolumeState::CLEAN;
    std::vector<std::string> Findings; // what was found, a line each
};

// Judges Now, the volume as a power cut inside an operation left it, against Before, the volume before the operation.
Verdict JudgeVolume(const VolumeCheck &Before, const VolumeCheck &Now, const OperationEffect &Effect);

} // namespace host
