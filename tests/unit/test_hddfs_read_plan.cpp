// HDDFS file transfers (filesystems/hddfs/read_plan.h): how a run is cut into cache pieces and whole-sector disk commands, and the loop step the kernel runs
// on it (HDDFSTransferRun, with its page touching), over a fake disk, a fake block cache and fragmented files.
#include "kernel_test.h"

#include <filesystems/hddfs/read_plan.h>

#include <cstring>
#include <utility>
#include <vector>

using namespace xk::filesystems;

namespace {

constexpr ULONG SECTOR_SIZE = 512, BLOCK_SIZE = 4096, CLUSTER_SIZE = 16384, DISK_SIZE = 4u << 20, CLUSTERS = DISK_SIZE / CLUSTER_SIZE;
constexpr ULONG MASK = SECTOR_SIZE - 1;

HDDFS_PLAN PlanRead(ULONG disk, ULONG run, bool directBuffer = true) {
    return HDDFSPlanRun(disk, run, MASK, BLOCK_SIZE, directBuffer, false);
}

} // namespace

// --- The plan

// A sector-aligned run goes straight to the disk in one command.
TEST(HddfsReadPlan, AlignedDirect) {
    HDDFS_PLAN plan = PlanRead(0x10000, 0x8000);
    EXPECT_EQ(plan.Kind, HDDFS_PIECE_DIRECT);
    EXPECT_EQ(plan.Length, 0x8000u);
}

// An aligned start with a partial tail sends the whole sectors first, then the tail through the cache.
TEST(HddfsReadPlan, AlignedPartialTail) {
    HDDFS_PLAN plan = PlanRead(0x10000, 0x8000 + 100);
    EXPECT_EQ(plan.Kind, HDDFS_PIECE_MIDDLE);
    EXPECT_EQ(plan.Length, 0x8000u);
    EXPECT_EQ(PlanRead(0x18000, 100).Kind, HDDFS_PIECE_CACHE);
}

// An unaligned start takes the bytes up to the next sector boundary through the cache first.
TEST(HddfsReadPlan, UnalignedHead) {
    HDDFS_PLAN plan = PlanRead(0x10000 + 100, 40000);
    EXPECT_EQ(plan.Kind, HDDFS_PIECE_HEAD);
    EXPECT_EQ(plan.Length, 412u);
}

// Reads with less than one cache block of whole sectors stay in the cache.
TEST(HddfsReadPlan, ShortStaysCached) {
    EXPECT_EQ(PlanRead(0x10000 + 100, 3000).Kind, HDDFS_PIECE_CACHE);
    EXPECT_EQ(PlanRead(0x10000, 3000).Kind, HDDFS_PIECE_CACHE);
    EXPECT_EQ(PlanRead(0x10000 + 100, 412 + 4095).Kind, HDDFS_PIECE_CACHE);
    EXPECT_EQ(PlanRead(0x10000 + 100, 412 + 4096).Kind, HDDFS_PIECE_HEAD);
    EXPECT_EQ(PlanRead(0x10000 + 100, 50).Kind, HDDFS_PIECE_CACHE);
}

// Writes and indirect buffers keep the existing alignment rules.
TEST(HddfsReadPlan, WritesAndIndirect) {
    EXPECT_EQ(HDDFSPlanRun(0x10000, 0x8000 + 100, MASK, BLOCK_SIZE, true, true).Kind, HDDFS_PIECE_CACHE);
    EXPECT_EQ(HDDFSPlanRun(0x10000 + 100, 40000, MASK, BLOCK_SIZE, true, true).Kind, HDDFS_PIECE_CACHE);
    EXPECT_EQ(HDDFSPlanRun(0x10000, 0x8000, MASK, BLOCK_SIZE, true, true).Kind, HDDFS_PIECE_DIRECT);
    EXPECT_EQ(PlanRead(0x10000, 0x8000, false).Kind, HDDFS_PIECE_CACHE);
    EXPECT_EQ(PlanRead(0x10000, 0x8000 + 100, false).Kind, HDDFS_PIECE_CACHE);
    EXPECT_EQ(PlanRead(0x10000 + 100, 40000, false).Kind, HDDFS_PIECE_CACHE);
}

