// The file system cache (kernel/src/filesystems/cache.cpp) around its waits, which drop its lock: a shrink waits for blocks in use and for reads under way, and
// a caller waits for a buffer when all are in use. A block has one copy whatever another thread does in that time, and an invalidation reaches it.
#include "kernel_test.h"

#include <filesystems/filesystems.h>
#include <io/io.h>

using namespace xk;
using namespace xk::filesystems;

namespace {

constexpr ULONG BLOCKS = 16;      // blocks of the test device
constexpr ULONG HELD_BLOCK = 15;  // a read of this one waits for ReleaseRead
UCHAR DeviceBlocks[BLOCKS];       // what each block of the device is filled with
KEVENT ReleaseRead;

// Reads fill the buffer with the block's byte; a write keeps the first byte written.
NTSTATUS NTAPI DeviceRequest(PDEVICE_OBJECT, PIRP Irp) {
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);
    auto block = (ULONG)(stack->Parameters.Read.ByteOffset.QuadPart >> PAGE_SHIFT);
    if (stack->MajorFunction == IRP_MJ_WRITE) {
        DeviceBlocks[block] = *(PUCHAR)Irp->UserBuffer;
    } else {
        if (block == HELD_BLOCK)
            KeWaitForSingleObject(&ReleaseRead, Executive, KernelMode, FALSE, nullptr);
        memset(Irp->UserBuffer, DeviceBlocks[block], stack->Parameters.Read.Length);
    }
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = stack->Parameters.Read.Length;
    IofCompleteRequest(Irp, 0);
    return STATUS_SUCCESS;
}

DRIVER_OBJECT DeviceDriver = {nullptr, nullptr, nullptr,
                              {DeviceRequest, DeviceRequest, DeviceRequest, DeviceRequest, DeviceRequest, DeviceRequest, DeviceRequest, DeviceRequest,
                               DeviceRequest, DeviceRequest, DeviceRequest, DeviceRequest, DeviceRequest, DeviceRequest}};

class FileCache : public testing::Test {
protected:
    void SetUp() override {
        KeInitializeEvent(&ReleaseRead, NotificationEvent, FALSE);
        for (ULONG i = 0; i < BLOCKS; i++)
            DeviceBlocks[i] = (UCHAR)(i + 1);
        ASSERT_EQ(IoCreateDevice(&DeviceDriver, 0, nullptr, 0x22 /* FILE_DEVICE_UNKNOWN */, FALSE, &Device), STATUS_SUCCESS);
        Device->Flags &= ~DO_DEVICE_INITIALIZING;
        Extension = {Device, {}, PAGE_SIZE};
        Extension.PartitionLength.QuadPart = BLOCKS * PAGE_SIZE;
        SizeBefore = FscGetCacheSize();
        ASSERT_EQ(FscSetCacheSize(0), STATUS_SUCCESS); // the cache starts empty, in a known order
        ASSERT_EQ(FscSetCacheSize(8), STATUS_SUCCESS);
    }

    void TearDown() override {
        InvalidateCacheDevice(&Extension);
        EXPECT_EQ(FscSetCacheSize(SizeBefore), STATUS_SUCCESS);
        IoDeleteDevice(Device);
    }

    PUCHAR MapBlock(ULONG Block, BOOLEAN Writable = FALSE) {
        PVOID data = nullptr;
        EXPECT_EQ(MapCacheBuffer(&Extension, (LONGLONG)Block << PAGE_SHIFT, Writable, &data), STATUS_SUCCESS);
        return (PUCHAR)data;
    }

    // The block's first byte as the cache gives it.
    UCHAR ReadBlock(ULONG Block) {
        PUCHAR data = MapBlock(Block);
        UCHAR value = *data;
        UnmapCacheBuffer(data);
        return value;
    }

    PDEVICE_OBJECT Device;
    FSCACHE_EXTENSION Extension;
    ULONG SizeBefore;
};

