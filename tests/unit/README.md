# Core runtime unit tests
GoogleTest tests of the kernel's core (memory manager, dispatcher, objects, RTL), built from the kernel's own sources as a 32-bit Linux program (spec
oxos_internal/11).

## Run
    tools/unit_tests.sh                          # build and run every test
    tools/unit_tests.sh -- --gtest_filter='Pool.*'
    tools/unit_tests.sh --coverage               # + llvm-cov report: build/tests/unit_cov/coverage.txt, coverage_html/
    OXOS_TEST_LOG=1 tools/unit_tests.sh          # also print the kernel log (XK_SERIAL)
    OXOS_STRESS_SECONDS=120 tools/unit_tests.sh -- --gtest_filter='Stress.*'   # longer runs under async interrupts
    OXOS_KERNEL_OPT=-O2 tools/unit_tests.sh      # kernel sources at the console build's optimisation

Needs a 32-bit toolchain (clang, `g++-multilib`, `googletest` sources in `/usr/src/googletest`, make), or Docker (the script then builds from `Dockerfile`).

## Layout
| File | |
|---|---|
| `host/hostcpu.cpp` | fake CPU and MMU |
| `host/host_asm.S` | context switch and thread start-up |
| `host/boot.cpp` | kernel start-up, GoogleTest on a kernel thread |
| `host/stubs.cpp` | the few symbols outside the files under test |
| `host/checks.cpp` | page-database checker, thread helpers |
| `kernel_test.h` | `CheckPfnDatabase`, `EXPECT_BUGCHECK`, `Spawn`/`Join`, `SleepMs` |
| `test_*.cpp` | the tests |
| `Makefile` | the build (`make -C tests/unit`; `COVERAGE=1`, `KERNEL_OPT=-O2`, `BUILD=dir`) |
| `host/kernel_text.ld` | the kernel's code in its own section (async interrupts land only there) |

## Writing tests
- A test runs on a kernel thread at PASSIVE_LEVEL and may block, `Spawn` threads, raise IRQL and queue DPCs and APCs.
- Time moves only when every thread blocks, or with `host::AdvanceTime(ms)`; `host::RaiseIrq(n)` raises an interrupt.
- Leave the kernel as you found it: pages, pool, handles, queues.
- A page fault, bug check or deadlock ends the run, naming the test.
