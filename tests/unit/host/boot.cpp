// Boot the kernel core in the host test process, then run the tests on a kernel thread.
#include "host.h"
#include "fake_disk.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <gtest/gtest.h>

#include <arch/arch.h>
#include <hardware/chipset/chipset.h>
#include <core/core.h>
#include <filesystems/filesystems.h>
#include <io/io.h>
#include <memory/memory.h>
#include <objects/objects.h>

using namespace xk; // the kernel's subsystems as memory::, objects::, ...

namespace host {
std::string CurrentTestName;

// What the 2BL leaves (kernel/boot/bl.cpp): its page directory at 0xF000 (identity and 0x80000000 large pages for 256 MB, the self-map, the GPU window, flash)
// and the kernel image at 0x10000 (here only its PE header, which the memory manager reads for the image extent).
static void Make2blState() {
    memset(Phys(0), 0, PHYS_SIZE);
    auto pd = (uint32_t *)Phys(0xF000);
    for (uint32_t i = 0; i < 0x40; i++) {
        pd[i] = (i << 22) | 0xE3;
        pd[0x200 + i] = (i << 22) | 0xE3;
    }
    pd[0x300] = 0xF000 | 0x63;
    for (uint32_t i = 0; i < 4; i++)
        pd[0x3F4 + i] = (0xFD000000 + (i << 22)) | 0xFB;
    pd[0x3FF] = 0xFFC00000 | 0xE3;

    uint8_t *image = Phys(0x10000);
    image[0] = 'M';
    image[1] = 'Z';
    *(uint32_t *)(image + 0x3C) = 0x80;
    uint8_t *nt = image + 0x80;
    memcpy(nt, "PE\0\0", 4);
    *(uint16_t *)(nt + 4) = 0x14C;  // i386
    *(uint16_t *)(nt + 6) = 1;      // sections
    *(uint16_t *)(nt + 20) = 0xE0;  // optional header size
    *(uint32_t *)(nt + 24 + 56) = 0x40000; // SizeOfImage: 256 KB, about the real kernel's
    uint8_t *section = nt + 24 + 0xE0;
    memcpy(section, ".text\0\0\0", 8);
    *(uint32_t *)(section + 8) = 0x30000;  // VirtualSize
    *(uint32_t *)(section + 12) = 0x1000;  // VirtualAddress
    Cr3 = 0xF000;
}

struct RunArgs {
    int (*body)(void *);
    void *context;
};

static void NTAPI TestThread(PVOID p) {
    auto a = (RunArgs *)p;
    int rc = a->body(a->context);
    fflush(stdout);
    fflush(stderr);
    exit(rc); // from the kernel thread: the idle loop never returns
}

int BootAndRun(int (*body)(void *), void *context) {
    Make2blState();
    core::InitializeProcessor();
    hardware::chipset::InitPic();
    hardware::chipset::InitPit();
    memory::InitMemoryManager(false);
    core::InitializeDpcs();
    core::InitializeTimers();
    core::InitializeScheduler(KiBootStack + KI_BOOT_STACK_SIZE, KiBootStack);
    objects::InitObjectManager();
    HalEnableSystemInterrupt(0, Latched); // the clock
    static RunArgs args;
    args = {body, context};
    if (!core::CreateSystemThread(TestThread, &args, 1u << 20, 8)) {
        fprintf(stderr, "host: cannot create the test thread\n");
        return 96;
    }
    KfLowerIrql(DISPATCH_LEVEL);
    core::IdleLoop();
}

} // namespace host

namespace {
// Resets the deadlock guard and names the test in the harness's own reports.
class HarnessListener : public testing::EmptyTestEventListener {
    void OnTestStart(const testing::TestInfo &info) override {
        host::IdleTicksThisTest = 0;
        host::CurrentTestName = std::string(info.test_suite_name()) + "." + info.name();
    }
};
} // namespace

// The test thread: the I/O manager, the file systems and the fake hard disk start here, at PASSIVE_LEVEL on a thread as in the kernel's own start-up (they
// wait on events), then the tests run.
static int RunTests(void *) {
    io::InitIoSystem();
    filesystems::InitFileSystems();
    host::InitFakeDisk();
    testing::UnitTest::GetInstance()->listeners().Append(new HarnessListener);
    return RUN_ALL_TESTS();
}

int main(int argc, char **argv) {
    testing::InitGoogleTest(&argc, argv);
    return host::BootAndRun(RunTests, nullptr);
}