// A block written while a shrink waits for a read has one copy: the bytes written are what the cache gives afterwards.
TEST_F(FileCache, ShrinkWriteOnce) {
    for (ULONG block = 0; block < 8; block++)
        ReadBlock(block);
    for (ULONG block = 8; block--;) // the elements a shrink keeps (the first of the array) become the least recently used
        ReadBlock(block);
    PKTHREAD reader = Spawn([&] { ReadBlock(HELD_BLOCK); }); // takes block 7's place
    SleepMs(1);
    PKTHREAD shrinker = Spawn([&] { EXPECT_EQ(FscSetCacheSize(4), STATUS_SUCCESS); }); // empties 0 to 3, keeps 4 to 6, waits for the read
    SleepMs(1);

    PUCHAR data = MapBlock(5, TRUE);
    *data = 0x55;
    EXPECT_EQ(WriteCacheBuffer(&Extension, 5 << PAGE_SHIFT, PAGE_SIZE, data), STATUS_SUCCESS);
    EXPECT_EQ(DeviceBlocks[5], 0x55);

    KeSetEvent(&ReleaseRead, 0, FALSE);
    Join(reader);
    Join(shrinker);
    EXPECT_EQ(FscGetCacheSize(), 4u);
    EXPECT_EQ(ReadBlock(5), 0x55) << "an older copy of the block was left in the cache";
}

// A block invalidated while a shrink waits for a block in use is read from the device again.
TEST_F(FileCache, ShrinkInvalidate) {
    PUCHAR oldest = MapBlock(0);
    for (ULONG block = 1; block < 7; block++)
        ReadBlock(block);
    PUCHAR newest = MapBlock(7);
    PKTHREAD shrinker = Spawn([&] { EXPECT_EQ(FscSetCacheSize(1), STATUS_SUCCESS); }); // empties 1 to 6, waits for 0 or 7
    SleepMs(1);

    DeviceBlocks[0] = 0x66;
    InvalidateCacheRange(&Extension, 0, PAGE_SIZE);
    UnmapCacheBuffer(newest);
    Join(shrinker);
    UnmapCacheBuffer(oldest);
    EXPECT_EQ(ReadBlock(0), 0x66) << "the invalidation did not reach the block";
}

// Two threads that wait for a buffer for the same block get the same one: what the first writes, the second has.
TEST_F(FileCache, WaitersShareBlock) {
    ASSERT_EQ(FscSetCacheSize(2), STATUS_SUCCESS);
    PUCHAR a = MapBlock(0), b = MapBlock(1), first = nullptr, second = nullptr; // every buffer is in use
    PKTHREAD one = Spawn([&] { first = MapBlock(5, TRUE); });
    PKTHREAD two = Spawn([&] { second = MapBlock(5, TRUE); });
    SleepMs(1);
    UnmapCacheBuffer(a);
    UnmapCacheBuffer(b);
    Join(one);
    Join(two);

    first[0] = 0x55;
    EXPECT_EQ(WriteCacheBuffer(&Extension, 5 << PAGE_SHIFT, PAGE_SIZE, first), STATUS_SUCCESS);
    EXPECT_EQ(second[0], 0x55) << "the second thread has its own copy";
    second[1] = 0x77; // a change elsewhere in the block, written back whole
    EXPECT_EQ(WriteCacheBuffer(&Extension, 5 << PAGE_SHIFT, PAGE_SIZE, second), STATUS_SUCCESS);
    EXPECT_EQ(DeviceBlocks[5], 0x55) << "the first thread's write was undone on the device";
}

// The same for a block to be written whole (MapEmptyCacheBuffer) that another thread read in while the caller waited.
TEST_F(FileCache, EmptyWaiterShares) {
    ASSERT_EQ(FscSetCacheSize(2), STATUS_SUCCESS);
    PUCHAR a = MapBlock(0), b = MapBlock(1), read = nullptr;
    PVOID empty = nullptr;
    PKTHREAD one = Spawn([&] { read = MapBlock(5); });
    PKTHREAD two = Spawn([&] { EXPECT_EQ(MapEmptyCacheBuffer(&Extension, 5 << PAGE_SHIFT, &empty), STATUS_SUCCESS); });
    SleepMs(1);
    UnmapCacheBuffer(a);
    UnmapCacheBuffer(b);
    Join(one);
    Join(two);
    EXPECT_EQ(read, empty);
    UnmapCacheBuffer(read);
    UnmapCacheBuffer(empty);
}

} // namespace
