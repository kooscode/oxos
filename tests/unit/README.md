# Core runtime unit tests
GoogleTest tests of the kernel's core (memory manager, dispatcher, objects, RTL), its I/O manager and the hard disk's file system driver (FATX and exFAT, over
a disk held in memory, with the disk check), and of the shared code ([`../../shared/`](../../shared/README.md)), built from those very sources as a
32-bit Linux program (spec oxos_internal/11).

## Run
    tools/unit_tests.sh                          # build and run every test
    tools/unit_tests.sh -- --gtest_filter='Pool.*'
    tools/unit_tests.sh --coverage               # + llvm-cov report: build/tests/unit_cov/coverage.txt, coverage_html/
    OXOS_TEST_LOG=1 tools/unit_tests.sh          # also print the kernel log (XK_SERIAL) and the file system tests' power-cut reports
    OXOS_STRESS_SECONDS=120 tools/unit_tests.sh -- --gtest_filter='Stress.*'   # longer runs under async interrupts
    OXOS_KERNEL_OPT=-O2 tools/unit_tests.sh      # kernel sources at the console build's optimisation

Needs a 32-bit toolchain (clang, `g++-multilib`, `googletest` sources in `/usr/src/googletest`, make), or Docker (the script then builds from `Dockerfile`).
With `fsck.exfat` (exfatprogs) installed, the exFAT tests also give it every volume they check; without it they use their own check alone.

## Layout
| File | |
|---|---|
| `host/host.h` | the harness's API: the fake CPU, MMU and devices |
| `host/hostcpu.cpp` | fake CPU and MMU |
| `host/host_asm.S` | context switch and thread start-up |
| `host/boot.cpp` | kernel start-up, GoogleTest on a kernel thread |
| `host/stubs.cpp` | the few symbols outside the files under test |
| `host/checks.cpp` | page-database checker, thread helpers |
| `host/fake_disk.h`, `.cpp` | the fake hard disk: `\Device\Harddisk0` over a disk image in memory, with a log of every write |
| `host/fake_eeprom.cpp` | the console's EEPROM: 256 bytes behind the SMBus calls, with reads and writes that can be made to fail |
| `host/volume_check.h`, `.cpp` | what is on an exFAT or FATX volume of a disk image: files, leaks, damage (`CheckEXFATVolume`, `JudgeVolume`, ...) |
| `kernel_test.h` | `CheckPfnDatabase`, `EXPECT_BUGCHECK`, `Spawn`/`Join`, `SleepMs` |
| `hddfs_test.h`, `host/hddfs_test.cpp` | for the file system tests: files by path through the kernel's own calls, `CutPowerAtEveryWrite` |
| `test_*.cpp` | the tests |
| `Makefile` | the build (`make -C tests/unit`; `COVERAGE=1`, `KERNEL_OPT=-O2`, `BUILD=dir`) |
| `host/kernel_text.ld` | the kernel's code in its own section (async interrupts land only there) |

## Writing tests
- A test runs on a kernel thread at PASSIVE_LEVEL and may block, `Spawn` threads, raise IRQL and queue DPCs and APCs.
- Time moves only when every thread blocks, or with `host::AdvanceTime(ms)`; `host::RaiseIrq(n)` raises an interrupt.
- Leave the kernel as you found it: pages, pool, handles, queues.
- A page fault, bug check or deadlock ends the run, naming the test.

## File system tests (`test_hddfs_exfat.cpp`, `test_hddfs_fatx.cpp`)
- **The disk:** a `host::DiskImage` (sparse, any size) put in the drive with `host::InsertEXFATDisk` or `host::InsertFATXDisk`; the driver mounts it at the
  first open of `\Device\Harddisk0\PartitionN\...` and reads and writes it through device objects, as it does the IDE driver's. `host::EjectDisk` dismounts
  everything (and tells when a test left a file open). The exFAT fixture formats its disk with the kernel's formatter; the FATX one writes a header, a FAT and
  a root directory.
- **Files:** `NtCreateFile`, `NtWriteFile`, `NtSetInformationFile`, `NtDeleteFile`, ... on those paths (`hddfs_test.h` wraps them), so every request goes
  through the I/O manager and the driver's dispatch routines.
- **A power cut after every write:** `CutPowerAtEveryWrite(volume, effect, operation)` records the operation's writes, then checks the volume with none of
  them on the disk, with the first, the first two, and so on, and judges each state against the volume before the operation: `CLEAN`, `LEAK_ONLY` (clusters
  marked used that nothing names), `TWO_NAMES` (a renamed file under both names) or `DAMAGE` (`host/volume_check.h`). `effect` says what the operation may
  delete, rename or change; everything else must stay as it was.
- **Known defects** are written as expectations of today's state, through the `TODAY_...` constants at the top of each test file: each says what the state
  should be. Correcting the driver means changing the constant with it.
- **Writes that go astray:** `FindChangesOutside` compares each write with the disk before it and returns the bytes changed outside the places given; the
  fake disk also lists the requests it refused because they reached outside their device (`host::ListRefusedDiskRequests`).
- **Reports:** a failed expectation prints the operation's report: each write with its place on the volume (FAT, bitmap, a file's cluster) and the
  driver's functions and source lines that made it (through `llvm-addr2line` or `addr2line`), and each state's findings. `OXOS_TEST_LOG=1` prints every
  report.
