# Host unit tests for the OXOS core runtime (README.md in this folder). The kernel's core sources are built as a 32-bit Linux program; privileged instructions
# fault and are emulated by the harness (host/hostcpu.cpp), and a fake MMU maps the kernel's virtual addresses onto a 64 MB "physical RAM" the way a TLB would.
#
#   make                      build $(BUILD)/oxos_unit_tests (tools/unit_tests.sh builds and runs it)
#   make COVERAGE=1           kernel sources instrumented for llvm-cov (own build directory)
#   make KERNEL_OPT=-O2       kernel sources at the console build's optimisation (own build directory)
#   make clean                remove this configuration's build directory
#
# Needs a 32-bit (multilib) clang toolchain and GoogleTest's sources in $(GTEST_SRC) (Debian/Ubuntu: googletest).

CXX        ?= clang++
CC         ?= clang
AR         ?= ar
GTEST_SRC  ?= /usr/src/googletest/googletest
COVERAGE   ?= 0
KERNEL_OPT ?=
KERNEL     := ../../kernel
BUILD      ?= ../../build/tests/unit$(if $(filter 1,$(COVERAGE)),-cov)$(if $(KERNEL_OPT),-opt$(subst -,,$(subst =,,$(KERNEL_OPT))))

# Everything: 32-bit, not position independent (the binary sits at 0x08048000, above the kernel's low window, host/hostcpu.cpp; host_asm.S addresses KiPcr
# directly). -mstackrealign: kernel threads start on stacks laid out by the kernel, not 16-byte aligned as the i386 Linux ABI assumes; functions that need the
# alignment (SSE spills in the tests and libraries) realign their own frames.
M32      := -m32 -march=pentium3
COMMON   := $(M32) -g -O1 -fno-omit-frame-pointer -fno-pic -fno-pie -mstackrealign -MMD -MP
DEFINES  := -DXK_HOST_TEST=1 -DXK_BOOT_SELFTEST=0 -DXK_DEBUG_SERIAL=1 -DXK_TRACE_IMPORTS=0 \
            -DXK_RETAIL_MEDIA_POLICY=0
COVFLAGS := $(if $(filter 1,$(COVERAGE)),-fprofile-instr-generate -fcoverage-mapping)

# Under test: the kernel's own sources, unchanged apart from XK_HOST_TEST hooks: the core runtime, the disk formatter, and the I/O manager with the file
# system cache and the hard disk's file system driver (over the fake disk, host/fake_disk.cpp).
KERNEL_SOURCES := \
    src/core/async_calls.cpp src/core/bugcheck.cpp src/core/clock.cpp src/core/processor.cpp src/core/deferred_calls.cpp src/core/event.cpp \
    src/core/interrupts.cpp src/core/float_state.cpp src/core/queue.cpp src/core/scheduler.cpp src/core/system_threads.cpp \
    src/core/thread.cpp src/core/timer.cpp src/core/wait.cpp \
    src/memory/init.cpp src/memory/memory.cpp src/memory/pool.cpp src/memory/virtual.cpp \
    src/objects/object_manager.cpp src/objects/handle_objects.cpp \
    src/runtime/c_library.cpp src/runtime/c_library_extensions.cpp src/runtime/memory.cpp src/runtime/runtime.cpp src/runtime/sprintf.cpp \
    src/runtime/status.cpp src/runtime/string.cpp src/runtime/sync.cpp src/runtime/time.cpp \
    src/hardware/chipset/interrupts_timers.cpp src/hardware/chipset/port_io.cpp src/hardware/chipset/eeprom.cpp \
    src/user_interface/error_screen_text.cpp src/crypto/crypto.cpp src/crypto/public_key.cpp \
    src/storage/disk_format.cpp modules/disk_formatter.cpp modules/format_exfat.cpp modules/status_errors.cpp modules/disk_check.cpp \
    src/io/device.cpp src/io/file.cpp src/io/io_requests.cpp \
    src/filesystems/cache.cpp src/filesystems/mount.cpp src/filesystems/raw.cpp src/filesystems/name_pattern.cpp \
    src/filesystems/hddfs/dispatch.cpp src/filesystems/hddfs/directory_exfat.cpp src/filesystems/hddfs/directory_fatx.cpp \
    src/filesystems/hddfs/open_files.cpp src/filesystems/hddfs/volume.cpp src/filesystems/hddfs/volume_exfat.cpp \
    src/filesystems/hddfs/volume_fatx.cpp \
    src/toasts/toast_queue.cpp src/debugger/debug_port.cpp modules/extension_parser.cpp