// Repeated planning steps cover any start offset and length exactly with aligned direct pieces.
TEST(HddfsReadPlan, ExactCoverage) {
    for (ULONG start = 0; start < 1024; start += 37) {
        for (ULONG run = 1; run < 70000; run += 997) {
            ULONG position = 0;
            while (position < run) {
                ULONG disk = 0x20000 + start + position;
                HDDFS_PLAN plan = PlanRead(disk, run - position);
                ASSERT_GT(plan.Length, 0u);
                ASSERT_LE(plan.Length, run - position);
                if (plan.Kind == HDDFS_PIECE_MIDDLE || plan.Kind == HDDFS_PIECE_DIRECT) {
                    EXPECT_EQ(disk & MASK, 0u);
                    EXPECT_EQ(plan.Length & MASK, 0u);
                }
                ULONG step = plan.Length;
                if (plan.Kind == HDDFS_PIECE_CACHE && step > BLOCK_SIZE - (disk & (BLOCK_SIZE - 1)))
                    step = BLOCK_SIZE - (disk & (BLOCK_SIZE - 1));
                position += step;
            }
            EXPECT_EQ(position, run);
        }
    }
}

// --- The loop step over a fake disk

namespace {

struct TestFile {
    std::vector<ULONG> Clusters;
    ULONG Size;
};

class FakeVolume {
public:
    static constexpr ULONG BLOCK = BLOCK_SIZE;

    FakeVolume() : Disk(DISK_SIZE), CacheLoaded(DISK_SIZE / BLOCK_SIZE) {
        ULONG seed = 12345;
        for (UCHAR &byte : Disk) {
            seed = seed * 1103515245u + 12345u;
            byte = (UCHAR)(seed >> 16);
        }
    }

    void TouchByte(PUCHAR address) {
        Touches++;
        if (Touching)
            Commit(address, 1);
    }

    NTSTATUS Direct(bool, LONGLONG disk, PUCHAR buffer, ULONG bytes) {
        if (!Committed(buffer, bytes)) {
            DirectRefused++;
            return (NTSTATUS)0xC0000001; // STATUS_UNSUCCESSFUL
        }
        ReadSectors((ULONG)disk, buffer, bytes, false);
        return STATUS_SUCCESS;
    }

    NTSTATUS Cache(bool, LONGLONG disk, PUCHAR buffer, ULONG bytes) {
        ULONG block = (ULONG)disk & ~(BLOCK_SIZE - 1);
        EXPECT_LE((ULONG)disk - block + bytes, BLOCK_SIZE);
        if (!CacheLoaded[block / BLOCK_SIZE]) {
            CacheData.resize(DISK_SIZE);
            ReadSectors(block, &CacheData[block], BLOCK_SIZE, true);
            CacheLoaded[block / BLOCK_SIZE] = true;
        }
        Commit(buffer, bytes);
        memcpy(buffer, &CacheData[disk], bytes);
        return STATUS_SUCCESS;
    }

    void Begin(const std::vector<std::pair<ULONG, ULONG>> &allowed, const UCHAR *buffer, ULONG bytes, bool committed) {
        Allowed = allowed;
        Commands = 0;
        CacheLoaded.assign(CacheLoaded.size(), false);
        PageBase = (ULONG_PTR)buffer & ~(ULONG_PTR)0xFFF;
        PageCommitted.assign((((ULONG_PTR)buffer + bytes - PageBase) >> 12) + 1, committed);
    }

    std::vector<UCHAR> Disk;
    ULONG Commands = 0, Touches = 0, DirectRefused = 0;
    bool Touching = true;

private:
    void ReadSectors(ULONG disk, PUCHAR to, ULONG bytes, bool cacheBlock) {
        EXPECT_EQ(disk % SECTOR_SIZE, 0u);
        EXPECT_EQ(bytes % SECTOR_SIZE, 0u);
        EXPECT_LE(disk + bytes, DISK_SIZE);
        bool inside = cacheBlock;
        for (const auto &range : Allowed)
            inside |= disk >= range.first && disk + bytes <= range.second;
        EXPECT_TRUE(inside);
        memcpy(to, &Disk[disk], bytes);
        Commands++;
    }

