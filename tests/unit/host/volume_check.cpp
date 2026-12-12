// The volume checks (volume_check.h): an exFAT volume's and a FATX volume's files, clusters, leaks and damage read from a disk image, and the verdict on what
// an operation's first writes left.
#include "volume_check.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace host {

const char *VolumeStateName(VolumeState State) {
    switch (State) {
    case VolumeState::CLEAN:
        return "clean";
    case VolumeState::LEAK_ONLY:
        return "leak only";
    case VolumeState::TWO_NAMES:
        return "two names";
    default:
        return "damage";
    }
}

// --- Shared by both formats

namespace {

constexpr uint64_t HASHED_BYTES = 4u << 20; // of a file's data: enough for the test files, and a damaged length of gigabytes is not read through
constexpr unsigned MAX_DEPTH = 40;          // folders inside folders: deeper is a loop

uint16_t Get16(const uint8_t *p) {
    uint16_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

uint32_t Get32(const uint8_t *p) {
    uint32_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

uint64_t Get64(const uint8_t *p) {
    uint64_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

// A name's character as the checks' paths and findings show it: printable ASCII (what the tests' names are made of), '?' for anything else, so that
// bytes read as a name where no name was written still print.
char MakePrintable(unsigned character) {
    return character >= 0x20 && character <= 0x7E ? (char)character : '?';
}

// "cluster 9", "clusters 9-13, 20": the clusters in order, runs joined.
std::string DescribeClusters(std::vector<uint32_t> clusters) {
    std::sort(clusters.begin(), clusters.end());
    clusters.erase(std::unique(clusters.begin(), clusters.end()), clusters.end());
    std::string text = clusters.size() == 1 ? "cluster " : "clusters ";
    for (size_t i = 0; i < clusters.size();) {
        size_t end = i;
        while (end + 1 < clusters.size() && clusters[end + 1] == clusters[end] + 1)
            end++;
        if (i)
            text += ", ";
        text += std::to_string(clusters[i]);
        if (end > i)
            text += "-" + std::to_string(clusters[end]);
        i = end + 1;
    }
    return text;
}

// A hash (FNV-1a) of the first Size bytes held in Clusters, at most HASHED_BYTES of them. Geometry gives the volume's cluster size and places.
template <typename GEOMETRY> uint64_t HashData(const DiskImage &image, const GEOMETRY &geometry, const std::vector<uint32_t> &clusters, uint64_t size) {
    uint64_t hash = 0xCBF29CE484222325ull, left = std::min(size, HASHED_BYTES);
    std::vector<uint8_t> data(geometry.ClusterBytes);
    for (size_t i = 0; i < clusters.size() && left; i++) {
        size_t run = (size_t)std::min<uint64_t>(left, geometry.ClusterBytes);
        image.Read(geometry.ClusterOffset(clusters[i]), data.data(), run);
        for (size_t k = 0; k < run; k++)
            hash = (hash ^ data[k]) * 0x100000001B3ull;
        left -= run;
    }
    return hash;
}

// Which entry names each cluster of a volume, and the pairs of entries that name the same one.
class ClusterOwners {
  public:
    ClusterOwners(uint32_t firstCluster, uint32_t clusterCount) : FirstCluster(firstCluster), OwnerOf(clusterCount, NOBODY) {}

    // A new owner: a file's or folder's entry (its first cluster and size tell one file under two names from two files), or one of the volume's own tables.
    int Add(const std::string &name, bool isFile, uint32_t firstCluster, uint64_t size) {
        Owners.push_back({name, isFile, firstCluster, size});
        return (int)Owners.size() - 1;
    }

    // The owner names the cluster (one inside the volume).
    void Claim(int owner, uint32_t cluster) {
        int &current = OwnerOf[cluster - FirstCluster];
        if (current == NOBODY)
            current = owner;
        else if (current != owner)
            Pairs.emplace(std::make_pair(current, owner), cluster);
    }

    bool IsOwned(uint32_t cluster) const {
        return OwnerOf[cluster - FirstCluster] != NOBODY;
    }

    bool IsOwnedBy(int owner, uint32_t cluster) const {
        return OwnerOf[cluster - FirstCluster] == owner;
    }

    // The pairs of owners of one cluster, and each cluster's (first) owner.
    void Report(VolumeCheck &out) const {
        for (const auto &[pair, cluster] : Pairs) {
            const Owner &a = Owners[pair.first], &b = Owners[pair.second];
            out.Shared.push_back({a.Name, b.Name, cluster, a.IsFile && b.IsFile && a.FirstCluster == b.FirstCluster && a.Size == b.Size});
        }
        for (size_t i = 0; i < OwnerOf.size(); i++) {
            if (OwnerOf[i] != NOBODY)
                out.Owners[FirstCluster + (uint32_t)i] = Owners[OwnerOf[i]].Name;
        }
    }

  private:
    static constexpr int NOBODY = -1; // in OwnerOf: a cluster nothing names
    // Something that names clusters: a file's or folder's path, or one of the volume's own tables; for a file or folder, what its entry gives.
    struct Owner {
        std::string Name;
        bool IsFile;
        uint32_t FirstCluster;
        uint64_t Size;
    };
    uint32_t FirstCluster;                         // the number of the volume's first cluster
    std::vector<int> OwnerOf;                      // per cluster: an index into Owners, or NOBODY
    std::vector<Owner> Owners;                     // everything that names clusters
    std::map<std::pair<int, int>, uint32_t> Pairs; // two owners of one cluster, with the first cluster found in both
};

} // namespace

// --- exFAT

uint64_t EXFATGeometry::ClusterOffset(uint32_t Cluster) const {
    return HeapOffset + (uint64_t)(Cluster - 2) * ClusterBytes;
}

uint16_t ComputeEXFATSetChecksum(const uint8_t *Set, size_t Bytes) {
    uint16_t sum = 0;
    for (size_t i = 0; i < Bytes; i++) {
        if (i != 2 && i != 3)
            sum = (uint16_t)(((sum >> 1) | (sum << 15)) + Set[i]);
    }
    return sum;
}

namespace {

// Directory entry types: the end of a directory, the bit of an entry in use, the root's allocation bitmap and up-case table entries, and the three entries
// of a file's set.
constexpr uint8_t EXFAT_END = 0x00, EXFAT_IN_USE = 0x80, EXFAT_BITMAP = 0x81, EXFAT_UPCASE = 0x82, EXFAT_FILE = 0x85, EXFAT_STREAM = 0xC0, EXFAT_NAME = 0xC1;
constexpr uint32_t EXFAT_END_OF_CHAIN = 0xFFFFFFF8; // FAT values from here up end a chain
constexpr uint8_t STREAM_NO_FAT_CHAIN = 0x02;       // the stream entry's flag: the clusters are consecutive, the FAT is not used
constexpr uint16_t ATTRIBUTE_DIRECTORY = 0x10;

// The boot sector's fields, when they describe a volume that fits the disk; the bitmap's place is filled in from the root directory.
bool ReadEXFATBootSector(const DiskImage &image, uint64_t startSector, EXFATGeometry *g) {
    std::vector<uint8_t> boot = image.Bytes(startSector * DISK_SECTOR_SIZE, DISK_SECTOR_SIZE);
    if (memcmp(&boot[3], "EXFAT   ", 8) != 0 || Get16(&boot[510]) != 0xAA55 || boot[108] != 9 || boot[109] > 16)
        return false;
    g->VolumeOffset = startSector * DISK_SECTOR_SIZE;
    g->FatOffset = g->VolumeOffset + (uint64_t)Get32(&boot[80]) * DISK_SECTOR_SIZE;
    g->HeapOffset = g->VolumeOffset + (uint64_t)Get32(&boot[88]) * DISK_SECTOR_SIZE;
    g->ClusterCount = Get32(&boot[92]);
    g->RootCluster = Get32(&boot[96]);
    g->ClusterBytes = DISK_SECTOR_SIZE << boot[109];
    g->BitmapOffset = 0;
    g->BitmapCluster = 0;
    g->BitmapBytes = 0;
    return g->ClusterCount != 0 && g->HeapOffset + (uint64_t)g->ClusterCount * g->ClusterBytes <= image.Sectors() * DISK_SECTOR_SIZE &&
           g->RootCluster >= 2 && g->RootCluster - 2 < g->ClusterCount;
}

class EXFATChecker {
  public:
    EXFATChecker(const DiskImage &image, const EXFATGeometry &geometry, VolumeCheck &out)
        : Image(image), G(geometry), Out(out), Owners(2, geometry.ClusterCount) {}

    void Run() {
        // The root directory: its chain runs to the end-of-chain mark (it has no entry set, so no length).
        int root = Owners.Add("the root directory", false, G.RootCluster, 0);
        std::vector<uint32_t> rootClusters;
        uint32_t cluster = G.RootCluster;
        while (IsValid(cluster) && rootClusters.size() < G.ClusterCount) {
            rootClusters.push_back(cluster);
            cluster = Fat(cluster);
        }
        if (cluster < EXFAT_END_OF_CHAIN)
            Out.Damage.push_back("the root directory's chain does not end: " + std::to_string(cluster) + " follows " + DescribeClusters(rootClusters));
        // The allocation bitmap, from its entry in the root.
        std::vector<uint8_t> entries = ReadClusters(rootClusters, (uint64_t)rootClusters.size() * G.ClusterBytes);
        uint32_t upcaseCluster = 0;
        uint64_t upcaseBytes = 0;
        for (size_t at = 0; at + 32 <= entries.size() && entries[at] != EXFAT_END; at += 32) {
            if (entries[at] == EXFAT_BITMAP && !G.BitmapCluster) {
                G.BitmapCluster = Get32(&entries[at + 20]);
                G.BitmapBytes = (uint32_t)Get64(&entries[at + 24]);
            } else if (entries[at] == EXFAT_UPCASE) {
                upcaseCluster = Get32(&entries[at + 20]);
                upcaseBytes = Get64(&entries[at + 24]);
            }
        }
        uint32_t bitmapClusters = (G.BitmapBytes + G.ClusterBytes - 1) / G.ClusterBytes;
        if (!IsValid(G.BitmapCluster) || G.BitmapBytes < (G.ClusterCount + 7) / 8 || G.BitmapCluster - 2 + bitmapClusters > G.ClusterCount) {
            Out.Damage.push_back("the root directory names no usable allocation bitmap");
            return;
        }
        G.BitmapOffset = G.ClusterOffset(G.BitmapCluster);
        Bitmap = Image.Bytes(G.BitmapOffset, (G.ClusterCount + 7) / 8);
        Out.Recognised = true;
        for (uint32_t c : rootClusters)
            Claim(root, "the root directory", c);
        int bitmap = Owners.Add("the allocation bitmap", false, G.BitmapCluster, 0);
        for (uint32_t i = 0; i < bitmapClusters; i++)
            Claim(bitmap, "the allocation bitmap", G.BitmapCluster + i);
        if (upcaseCluster)
            FollowAllocation("the up-case table", Owners.Add("the up-case table", false, upcaseCluster, 0), upcaseCluster, upcaseBytes, false);

        WalkDirectory("", rootClusters, (uint64_t)rootClusters.size() * G.ClusterBytes, 0);

        std::vector<uint32_t> leaked;
        for (uint32_t c = 2; c < G.ClusterCount + 2; c++) {
            if (IsUsed(c) && !Owners.IsOwned(c))
                leaked.push_back(c);
        }
        if (!leaked.empty()) {
            Out.Leaks.push_back(DescribeClusters(leaked) + (leaked.size() == 1 ? " is marked used and belongs" : " are marked used and belong") +
                                " to nothing (" + std::to_string(leaked.size()) + ")");
        }
        Owners.Report(Out);
    }

    const EXFATGeometry &Geometry() const {
        return G;
    }

  private:
    bool IsValid(uint32_t cluster) const {
        return cluster >= 2 && cluster - 2 < G.ClusterCount;
    }

    bool IsUsed(uint32_t cluster) const {
        return Bitmap[(cluster - 2) / 8] >> ((cluster - 2) & 7) & 1;
    }

    uint32_t Fat(uint32_t cluster) const {
        uint8_t entry[4];
        Image.Read(G.FatOffset + (uint64_t)cluster * 4, entry, sizeof(entry));
        return Get32(entry);
    }

    // The owner names the cluster; one the bitmap has free is damage.
    void Claim(int owner, const std::string &what, uint32_t cluster) {
        if (!IsUsed(cluster))
            Out.Damage.push_back(what + " is in cluster " + std::to_string(cluster) + ", which the allocation bitmap has free");
        Owners.Claim(owner, cluster);
    }

    // The clusters that hold Length bytes from cluster First: consecutive ones, or the FAT's chain as far as the length needs it (what the FAT says after
    // that means nothing). What is wrong with them is recorded as damage.
    std::vector<uint32_t> FollowAllocation(const std::string &what, int owner, uint32_t first, uint64_t length, bool consecutive) {
        std::vector<uint32_t> clusters, freeOnes;
        uint64_t needed = (length + G.ClusterBytes - 1) / G.ClusterBytes;
        if (needed > G.ClusterCount) {
            Out.Damage.push_back(what + " has a length of " + std::to_string(length) + " bytes, more than the cluster heap holds");
            needed = G.ClusterCount;
        }
        uint32_t cluster = first;
        for (uint64_t i = 0; i < needed; i++) {
            if (!IsValid(cluster)) {
                if (consecutive || i == 0) {
                    Out.Damage.push_back(what + " names cluster " + std::to_string(cluster) + ", outside the cluster heap (clusters 2 to " +
                                         std::to_string(G.ClusterCount + 1) + ")");
                } else {
                    Out.Damage.push_back(what + " needs " + std::to_string(needed) + " clusters for its length, and its chain ends after " +
                                         std::to_string(i));
                }
                break;
            }
            if (Owners.IsOwnedBy(owner, cluster)) {
                Out.Damage.push_back(what + " has a chain that comes back to cluster " + std::to_string(cluster));
                break;
            }
            if (!IsUsed(cluster))
                freeOnes.push_back(cluster);
            Owners.Claim(owner, cluster);
            clusters.push_back(cluster);
            cluster = consecutive ? cluster + 1 : Fat(cluster);
        }
        if (!freeOnes.empty())
            Out.Damage.push_back(what + " names " + DescribeClusters(freeOnes) + ", which the allocation bitmap has free");
        return clusters;
    }

    std::vector<uint8_t> ReadClusters(const std::vector<uint32_t> &clusters, uint64_t length) const {
        std::vector<uint8_t> data((size_t)std::min<uint64_t>(length, (uint64_t)clusters.size() * G.ClusterBytes));
        for (size_t at = 0; at < data.size(); at += G.ClusterBytes)
            Image.Read(G.ClusterOffset(clusters[at / G.ClusterBytes]), &data[at], std::min<size_t>(G.ClusterBytes, data.size() - at));
        return data;
    }

    // Every entry set of the directory at Path (its Length bytes in Clusters), and the folders below it.
    void WalkDirectory(const std::string &path, const std::vector<uint32_t> &clusters, uint64_t length, unsigned depth) {
        std::string where = path.empty() ? "the root directory" : path;
        if (depth > MAX_DEPTH) {
            Out.Damage.push_back(where + " is more than " + std::to_string(MAX_DEPTH) + " folders deep");
            return;
        }
        std::vector<uint8_t> data = ReadClusters(clusters, length);
        size_t slots = data.size() / 32;
        for (size_t slot = 0; slot < slots; slot++) {
            const uint8_t *e = &data[slot * 32];
            if (e[0] == EXFAT_END)
                break;
            if (!(e[0] & EXFAT_IN_USE))
                continue;
            if (e[0] == EXFAT_STREAM || e[0] == EXFAT_NAME) {
                Out.Damage.push_back("slot " + std::to_string(slot) + " of " + where + " is a stream or name entry that belongs to no file entry");
                continue;
            }
            if (e[0] != EXFAT_FILE)
                continue; // the bitmap's, the up-case table's and the label's entries, and other primary entries
            size_t count = 1u + e[1], nameLength = slot + 1 < slots ? e[32 + 3] : 0;
            bool whole = count >= 3 && slot + count <= slots && e[32] == EXFAT_STREAM && nameLength >= 1 && 2 + (nameLength + 14) / 15 <= count;
            for (size_t k = 2; whole && k < count; k++)
                whole = e[k * 32] == EXFAT_NAME;
            if (!whole) {
                Out.Damage.push_back("the entry set at slot " + std::to_string(slot) + " of " + where + " is not whole");
                while (slot + 1 < slots && (data[(slot + 1) * 32] == EXFAT_STREAM || data[(slot + 1) * 32] == EXFAT_NAME))
                    slot++; // its own stream and name entries
                continue;
            }
            std::string name;
            for (size_t i = 0; i < nameLength; i++) {
                name += MakePrintable(Get16(e + (2 + i / 15) * 32 + 2 + 2 * (i % 15)));
            }
            std::string file = path + "\\" + name, what = "the entry set of " + file;
            const uint8_t *stream = e + 32;
            bool directory = Get16(e + 4) & ATTRIBUTE_DIRECTORY;
            uint32_t first = Get32(stream + 20);
            uint64_t valid = Get64(stream + 8), size = Get64(stream + 24);
            if (ComputeEXFATSetChecksum(e, count * 32) != Get16(e + 2))
                Out.Damage.push_back(what + " has a wrong checksum");
            if (valid > size)
                Out.Damage.push_back(what + " has a valid data length above its data length");
            CheckedFile found = {directory, size, first, {}, 0, G.ClusterOffset(clusters[slot * 32 / G.ClusterBytes]) + slot * 32 % G.ClusterBytes,
                                 (uint32_t)count};
            int owner = Owners.Add(file, true, first, size);
            if (!first && size) {
                Out.Damage.push_back(what + " has a length of " + std::to_string(size) + " bytes and no first cluster");
            } else if (first && !size) {
                Out.Damage.push_back(what + " names first cluster " + std::to_string(first) + " and has no length");
                if (IsValid(first))
                    Owners.Claim(owner, first);
            } else if (first) {
                found.Clusters = FollowAllocation(what, owner, first, size, stream[1] & STREAM_NO_FAT_CHAIN);
            }
            if (Out.Files.count(file)) {
                Out.Damage.push_back(where + " holds two entry sets named " + name);
            } else {
                if (!directory)
                    found.DataHash = HashData(Image, G, found.Clusters, size);
                Out.Files[file] = found;
                if (directory)
                    WalkDirectory(file, found.Clusters, size, depth + 1);
            }
            slot += count - 1;
        }
    }

    const DiskImage &Image;      // the disk
    EXFATGeometry G;             // the volume's places and sizes
    VolumeCheck &Out;            // what is found
    ClusterOwners Owners;        // who names each cluster
    std::vector<uint8_t> Bitmap; // the allocation bitmap: bit (cluster - 2) set for a cluster in use
};

} // namespace

bool ReadEXFATGeometry(const DiskImage &Image, uint64_t StartSector, EXFATGeometry *Geometry) {
    VolumeCheck check;
    if (!ReadEXFATBootSector(Image, StartSector, Geometry))
        return false;
    EXFATChecker checker(Image, *Geometry, check);
    checker.Run();
    *Geometry = checker.Geometry();
    return check.Recognised;
}

VolumeCheck CheckEXFATVolume(const DiskImage &Image, uint64_t StartSector) {
    VolumeCheck check;
    EXFATGeometry geometry;
    if (!ReadEXFATBootSector(Image, StartSector, &geometry)) {
        check.Damage.push_back("no exFAT boot sector at sector " + std::to_string(StartSector));
        return check;
    }
    EXFATChecker(Image, geometry, check).Run();
    return check;
}

// --- FATX

uint64_t FATXGeometry::ClusterOffset(uint32_t Cluster) const {
    return DataOffset + (uint64_t)(Cluster - 1) * ClusterBytes;
}

bool ReadFATXGeometry(const DiskImage &Image, uint64_t StartSector, uint64_t Sectors, FATXGeometry *Geometry) {
    constexpr uint64_t RESERVED = 0x1000; // the header's 4 KB; the FAT follows, rounded up to 4 KB, then the clusters
    std::vector<uint8_t> header = Image.Bytes(StartSector * DISK_SECTOR_SIZE, 16);
    uint64_t length = Sectors * DISK_SECTOR_SIZE;
    uint32_t sectorsPerCluster = Get32(&header[8]);
    if (memcmp(&header[0], "FATX", 4) != 0 || !sectorsPerCluster || (sectorsPerCluster & (sectorsPerCluster - 1)))
        return false;
    FATXGeometry &g = *Geometry;
    g.VolumeOffset = StartSector * DISK_SECTOR_SIZE;
    g.ClusterBytes = sectorsPerCluster * DISK_SECTOR_SIZE;
    uint64_t entries = length / g.ClusterBytes + 1;
    g.FatEntryBytes = entries < 0xFFF0 ? 2 : 4;
    uint64_t fatBytes = (entries * g.FatEntryBytes + 0xFFF) & ~0xFFFull;
    if (RESERVED + fatBytes >= length)
        return false;
    g.FatOffset = g.VolumeOffset + RESERVED;
    g.DataOffset = g.FatOffset + fatBytes;
    g.ClusterCount = (uint32_t)((length - RESERVED - fatBytes) / g.ClusterBytes);
    g.RootCluster = Get32(&header[12]);
    return g.RootCluster >= 1 && g.RootCluster <= g.ClusterCount;
}

namespace {

constexpr uint32_t FATX_FREE = 0, FATX_BAD = 0xFFFFFFF7, FATX_END_OF_CHAIN = 0xFFFFFFF8; // FAT values (16-bit ones widened); from the last up: a chain's end
constexpr uint8_t FATX_NAME_END = 0x00, FATX_NAME_END2 = 0xFF, FATX_NAME_DELETED = 0xE5, FATX_NAME_MAX = 42;

class FATXChecker {
  public:
    FATXChecker(const DiskImage &image, const FATXGeometry &geometry, VolumeCheck &out)
        : Image(image), G(geometry), Out(out), Owners(1, geometry.ClusterCount) {}

    void Run() {
        Out.Recognised = true;
        std::vector<uint32_t> root = Chain("the root directory", Owners.Add("the root directory", false, G.RootCluster, 0), G.RootCluster);
        WalkDirectory("", root, 0);
        std::vector<uint32_t> leaked;
        for (uint32_t c = 1; c <= G.ClusterCount; c++) {
            uint32_t value = Fat(c);
            if (value != FATX_FREE && value != FATX_BAD && !Owners.IsOwned(c))
                leaked.push_back(c);
        }
        if (!leaked.empty()) {
            Out.Leaks.push_back(DescribeClusters(leaked) + (leaked.size() == 1 ? " is marked used and belongs" : " are marked used and belong") +
                                " to nothing (" + std::to_string(leaked.size()) + ")");
        }
        Owners.Report(Out);
    }

  private:
    bool IsValid(uint32_t cluster) const {
        return cluster >= 1 && cluster <= G.ClusterCount;
    }

    // A cluster's FAT entry; the 16-bit FAT's special values are widened to the 32-bit ones.
    uint32_t Fat(uint32_t cluster) const {
        uint8_t entry[4] = {};
        Image.Read(G.FatOffset + (uint64_t)cluster * G.FatEntryBytes, entry, G.FatEntryBytes);
        uint32_t value = Get32(entry);
        return G.FatEntryBytes == 2 && value >= 0xFFF0 ? value | 0xFFFF0000 : value;
    }

    // The chain from cluster First to its end-of-chain mark. A cluster the FAT has free, one outside the volume and a loop are damage, and end it.
    std::vector<uint32_t> Chain(const std::string &what, int owner, uint32_t first) {
        std::vector<uint32_t> clusters;
        for (uint32_t cluster = first;;) {
            if (!IsValid(cluster)) {
                Out.Damage.push_back(what + " reaches cluster " + std::to_string(cluster) + ", outside the volume (clusters 1 to " +
                                     std::to_string(G.ClusterCount) + ")");
                break;
            }
            uint32_t next = Fat(cluster);
            if (next == FATX_FREE) {
                Out.Damage.push_back(what + " reaches cluster " + std::to_string(cluster) + ", which the FAT has free");
                break;
            }
            if (clusters.size() >= G.ClusterCount) {
                Out.Damage.push_back(what + " loops");
                break;
            }
            Owners.Claim(owner, cluster);
            clusters.push_back(cluster);
            if (next >= FATX_END_OF_CHAIN)
                break;
            cluster = next;
        }
        return clusters;
    }

    // Every entry of the directory at Path (in Clusters), and the folders below it.
    void WalkDirectory(const std::string &path, const std::vector<uint32_t> &clusters, unsigned depth) {
        if (depth > MAX_DEPTH) {
            Out.Damage.push_back(path + " is more than " + std::to_string(MAX_DEPTH) + " folders deep");
            return;
        }
        std::vector<uint8_t> data(G.ClusterBytes);
        for (size_t index = 0; index < clusters.size(); index++) {
            Image.Read(G.ClusterOffset(clusters[index]), data.data(), data.size());
            for (size_t at = 0; at + 64 <= data.size(); at += 64) {
                const uint8_t *e = &data[at];
                if (e[0] == FATX_NAME_END || e[0] == FATX_NAME_END2)
                    return;
                if (e[0] == FATX_NAME_DELETED || e[0] > FATX_NAME_MAX)
                    continue;
                std::string name;
                for (size_t i = 0; i < e[0]; i++)
                    name += MakePrintable(e[2 + i]);
                std::string file = path + "\\" + name, what = "the entry of " + file;
                bool directory = e[1] & 0x10;
                uint32_t first = Get32(e + 0x2C), size = directory ? 0 : Get32(e + 0x30);
                CheckedFile found = {directory, size, first, {}, 0, G.ClusterOffset(clusters[index]) + at, 1};
                int owner = Owners.Add(file, true, first, size);
                uint64_t needed = ((uint64_t)size + G.ClusterBytes - 1) / G.ClusterBytes;
                if (first)
                    found.Clusters = Chain("the chain of " + file, owner, first);
                else if (size || directory)
                    Out.Damage.push_back(what + (directory ? " is a folder without a first cluster" : " has a size and no first cluster"));
                if (first && found.Clusters.size() < needed) {
                    Out.Damage.push_back(what + " needs " + std::to_string(needed) + " clusters for its size, and its chain holds " +
                                         std::to_string(found.Clusters.size()));
                }
                if (Out.Files.count(file)) {
                    Out.Damage.push_back((path.empty() ? "the root directory" : path) + " holds two entries named " + name);
                    continue;
                }
                if (!directory)
                    found.DataHash = HashData(Image, G, found.Clusters, size);
                Out.Files[file] = found;
                if (directory)
                    WalkDirectory(file, found.Clusters, depth + 1);
            }
        }
    }

    const DiskImage &Image; // the disk
    FATXGeometry G;         // the volume's places and sizes
    VolumeCheck &Out;       // what is found
    ClusterOwners Owners;   // who names each cluster
};

} // namespace

VolumeCheck CheckFATXVolume(const DiskImage &Image, uint64_t StartSector, uint64_t Sectors) {
    VolumeCheck check;
    FATXGeometry geometry;
    if (!ReadFATXGeometry(Image, StartSector, Sectors, &geometry)) {
        check.Damage.push_back("no FATX volume at sector " + std::to_string(StartSector));
        return check;
    }
    FATXChecker(Image, geometry, check).Run();
    return check;
}

// --- The verdict

namespace {

// Path is in Paths, or inside a folder that is.
bool IsCovered(const std::set<std::string> &paths, const std::string &path) {
    for (const std::string &covered : paths) {
        if (path == covered || (path.size() > covered.size() && path.compare(0, covered.size(), covered) == 0 && path[covered.size()] == '\\'))
            return true;
    }
    return false;
}

// Where a rename puts Path (the file renamed, or one inside a folder renamed); empty when none does.
std::string FindRenamedPath(const std::map<std::string, std::string> &renames, const std::string &path) {
    for (const auto &[from, to] : renames) {
        if (path == from)
            return to;
        if (path.size() > from.size() && path.compare(0, from.size(), from) == 0 && path[from.size()] == '\\')
            return to + path.substr(from.size());
    }
    return "";
}

bool IsSameFile(const CheckedFile &a, const CheckedFile &b) {
    return a.Directory == b.Directory && (a.Directory || (a.Size == b.Size && a.DataHash == b.DataHash));
}

// Path is where a rename with replace puts a file, and Now is that file as it was before the operation.
bool IsReplacedBy(const VolumeCheck &before, const std::map<std::string, std::string> &renames, const std::string &path, const CheckedFile &now) {
    for (const auto &[from, to] : renames) {
        auto renamed = before.Files.find(from);
        if (to == path && renamed != before.Files.end() && IsSameFile(now, renamed->second))
            return true;
    }
    return false;
}

} // namespace

Verdict JudgeVolume(const VolumeCheck &Before, const VolumeCheck &Now, const OperationEffect &Effect) {
    constexpr size_t MAX_FINDINGS = 12; // lines kept: a directory read from a cluster of old data gives hundreds that say the same
    Verdict verdict;
    size_t findings = 0;
    auto add = [&](VolumeState state, const std::string &text) {
        verdict.State = std::max(verdict.State, state);
        if (++findings <= MAX_FINDINGS)
            verdict.Findings.push_back(std::string(VolumeStateName(state)) + ": " + text);
    };
    for (const std::string &damage : Now.Damage)
        add(VolumeState::DAMAGE, damage);
    for (const SharedCluster &shared : Now.Shared) {
        auto renamed = Effect.Renames.find(shared.First);
        auto renamedBack = Effect.Renames.find(shared.Second);
        bool twoNames = shared.SameFile && ((renamed != Effect.Renames.end() && renamed->second == shared.Second) ||
                                            (renamedBack != Effect.Renames.end() && renamedBack->second == shared.First));
        add(twoNames ? VolumeState::TWO_NAMES : VolumeState::DAMAGE,
            "cluster " + std::to_string(shared.Cluster) + " is in " + shared.First + " and in " + shared.Second +
                (twoNames ? ": the renamed file under both its names" : ""));
    }
    for (const std::string &leak : Now.Leaks)
        add(VolumeState::LEAK_ONLY, leak);
    // Every file and folder that was there before the operation: still there (under its new name if the operation renames it) and unchanged, unless the
    // operation deletes or changes it.
    for (const auto &[path, was] : Before.Files) {
        std::string renamed = FindRenamedPath(Effect.Renames, path);
        auto here = Now.Files.find(path), there = renamed.empty() ? Now.Files.end() : Now.Files.find(renamed);
        bool deleted = IsCovered(Effect.Deletes, path);
        if (here == Now.Files.end() && there == Now.Files.end()) {
            if (!deleted)
                add(VolumeState::DAMAGE, path + " was there before the operation and is gone");
            continue;
        }
        if (deleted || IsCovered(Effect.Changes, path))
            continue;
        if ((here != Now.Files.end() && IsSameFile(here->second, was)) || (there != Now.Files.end() && IsSameFile(there->second, was)))
            continue;
        if (here != Now.Files.end() && IsReplacedBy(Before, Effect.Renames, path, here->second))
            continue;
        const auto &now = here != Now.Files.end() ? *here : *there;
        if (now.second.Directory != was.Directory) {
            add(VolumeState::DAMAGE, now.first + " is no longer a " + (was.Directory ? "folder" : "file"));
        } else if (now.second.Size != was.Size) {
            add(VolumeState::DAMAGE, now.first + " has " + std::to_string(now.second.Size) + " bytes; before the operation " + path + " had " +
                                         std::to_string(was.Size));
        } else {
            add(VolumeState::DAMAGE, now.first + " no longer holds the data " + path + " had before the operation");
        }
    }
    if (findings > MAX_FINDINGS)
        verdict.Findings.push_back("and " + std::to_string(findings - MAX_FINDINGS) + " more findings");
    return verdict;
}

} // namespace host