# The code shared with the apps and tools (shared/README.md), built as the kernel builds it (OXOS_KERNEL: the kernel's C library).
SHARED         := ../../shared
SDK_INCLUDES   := -I../../sdk/include -I../../sdk/src # oxos_sdk.h: the types the kernel shares with extensions (as the kernel's build)
SHARED_SOURCES := graphics/vector_renderer.cpp ini_file/ini_file.cpp ini_file/title_patcher_ini.cpp ini_file/extensions_ini.cpp \
                  ini_file/launch_redirect_ini.cpp ini_file/settings_ini.cpp x86_access/x86_access.cpp \
                  screen_capture/screen_capture.cpp disk_udma/udma_tests.cpp
# -Wno-unknown-pragmas: #pragma code_seg, which puts boot-only code in its own section of the console's kernel, means nothing to this target.
KERNEL_FLAGS := -std=gnu++23 $(COMMON) $(DEFINES) -I$(KERNEL)/src $(KERNEL_OPT) -mno-sse -mno-mmx \
                -ffreestanding -fno-exceptions -fno-rtti -fno-builtin -fno-stack-protector -fno-threadsafe-statics \
                -Wall -Wextra -Wno-unused-parameter -Wno-unknown-pragmas $(COVFLAGS) -I$(SHARED) $(SDK_INCLUDES) -DOXOS_KERNEL

# The harness and the tests (host C++: exceptions, RTTI, the C++ library).
TEST_SOURCES := host/hostcpu.cpp host/boot.cpp host/stubs.cpp host/checks.cpp host/fake_disk.cpp host/fake_eeprom.cpp host/volume_check.cpp \
                host/hddfs_test.cpp \
                $(sort $(wildcard test_*.cpp))
TEST_FLAGS   := -std=gnu++23 $(COMMON) $(DEFINES) -DXK_KERNEL_DIR=\"$(abspath ../../kernel)\" -DGTEST_HAS_PTHREAD=1 -Ihost -I$(KERNEL)/src \
                -I$(SHARED) $(SDK_INCLUDES) -DOXOS_KERNEL -isystem $(GTEST_SRC)/include -isystem $(GTEST_SRC)

# GoogleTest itself, from its sources (one translation unit), 32-bit with everything else.
GTEST_FLAGS  := -std=c++23 $(COMMON) -DGTEST_HAS_PTHREAD=1 -fexceptions -I$(GTEST_SRC)/include -I$(GTEST_SRC)

KERNEL_OBJS := $(patsubst %.cpp,$(BUILD)/kernel/%.o,$(KERNEL_SOURCES)) $(patsubst %.cpp,$(BUILD)/shared/%.o,$(SHARED_SOURCES))
TEST_OBJS   := $(patsubst %.cpp,$(BUILD)/%.o,$(TEST_SOURCES)) $(BUILD)/host/host_asm.o
GTEST_OBJ   := $(BUILD)/gtest/gtest-all.o
# The kernel objects go into an archive of this name: host/kernel_text.ld places its code (and only its code) in the section where the harness delivers
# asynchronous interrupts.
CORE_LIB    := $(BUILD)/liboxos_core.a
BIN         := $(BUILD)/oxos_unit_tests

.PHONY: all clean
all: $(BIN)

$(BIN): $(TEST_OBJS) $(CORE_LIB) $(GTEST_OBJ) host/kernel_text.ld
	$(CXX) $(M32) -static $(if $(filter 1,$(COVERAGE)),-fprofile-instr-generate) -Wl,-T,host/kernel_text.ld \
	    -o $@ $(TEST_OBJS) $(CORE_LIB) $(GTEST_OBJ)

$(CORE_LIB): $(KERNEL_OBJS)
	rm -f $@
	$(AR) rcs $@ $^

$(BUILD)/kernel/%.o: $(KERNEL)/%.cpp
	@mkdir -p $(@D)
	$(CXX) $(KERNEL_FLAGS) -c $< -o $@

$(BUILD)/shared/%.o: $(SHARED)/%.cpp
	@mkdir -p $(@D)
	$(CXX) $(KERNEL_FLAGS) -c $< -o $@

$(BUILD)/%.o: %.cpp
	@mkdir -p $(@D)
	$(CXX) $(TEST_FLAGS) -c $< -o $@

$(BUILD)/host/host_asm.o: host/host_asm.S
	@mkdir -p $(@D)
	$(CC) $(COMMON) $(DEFINES) -Ihost -I$(KERNEL)/src -c $< -o $@

$(GTEST_OBJ): $(GTEST_SRC)/src/gtest-all.cc
	@mkdir -p $(@D)
	$(CXX) $(GTEST_FLAGS) -c $< -o $@

clean:
	rm -rf $(BUILD)

-include $(KERNEL_OBJS:.o=.d) $(TEST_OBJS:.o=.d) $(GTEST_OBJ:.o=.d)