    void Commit(const UCHAR *buffer, ULONG bytes) {
        for (ULONG_PTR page = (ULONG_PTR)buffer & ~(ULONG_PTR)0xFFF; bytes && page < (ULONG_PTR)buffer + bytes; page += 0x1000)
            PageCommitted[(page - PageBase) >> 12] = true;
    }

    bool Committed(const UCHAR *buffer, ULONG bytes) {
        for (ULONG_PTR page = (ULONG_PTR)buffer & ~(ULONG_PTR)0xFFF; page < (ULONG_PTR)buffer + bytes; page += 0x1000) {
            if (!PageCommitted[(page - PageBase) >> 12])
                return false;
        }
        return true;
    }

    std::vector<UCHAR> CacheData;
    std::vector<bool> CacheLoaded;
    std::vector<std::pair<ULONG, ULONG>> Allowed;
    ULONG_PTR PageBase = 0;
    std::vector<bool> PageCommitted;
};

NTSTATUS ReadFile(FakeVolume &volume, const TestFile &file, ULONG offset, PUCHAR buffer, ULONG length, bool throughCache) {
    while (length) {
        ULONG within = offset & (CLUSTER_SIZE - 1), index = offset / CLUSTER_SIZE;
        if (index >= file.Clusters.size())
            return (NTSTATUS)0xC0000011; // STATUS_END_OF_FILE
        ULONG run = CLUSTER_SIZE - within, last = index;
        while (run < length && last + 1 < file.Clusters.size() && file.Clusters[last + 1] == file.Clusters[last] + 1) {
            last++;
            run += CLUSTER_SIZE;
        }
        if (run > length)
            run = length;
        ULONG used;
        NTSTATUS status = HDDFSTransferRun(volume, (LONGLONG)file.Clusters[index] * CLUSTER_SIZE + within, run, buffer, throughCache, false, MASK, used);
        if (!NT_SUCCESS(status))
            return status;
        offset += used;
        buffer += used;
        length -= used;
    }
    return STATUS_SUCCESS;
}

} // namespace

// Random reads across fragmented files return exact bytes without touching outside the buffer.
TEST(HddfsReadPlan, FragmentedReads) {
    FakeVolume volume;
    ULONG seed = 99;
    auto random = [&]() {
        seed = seed * 1103515245u + 12345u;
        return (seed >> 8) & 0xFFFFFF;
    };
    std::vector<UCHAR> raw(70 * CLUSTER_SIZE + 64), expected(70 * CLUSTER_SIZE);
    ULONG reads = 0;
    for (int fileNumber = 0; fileNumber < 300; fileNumber++) {
        TestFile file;
        ULONG count = 1 + random() % 40;
        file.Size = (count - 1) * CLUSTER_SIZE + 1 + random() % CLUSTER_SIZE;
        if (fileNumber % 7 == 0)
            file.Size = count * CLUSTER_SIZE;
        ULONG cluster = random() % (CLUSTERS - 50);
        for (ULONG i = 0; i < count; i++) {
            cluster = random() % 4 == 0 ? random() % CLUSTERS : (cluster + 1) % CLUSTERS;
            file.Clusters.push_back(cluster);
        }
        for (ULONG i = 0; i < file.Size; i++)
            expected[i] = volume.Disk[(ULONG)file.Clusters[i / CLUSTER_SIZE] * CLUSTER_SIZE + i % CLUSTER_SIZE];
        for (int k = 0; k < 40; k++) {
            ULONG offset = random() % file.Size, length = file.Size - offset;
            if (k % 5 != 0)
                length = 1 + random() % (length < 100000 ? length : 100000);
            if (k % 11 == 0) {
                offset = file.Size - 1 - random() % (file.Size < 600 ? file.Size : 600);
                length = file.Size - offset;
            }
            ULONG misalign = random() % 8;
            bool throughCache = random() % 4 == 0, committed = random() % 3 != 0;
            std::vector<std::pair<ULONG, ULONG>> allowed;
            for (ULONG i = offset / CLUSTER_SIZE; i <= (offset + length - 1) / CLUSTER_SIZE; i++) {
                ULONG low = i == offset / CLUSTER_SIZE ? offset % CLUSTER_SIZE : 0;
                ULONG high = i == (offset + length - 1) / CLUSTER_SIZE ? (offset + length - 1) % CLUSTER_SIZE + 1 : CLUSTER_SIZE;
                ULONG from = file.Clusters[i] * CLUSTER_SIZE + low, to = file.Clusters[i] * CLUSTER_SIZE + high;
                if (!allowed.empty() && allowed.back().second == from)
                    allowed.back().second = to;
                else
                    allowed.push_back({from, to});
            }
            PUCHAR buffer = &raw[misalign];
            memset(raw.data(), 0xEE, length + 16);
            volume.Begin(allowed, buffer, length, committed);
            NTSTATUS status = ReadFile(volume, file, offset, buffer, length, throughCache);
            if (committed)
                ASSERT_TRUE(NT_SUCCESS(status));
            if (!NT_SUCCESS(status))
                continue;
            ASSERT_EQ(memcmp(buffer, &expected[offset], length), 0);
            for (ULONG i = 0; i < misalign; i++)
                ASSERT_EQ(raw[i], 0xEE);
            for (ULONG i = misalign + length; i < length + 16; i++)
                ASSERT_EQ(raw[i], 0xEE);
            reads++;
        }
    }
    EXPECT_GT(reads, 1000u);
    EXPECT_GT(volume.Touches, 0u);
}

