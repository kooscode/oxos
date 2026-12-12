// Stress under asynchronous interrupts: the clock interrupt lands on any kernel instruction (as the PIT does on a console), while threads hammer the pool,
// system memory, contiguous memory (page moves), thread creation and waits, and check every byte they wrote. Races that synchronous delivery never exposes show
// up here as corruption, a kernel page fault, a bug check or a deadlock. OXOS_STRESS_SECONDS sets the length (default 5 s of real time).
#include "kernel_test.h"

#include <atomic>
#include <cstdlib>
#include <ctime>

using namespace xk; // the kernel's subsystems as storage::, memory::, ...

namespace {
std::atomic<bool> Stop;
std::atomic<unsigned long> Rounds, Errors, ShortThreads;

uint32_t Next(uint32_t &x) {
    x = x * 1664525 + 1013904223;
    return x >> 8;
}

void Fill(uint32_t *p, size_t words, uint32_t seed) {
    for (size_t i = 0; i < words; i++)
        p[i] = seed ^ (uint32_t)(i * 0x9E3779B9u);
}

bool Check(const uint32_t *p, size_t words, uint32_t seed) {
    for (size_t i = 0; i < words; i++) {
        if (p[i] != (seed ^ (uint32_t)(i * 0x9E3779B9u))) {
            Errors++;
            return false;
        }
    }
    return true;
}

void Load(unsigned id, unsigned loads) {
    uint32_t x = id * 7919 + 1;
    void *blocks[64] = {};
    size_t sizes[64] = {};
    while (!Stop) {
        if (loads & 1) {
            for (int k = 0; k < 64; k++) {
                unsigned i = Next(x) % 64;
                if (blocks[i]) {
                    Check((uint32_t *)blocks[i], sizes[i] / 4, (uint32_t)(uintptr_t)blocks[i]);
                    ExFreePool(blocks[i]);
                }
                sizes[i] = (4 + Next(x) % (Next(x) % 4 ? 1000 : 9000)) & ~3u;
                blocks[i] = ExAllocatePoolWithTag(sizes[i], 'srtS');
                if (blocks[i])
                    Fill((uint32_t *)blocks[i], sizes[i] / 4, (uint32_t)(uintptr_t)blocks[i]);
            }
        }
        if (loads & 2) {
            ULONG bytes = (1 + Next(x) % 16) * PAGE_SIZE;
            if (auto s = (uint32_t *)MmAllocateSystemMemory(bytes, PAGE_READWRITE)) {
                Fill(s, bytes / 4, bytes);
                Check(s, bytes / 4, bytes);
                MmFreeSystemMemory(s, bytes);
            }
        }
        if (loads & 4) {
            ULONG bytes = (1 + Next(x) % 32) * PAGE_SIZE;
            if (auto c = (uint32_t *)MmAllocateContiguousMemory(bytes)) {
                Fill(c, bytes / 4, 0xC0C0 ^ bytes);
                Check(c, bytes / 4, 0xC0C0 ^ bytes);
                MmFreeContiguousMemory(c);
            }
        }
        if ((loads & 8) && Next(x) % 8 == 0)
            Join(Spawn([] { ShortThreads++; }));
        if (Next(x) % 4 == 0)
            SleepMs(Next(x) % 3);
        Rounds++;
    }
    for (void *b : blocks) {
        if (b)
            ExFreePool(b);
    }
}

void RunStress(unsigned loads, const char *what) {
    const char *env = getenv("OXOS_STRESS_SECONDS");
    double seconds = env && *env ? atof(env) : 5;
    Stop = false;
    Rounds = Errors = ShortThreads = 0;
    ULONG available = memory::AvailablePages, blocks = memory::PoolBlocks;
    uint64_t delivered = host::AsyncDelivered, pended = host::AsyncPended, restarts = host::SListPopRestarts;
    PKTHREAD a = Spawn([=] { Load(1, loads); }, 8), b = Spawn([=] { Load(2, loads); }, 8);
    host::SetAsyncInterrupts(50);
    timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    do {
        host::IdleTicksThisTest = 0; // the deadlock guard counts idle time; this loop is the proof of progress
        SleepMs(10);
        clock_gettime(CLOCK_MONOTONIC, &t);
    } while ((t.tv_sec - t0.tv_sec) + (t.tv_nsec - t0.tv_nsec) / 1e9 < seconds);
    Stop = true;
    Join(a);
    Join(b);
    host::SetAsyncInterrupts(0);
    printf("  [%s] %lu rounds, %lu short threads; clock interrupts at a kernel instruction %llu, left pending %llu; S-list pops started over %llu\n", what,
           Rounds.load(), ShortThreads.load(), (unsigned long long)(host::AsyncDelivered - delivered), (unsigned long long)(host::AsyncPended - pended),
           (unsigned long long)(host::SListPopRestarts - restarts));
    EXPECT_EQ(Errors.load(), 0u) << "memory written by the load came back different";
    EXPECT_GT(Rounds.load(), 0u);
    EXPECT_GT(host::AsyncDelivered - delivered, 0u) << "no interrupt landed inside kernel code";
    EXPECT_EQ(memory::PoolBlocks, blocks);
    if (!(loads & 1)) // the pool keeps up to two freed blocks per small size (lookaside), and so their pages
        EXPECT_EQ(memory::AvailablePages, available);
    else
        EXPECT_GE(memory::AvailablePages + 16, available);
    EXPECT_EQ(CheckPfnDatabase(), "");
}
} // namespace

// A thread suspended while it is inside a virtual-memory call must not keep the address-space lock: the suspension waits until the call is over (the lock is
// held inside a critical region, which holds a suspension off). Without that the suspender's own virtual-memory call below never returns: a deadlock, which the
// harness reports.
TEST(Stress, SuspendInVmCall) {
    Stop = false;
    std::atomic<unsigned long> calls{0};
    PKTHREAD worker = Spawn([&] {
        while (!Stop) {
            PVOID base = nullptr;
            SIZE_T size = 0x10000;
            if (NT_SUCCESS(NtAllocateVirtualMemory(&base, 0, &size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))) {
                size = 0;
                NtFreeVirtualMemory(&base, &size, MEM_RELEASE);
            }
            calls++;
        }
    }, 8);
    host::SetAsyncInterrupts(50);
    for (int round = 0; round < 400; round++) {
        host::IdleTicksThisTest = 0;
        SleepMs(1);
        KeSuspendThread(worker);
        MEMORY_BASIC_INFORMATION info;
        NtQueryVirtualMemory((PVOID)0x10000, &info); // takes the lock the worker may be inside
        KeResumeThread(worker);
    }
    Stop = true;
    Join(worker);
    host::SetAsyncInterrupts(0);
    EXPECT_GT(calls.load(), 0u);
}

// The pool under asynchronous interrupts.
TEST(Stress, Pool) {
    RunStress(1, "pool");
}

// System memory under asynchronous interrupts.
TEST(Stress, SystemMemory) {
    RunStress(2, "system memory");
}

// Contiguous memory under asynchronous interrupts.
TEST(Stress, ContiguousMemory) {
    RunStress(4, "contiguous memory");
}

// Threads under asynchronous interrupts.
TEST(Stress, Threads) {
    RunStress(8, "threads");
}

// Everything at once under asynchronous interrupts.
TEST(Stress, Everything) {
    RunStress(15, "everything");
}
