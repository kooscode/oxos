// The fake hard disk of the host unit tests (tests/unit/README.md): a disk held in memory that the kernel sees as \Device\Harddisk0, in place of the IDE
// driver's (kernel/src/hardware/ide/hard_disk.cpp). The file system driver reads and writes it with the requests it sends the real disk devices; every write
// is recorded in order, so a test can rebuild the disk as a power cut after any of them would have left it.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace host {

constexpr uint32_t DISK_SECTOR_SIZE = 512;

// One write request as it reached the disk: Count sectors from disk sector Sector. Callers are the return addresses of the calls that led to it, the nearest
// first: llvm-addr2line on the test binary names the driver's lines that made the write.
struct DiskWrite {
    uint64_t Sector;
    uint32_t Count;
    std::vector<uint8_t> Data;
    std::vector<uintptr_t> Callers;
};

// A request the disk refused because it reached outside its device (the IDE driver refuses these too): the device's first disk sector and length, and the
// byte range asked for, from the device's start.
struct RefusedRequest {
    bool Write;
    uint64_t DeviceSector, DeviceSectors;
    int64_t Offset;
    uint32_t Length;
};

// A disk's content. Sparse: only the 4 KB pieces that were written are kept and the rest reads as zeros, so a disk of any size costs what is on it. A copy is
// the disk as it is now: the starting point of a power-cut replay.
class DiskImage {
  public:
    explicit DiskImage(uint64_t Sectors);
    uint64_t Sectors() const;
    // Bytes at a byte offset from the disk's start.
    void Read(uint64_t Offset, void *Data, size_t Length) const;
    void Write(uint64_t Offset, const void *Data, size_t Length);
    std::vector<uint8_t> Bytes(uint64_t Offset, size_t Length) const;
    void Apply(const DiskWrite &Write);
    // The sectors First to First + Count - 1 as a new file (sparse); false when the file cannot be written.
    bool Save(const std::string &Path, uint64_t First, uint64_t Count) const;

  private:
    static constexpr uint32_t PIECE_SIZE = 4096;
    uint64_t SectorCount;                            // the disk's length
    std::map<uint64_t, std::vector<uint8_t>> Pieces; // the pieces written, by piece number (byte offset / PIECE_SIZE)
};

// Start-up (boot.cpp): \Device\Harddisk0, with no disk in it.
void InitFakeDisk();

// Puts Image in the drive as a FATX disk with one partition, \Device\Harddisk0\Partition<Number>: Sectors sectors from disk sector Start. The image must stay
// until EjectDisk.
void InsertFATXDisk(DiskImage *Image, uint32_t Number, uint64_t Start, uint64_t Sectors);
// Puts Image in the drive as an exFAT disk whose volume is Sectors sectors from disk sector Start: \Device\Harddisk0\Partition1 to Partition6 are the
// volume's folders E, C, X, Y, Z and F, as the IDE driver names them.
void InsertEXFATDisk(DiskImage *Image, uint64_t Start, uint64_t Sectors);
// Takes the disk out: its volumes are dismounted and their cached blocks forgotten, so the next disk is read from its own sectors. Returns the number of
// volumes that still had files open (a test that leaves a handle open).
uint32_t EjectDisk();

// The write log: every write from StartDiskLog on, in the order the disk got them; StopDiskLog returns them and stops recording.
void StartDiskLog();
std::vector<DiskWrite> StopDiskLog();
// The requests refused since the disk was inserted.
const std::vector<RefusedRequest> &ListRefusedDiskRequests();

} // namespace host