// A split read into reserved pages succeeds because the middle piece touches each page before DMA.
TEST(HddfsReadPlan, TouchesReservedPages) {
    FakeVolume volume;
    TestFile file;
    file.Size = 40000;
    file.Clusters = {10, 11, 12};
    std::vector<UCHAR> raw(file.Size + 16);
    PUCHAR buffer = (PUCHAR)(((ULONG_PTR)raw.data() + 3) & ~(ULONG_PTR)3);
    volume.Begin({{10 * CLUSTER_SIZE, 13 * CLUSTER_SIZE}}, buffer, 39000, false);
    ASSERT_TRUE(NT_SUCCESS(ReadFile(volume, file, 100, buffer, 39000, false)));
    EXPECT_GT(volume.Touches, 0u);
    EXPECT_EQ(volume.DirectRefused, 0u);
    EXPECT_EQ(memcmp(buffer, &volume.Disk[10 * CLUSTER_SIZE + 100], 39000), 0);
}

// Without page touching, a direct middle piece into reserved pages is refused.
TEST(HddfsReadPlan, UntouchedReservedFails) {
    FakeVolume volume;
    volume.Touching = false;
    TestFile file;
    file.Size = 40000;
    file.Clusters = {10, 11, 12};
    std::vector<UCHAR> raw(file.Size + 16);
    PUCHAR buffer = (PUCHAR)(((ULONG_PTR)raw.data() + 3) & ~(ULONG_PTR)3);
    volume.Begin({{10 * CLUSTER_SIZE, 13 * CLUSTER_SIZE}}, buffer, 39000, false);
    EXPECT_TRUE(!NT_SUCCESS(ReadFile(volume, file, 100, buffer, 39000, false)));
    EXPECT_GT(volume.DirectRefused, 0u);
}

// An unaligned 39 KB read uses 3 commands (head, direct middle, tail) instead of 10 cached 4 KB reads.
TEST(HddfsReadPlan, ThreeCommands) {
    FakeVolume volume;
    TestFile file;
    file.Size = 3 * CLUSTER_SIZE;
    file.Clusters = {20, 21, 22};
    std::vector<UCHAR> raw(file.Size + 16);
    PUCHAR buffer = (PUCHAR)(((ULONG_PTR)raw.data() + 3) & ~(ULONG_PTR)3);
    volume.Begin({{20 * CLUSTER_SIZE, 23 * CLUSTER_SIZE}}, buffer, 39000, true);
    ASSERT_TRUE(NT_SUCCESS(ReadFile(volume, file, 100, buffer, 39000, false)));
    EXPECT_EQ(volume.Commands, 3u);
}
