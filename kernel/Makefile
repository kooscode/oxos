# Open Xbox kernel — build on Linux with clang + lld-link.
#   make            -> build/kernel/self_tests/oxoskrnl.exe (+ map)
#   make bios       -> build/kernel/self_tests/bios.bin: the open BIOS image (our 2BL + XboxDev/cromwell X-codes;
#                      spec/stock/01 §5)
#   make test       -> boot build/kernel/self_tests/bios.bin in xemu and check all milestone conditions (boot
# self-tests) All build output goes under the repository's build/ folder (the only one git ignores for it): the kernel's in build/kernel/, one folder per kind
# of build; the apps in build/tools/ and build/tests/, the SDK in build/sdk/.
#   build/kernel/self_tests       make, make bios, make test (the kernel with its boot self-tests)
#   build/kernel/release          make run and the published BIOS (no self-tests, no debug code)
#   build/kernel/debug            make run_gdb, tools/debug_app.py, VS Code (DEBUG=1: debug info for gdb)
#   build/kernel/trace_basic      make run_trace_basic (the debug serial log)
#   build/kernel/trace_full       make run_trace_full (serial log + kernel call tracer, xemu at 128 MB)
#   build/kernel/trace_full_64mb  make run_trace_full TRACE=1 (the call tracer within the console's 64 MB)

ROOT      := ..
OUT       := $(ROOT)/build/kernel
BUILD     := $(OUT)/self_tests
RELEASE_BUILD := $(OUT)/release
# The same kernels with the debug serial log (SERIAL=1), shipped in the release zip's OXOS\bios\serial_debug_bios\ for logging on a console.
RELEASE_SERIAL_BUILD := $(OUT)/release_serial
# The release kernel with the serial log, for the tests that read it (test_relaunch, test_boot_video, test_crash_dump).
SERIAL_BUILD := $(OUT)/serial
DEBUG_BUILD   := $(OUT)/debug
TRACE_BASIC_BUILD := $(OUT)/trace_basic
# IMAGE=open (default) needs no Microsoft files. IMAGE=base instead packs the kernel into your own MCPX 1.0 BIOS image (BIOS_BASE, its 2BL decrypted with
# MCPX_ROM), as before the open image existed.
IMAGE     ?= open
BIOS_BASE ?= $(firstword $(wildcard $(ROOT)/xbox_files/bios/*.bin))
# An MCPX boot ROM dump is optional: without one xemu starts at our reset code in flash. With one (MCPX_ROM=...) xemu runs the real ROM, which reaches our 2BL
# through the X-codes' overflow trick, as a console does.
MCPX_ROM  ?=
# The reference BIOS needs the real boot ROM (run_stock, CONTROLLER_BIOS=stock comparisons only).
STOCK_MCPX ?= $(ROOT)/xbox_files/mcpx/mcpx_1.0.bin
# Default hard disk: xemu-dashboard's free, MIT-licensed disk image (an open dashboard on a formatted 8 GB drive), fetched into third_party/ on first use, at a
# pinned release, and checked by SHA-256 (tools/fetch.py). The tests and the run targets only ever use a copy. HDD_IMAGE=... uses another disk.
XDASH_VERSION := v20260516-0955
XDASH_URL     := https://github.com/xemu-project/xemu-dashboard/releases/download/$(XDASH_VERSION)
XDASH_DIR     := $(abspath $(ROOT)/third_party/xemu_dashboard)
XDASH_HDD     := $(XDASH_DIR)/xemu_dashboard.qcow2
# The tests' copy of it with launch_dvd_at_boot = yes (tests/make_test_disk.py): the test titles start from xemu's drive at power-on.
TEST_HDD  := $(abspath $(ROOT)/build/test_disk/xemu_dashboard_dvd.qcow2)
HDD_IMAGE ?= $(TEST_HDD)
# The fetch and the test copy, as prerequisites of the targets that boot from the default disk (nothing when HDD_IMAGE is another).
HDD_FETCH  = $(filter $(TEST_HDD),$(HDD_IMAGE))
# Boot splash: an SVG, drawn and animated at boot (tools/svg_splash.py, spec/oxos_internal/00_boot_splash.md).
SPLASH    ?= splash/oxos_splash.svg
SELFTEST  ?= 1
RETAIL_MEDIA_POLICY ?= 0
TRACE_IMPORTS ?= 0
# Source-level debugging with gdb (make run_gdb, tools/debug_app.py): DWARF debug info, and -Og so that stepping follows the source. C++ functions get no
# (MSVC-style) linkage names, which gdb cannot demangle, so gdb names them from the source. The BIOS packs the kernel as usual; oxoskrnl.elf (the same link with
# the debug info kept, converted to ELF, which gdb reads better than PE) is the symbol file for gdb.
DEBUG     ?= 0
# The kernel is built for size (-Oz): its code stays resident, in memory titles count on (spec/oxos_internal/18). Code where speed shows uses -O2 (FAST_SRCS
# below). Every build has DWARF debug info (spec/oxos_internal/53 §11): the BIOS packs the kernel without it, the debug symbols zip keeps it, so a crash dump
# reads back to source lines and variables. The debug info changes some code (LLVM's x86 backend then pops no call arguments into a register: 168 bytes
# more), so it is in every build, and the kernel is the stripped copy of the link that keeps it: their addresses are the same by construction. Each function
# sets up its frame pointer at its entry (no shrink-wrapping, 8 bytes more): this target's debug info has no unwind tables, so gdb walks a backtrace through
# EBP and each function's first instructions. The source files are named under /oxos (a symbols zip names no folder of the PC it was built on).
DWARF     := -g -gdwarf-4 -mllvm -dwarf-linkage-names=Abstract -mllvm -enable-shrink-wrap=false -fdebug-prefix-map=$(abspath $(ROOT))=/oxos
OPT       := $(if $(filter 1,$(DEBUG)),-Og -fno-inline-functions,-Oz) $(DWARF)
# Debug serial port (spec/oxos_internal/03_debug_serial.md): on in the self-test and trace builds, off in release builds. NETBOOT=1: the 2BL first asks the
# network for a boot image (spec/oxos_internal/09_netboot.md; tools/netboot/). NETBOOT_IP is the address the console puts in its netboot packets (it needs no
# DHCP and answers no ARP). Use its own BUILD directory (make netboot does): the 2BL is not rebuilt when only NETBOOT changes.
NETBOOT ?= 0
# MCPX_DUMP=1 (with NETBOOT=1): the 2BL copies the MCPX boot ROM at entry and sends it over the network (spec/oxos_internal/12_mcpx_dump.md; tools/mcpx_dump/).
# make mcpx_dump builds that payload image.
MCPX_DUMP ?= 0
NETBOOT_IP ?= 192.168.1.222
comma := ,
SERIAL ?= $(if $(filter 1,$(SELFTEST) $(TRACE_IMPORTS)),1,0)
# STATEDUMP=1: print the machine-state probe (tools/statedump) on the debug serial port at the end of start-up, for comparing the set-up with a reference
# kernel's. Turns SERIAL on.
STATEDUMP ?= 0
# REBOOT_TEST=N (debug): N seconds into every boot (cold, and the quick reboots that start titles) the kernel powers the console off and on
# (hardware::chipset::PowerCycle, the in-game shortcuts' coldboot), so resets can be tested in a loop without a controller.
REBOOT_TEST ?= 0
ifeq ($(STATEDUMP),1)
SERIAL := 1
endif
# GDB=1: the GDB stub built in (src/debugger/gdb_stub.cpp, shared/gdb_stub; spec/oxos_internal/51 §5), on the debug serial port. Turns SERIAL on.
# GDB_WAIT=1: a cold boot waits for gdb right after the processor set-up.
GDB ?= 0
GDB_WAIT ?= 0
ifeq ($(GDB),1)
SERIAL := 1
endif

# The LLVM tools: from the folder LLVM names (a make option or an environment variable, the same option as the SDK's oxos_extension.mk), by default LLVM
# 21.1.8 (2026-11-29; Ubuntu 26.04's own clang 21): its release unpacked in /opt/llvm-21.1.8, else Ubuntu's /usr/lib/llvm-21, else (or with LLVM=) the
# PATH. Not LLVM 20.1.0-20.1.2 (Ubuntu 24.04's clang-20): they emit SSE2 instructions for -march=pentium3 (llvm issue 134607).
# The folder also goes first on the recipes' PATH, so what they call by name (ld.lld, llvm-nm) is the same LLVM.
LLVM     ?= $(firstword $(wildcard /opt/llvm-21.1.8/bin /usr/lib/llvm-21/bin))
LLVM_DIR := $(if $(LLVM),$(abspath $(LLVM))/)
ifneq ($(LLVM),)
export PATH := $(abspath $(LLVM)):$(PATH)
endif
CXX := $(LLVM_DIR)clang++
CC  := $(LLVM_DIR)clang
LD  := $(LLVM_DIR)lld-link
# The compiler's version (21.1.8), in the compiler stamp's name (below): another compiler rebuilds every object.
CLANG_VERSION := $(shell $(CC) --version 2>/dev/null | sed -n '1s/.*clang version \([0-9][0-9.]*\).*/\1/p')

TARGET  := --target=i386-pc-win32
# Plain Pentium code (no cmov, no multi-byte NOPs), as the reference kernels (their compiler emits only 386-class instructions). Not a fix for the 1.4 console's
# start-up freeze: that one depends on the exact binary layout with either setting (2026-10-23).
ARCH    := -march=pentium -mno-sse -mno-mmx -mno-80387
# EXTRA_FLAGS: more compiler flags for one-off experiments, in their own BUILD.
CXXFLAGS := $(EXTRA_FLAGS) $(TARGET) $(ARCH) -std=c++23 -ffreestanding -fno-exceptions -fno-rtti -fno-builtin \
            -fno-stack-protector -fno-threadsafe-statics -fno-omit-frame-pointer -nostdlib $(OPT) \
            -Wall -Wextra -Werror -Wno-unused-parameter -Isrc -DXK_BOOT_SELFTEST=$(SELFTEST) -DXK_RETAIL_MEDIA_POLICY=$(RETAIL_MEDIA_POLICY) -DXK_TRACE_IMPORTS=$(TRACE_IMPORTS) -DXK_DEBUG_SERIAL=$(SERIAL) -DXK_STATEDUMP=$(STATEDUMP) -DXK_REBOOT_TEST=$(REBOOT_TEST) -DXK_GDB=$(GDB) -DXK_GDB_WAIT=$(GDB_WAIT)
ASFLAGS := $(EXTRA_FLAGS) $(TARGET) $(ARCH) -Isrc $(if $(filter 1,$(DEBUG)),-g -gdwarf-4 -DXK_DEBUG_INFO=1)
# The version on the boot splash and the error screens (graphics/text.cpp): vX.Y.Z when built for a release (make release VERSION=X.Y.Z), else DEV (and
# XK_VERSION_NUMBER the same without the v, for titles and extensions: export 445 oxos_version_text, spec/oxos_internal/34 §9.1;
# XK_RELEASE_VERSION 1 or 0: a development build's disk-format countdown is short). It is a generated header, rewritten only when the text changes, so a new
# version rebuilds what uses it.
XK_VERSION_TEXT := $(if $(VERSION),v$(VERSION),DEV)
XK_VERSION_HEADER := $(BUILD)/generated/xk_version.h
# The open image's version record (tools/mkbios.py, spec/oxos_internal/54 §6): export 445's text without kfd, "0.6.7", "0.6.7+s" from a serial build.
IMAGE_VERSION_TEXT := $(if $(VERSION),$(VERSION),DEV)$(if $(filter 1,$(SERIAL)),+s)
# A numbered build is reproducible: its only clock is SOURCE_DATE_EPOCH (the times in the release zips, tools/reproducible_zip.py, and in the XBEs XODK
# builds), by default the time of the commit it is built from. The same commit in an empty build folder gives the same files.
ifneq ($(VERSION),)
export SOURCE_DATE_EPOCH ?= $(shell git -C $(ROOT) log -1 --format=%ct)
endif
CXXFLAGS += -I$(BUILD)/generated
# The kernel extensions' binary interface, shared with their SDK (spec/oxos_internal/34).
CXXFLAGS += -I$(ROOT)/sdk/include -I$(ROOT)/sdk/src
# The code shared with the apps, extensions and host tools (shared/README.md): built as the kernel's own, with its C library (OXOS_KERNEL).
CXXFLAGS += -I$(ROOT)/shared -DOXOS_KERNEL
# The boot self-tests' header, for the kernel's hooks that start them (SELFTEST=1 builds only).
CXXFLAGS += $(if $(filter 0,$(SELFTEST)),,-I$(ROOT)/tests/kernel_self_tests)
# The netboot address: the upload server's own when DHCP does not answer (network/ip.cpp).
CXXFLAGS += -DXK_NETBOOT_IP=$(subst .,$(comma),$(NETBOOT_IP))
LDFLAGS := /DRIVER /NODEFAULTLIB /ENTRY:KernelEntry /SUBSYSTEM:NATIVE /BASE:0x80010000 /FIXED \
           /ALIGN:0x20 /FILEALIGN:0x20 /MERGE:.rdata=.text /MERGE:.bss=.data /SAFESEH:NO \
           /SECTION:.xka,D /SECTION:.xkb,D \
           /Brepro /DEBUG:NONE /MAP:$(BUILD)/oxoskrnl.map

# Release builds leave out the self-tests and the import tracer: their code and buffers would stay resident and take memory titles count on (Halo 2 needs nearly
# all of it). Every kernel header (each folder of src/ holds its own): a source file is rebuilt when one changes.
KERNEL_HEADERS := $(wildcard src/*/*.h src/*/*/*.h modules/*.h $(ROOT)/shared/*.h $(ROOT)/shared/*/*.h)
# The compiler that built this folder's objects, as a file named after its version and the debug info (_dwarf): another compiler (a new LLVM) or a build
# from before the debug info rebuilds every object. Every compile rule depends on it (through KERNEL_HEADERS, and named for the assembly and the boot images).
COMPILER_STAMP := $(BUILD)/.compiler_clang$(CLANG_VERSION)_dwarf_nsw
KERNEL_HEADERS += $(COMPILER_STAMP)
# The folders of shared/ the kernel builds (graphics and network boot-only; shared/ini_file goes into the kernel modules); GDB=1 kernels also build the
# GDB stub (shared/gdb_stub, spec/oxos_internal/51 §5).
# src/runtime/c_library_extensions.cpp is not in the kernel: the SDK's library has it (tools/gen_oxos_sdk.py).
KERNEL_SHARED_DIRS := graphics network $(if $(filter 1,$(GDB)),gdb_stub screen_capture)
# shared/gdb_stub/network_transport.cpp is oxos_gdb.xos's only: a GDB=1 kernel's stub talks over the serial port (the kernel's network stack is boot-only).
CXX_SRCS := $(filter-out $(if $(filter 0,$(TRACE_IMPORTS)),src/titles/title_tracer.cpp) src/runtime/c_library_extensions.cpp \
                         $(ROOT)/shared/gdb_stub/network_transport.cpp, \
                         $(wildcard src/*/*.cpp src/*/*/*.cpp $(KERNEL_SHARED_DIRS:%=$(ROOT)/shared/%/*.cpp)))
# The kernel modules (spec/oxos_internal/43): kernel/modules/ with the shared ini parsers and the shared UDMA switch, compiled as the kernel is but linked
# on their own (below), not into the kernel.
KERNEL_MODULES_SRCS := $(wildcard modules/*.cpp) $(wildcard $(ROOT)/shared/ini_file/*.cpp) $(ROOT)/shared/disk_udma/disk_udma.cpp
ASM_SRCS := $(filter-out $(if $(filter 0,$(TRACE_IMPORTS)),src/arch/trace.S),$(wildcard src/*/*.S))
# The kernel hand-over's trampoline, shared with oxos_loader.xbe (shared/kernel_handover, spec/oxos_internal/54 §4, 55).
SHARED_ASM_SRCS := $(ROOT)/shared/kernel_handover/handover_trampoline.S
# The boot self-tests: test code in tests/kernel_self_tests, compiled into SELFTEST=1 kernels only.
SELF_TESTS_DIR := $(ROOT)/tests/kernel_self_tests
SELFTEST_SRCS := $(if $(filter 0,$(SELFTEST)),,$(wildcard $(SELF_TESTS_DIR)/*.cpp))
# Objects: $(BUILD)/<folder>/<file>.obj for src/, $(BUILD)/shared/<folder>/<file>.obj for shared/, $(BUILD)/modules/<file>.obj for modules/.
KERNEL_OBJECT = $(patsubst modules/%.cpp,$(BUILD)/modules/%.obj,\
                $(patsubst $(ROOT)/shared/%.cpp,$(BUILD)/shared/%.obj,$(patsubst src/%.cpp,$(BUILD)/%.obj,$(1))))
OBJS := $(call KERNEL_OBJECT,$(CXX_SRCS)) $(ASM_SRCS:src/%.S=$(BUILD)/%.obj) $(SHARED_ASM_SRCS:$(ROOT)/shared/%.S=$(BUILD)/shared/%.obj) \
        $(SELFTEST_SRCS:$(SELF_TESTS_DIR)/%.cpp=$(BUILD)/kernel_self_tests/%.obj)

all: $(BUILD)/oxoskrnl.exe

# Boot-only code (spec/oxos_internal/18_boot_memory.md): these files may call one another's boot-only functions.
BOOT_OBJS := splash.obj,card.obj,network.obj,ip.obj,mdns.obj,tcp.obj,webserver.obj,webpage.obj
BOOT_OBJS := $(BOOT_OBJS),host_controller.obj,devices.obj,gamepad.obj,file_manager_screen.obj,vector_renderer.obj,ac97.obj
# Kernel From Disk copies the hand-over trampoline (shared/kernel_handover/handover_trampoline.S, boot-only data) into its staging memory.
BOOT_OBJS := $(BOOT_OBJS),kernel_from_disk.obj
# ... and the boot-only functions kept code calls during a cold boot, before the pages are freed, or that a kept file defines for the boot-only code.
BOOT_ENTRIES := boot_splash::StartSplash,boot_splash::WaitForSplash,boot_splash::ShowSplashLine,webserver::Start,webserver::Stop
BOOT_ENTRIES := $(BOOT_ENTRIES),user_interface::NoDashboardError
BOOT_ENTRIES := $(BOOT_ENTRIES),gamepad::WaitForXButton
# The disk checks of a cold boot (storage/disk_format.cpp), called by storage/disk_layout.cpp's boot-only code.
BOOT_ENTRIES := $(BOOT_ENTRIES),storage::BlankDiskCountdown,storage::IsDiskBlank,storage::DescribeDisk
# The kernel modules' cache, written at a cold boot from the boot-only copy (kernel_modules/kernel_module_loader.cpp).
BOOT_ENTRIES := $(BOOT_ENTRIES),kernel_modules::WriteKernelModulesCache
# The cache partitions' formats, read at a cold boot on an exFAT disk (filesystems/hddfs/volume_exfat.cpp); the self-tests call it too.
BOOT_ENTRIES := $(BOOT_ENTRIES),filesystems::ReadCachePartitions
# The netboot title's installation and whether there is one (titles/title_netboot.cpp): a package only ever comes with a cold boot.
BOOT_ENTRIES := $(BOOT_ENTRIES),titles::LaunchNetbootTitle,titles::HasNetbootTitle
# The cold boot's launch choice and the File Manager (titles/title_loader.cpp).
BOOT_ENTRIES := $(BOOT_ENTRIES),titles::LaunchAtColdBoot,titles::ServeFileManager
# Kernel From Disk (titles/kernel_from_disk.cpp, spec/oxos_internal/54) and the splash's and display's parts of the hand-over.
BOOT_ENTRIES := $(BOOT_ENTRIES),titles::PrepareKernelFromDisk,titles::WriteBootRecord,titles::BootPreparedKernel,titles::TakeBootRecords
BOOT_ENTRIES := $(BOOT_ENTRIES),extensions::SetKernelVersionText,boot_splash::HandOverSplash,boot_splash::TakeHandedScreen
BOOT_ENTRIES := $(BOOT_ENTRIES),hardware::video::GetDisplayState,hardware::video::SetDisplayState
# The cold boot's hardware set-up, which the start-up calls only when it is not a quick reboot (core/startup.cpp, hardware/chipset/init.cpp), and the
# power-cycle count of the cold boot's launch (titles/title_loader.cpp).
BOOT_ENTRIES := $(BOOT_ENTRIES),hardware::chipset::InitRtc,hardware::chipset::InitRtcLate,hardware::chipset::InitPit,hardware::chipset::InitPci
BOOT_ENTRIES := $(BOOT_ENTRIES),hardware::chipset::InitAcpiPm,hardware::chipset::DetectHardware,hardware::chipset::InitSmcColdBoot
BOOT_ENTRIES := $(BOOT_ENTRIES),hardware::video::InitGraphicsEngine,hardware::video::InitVideo,hardware::ide::CountDiskPowerCycle
# The quick-reboot copy of the initialised .data (src/arch/entry.S).
KI_DATA_COPY_SIZE := $(shell sed -n 's/^\#define KI_DATA_COPY_SIZE \(0x[0-9A-Fa-f]*\).*/\1/p' src/arch/entry.S)

# Per-file optimization (not in DEBUG builds): -O2 for the hashes and ciphers (XBE sections, saves), memcpy and memset, the virtual-disc decompressor (it runs
# for every sector a title reads from a CCI) and the boot-only code (the splash's fade has to keep up with the clock; its pages are freed before the
# title starts, so their size costs nothing then), with the vector renderer it draws with.
FAST_SRCS  := src/crypto/crypto.cpp src/runtime/memory.cpp src/storage/virtual_disc.cpp \
              $(wildcard src/boot_splash/*.cpp) $(ROOT)/shared/graphics/vector_renderer.cpp
ifneq ($(DEBUG),1)
$(call KERNEL_OBJECT,$(FAST_SRCS)): FILE_OPT := -O2
endif

# A debug kernel (DEBUG=1) outgrows one 256 KB bank: its bios.bin has 512 KB for the kernel (tools/mkbios.py --size 1M-large-kernel). With the
# gdb stub (DEBUG=1 GDB=1: make test_gdb) it is the largest image there is. The code least stepped through in that one is built for size, from when it had to
# fit one 256 KB bank: the disk formatter, the disk check, the extension list's parser, the status table's lookup, the ini parsers, the crypto routines, the
# memory functions, the Rtl* exports, the splash with its renderer and the text formatter (all but the splash covered by the host unit tests), the modules
# that only read and write settings files through those parsers, the two that set the disk's transfer mode and bring the sound back after a quick reboot, the
# extension loader (this kernel debugs with its own stub, not with oxos_gdb.xos), UDF (DVD-video discs only, covered by make test_udf), the game discs' file
# system, the File Manager's web server and screen (make test_upload) and the virtual disc device (make test_iso, which reads through both). The debug kernel
# without the stub (make run_gdb) builds them unoptimised like everything else. A file added to the list is rebuilt only when it is touched: the objects do
# not depend on this Makefile.
SMALL_IN_GDB_DEBUG_SRCS := modules/disk_formatter.cpp modules/format_exfat.cpp modules/disk_check.cpp modules/extension_parser.cpp \
                           modules/status_errors.cpp modules/kernel_settings.cpp modules/boot_info.cpp modules/title_patcher.cpp \
                           modules/launch_redirect.cpp modules/dashboard_resolver.cpp modules/disk_transfer_mode.cpp modules/sound_recovery.cpp \
                           modules/extension_loader.cpp modules/udf.cpp src/filesystems/xdvdfs.cpp src/webserver/webserver.cpp \
                           src/storage/virtual_disc.cpp src/user_interface/file_manager_screen.cpp src/boot_splash/splash.cpp \
                           $(wildcard $(ROOT)/shared/ini_file/*.cpp) $(wildcard src/crypto/*.cpp) $(ROOT)/shared/graphics/vector_renderer.cpp \
                           src/runtime/memory.cpp src/runtime/runtime.cpp src/runtime/sprintf.cpp
ifeq ($(DEBUG)$(GDB),11)
$(call KERNEL_OBJECT,$(SMALL_IN_GDB_DEBUG_SRCS)): FILE_OPT := -Oz
endif

# Each object also depends on every header it includes (the compiler writes the list; -MP keeps a removed header from breaking the build).
$(BUILD)/%.obj: src/%.cpp $(KERNEL_HEADERS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(FILE_OPT) -MMD -MP -MF $(@:.obj=.d) -c $< -o $@
$(BUILD)/shared/%.obj: $(ROOT)/shared/%.cpp $(KERNEL_HEADERS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(FILE_OPT) -MMD -MP -MF $(@:.obj=.d) -c $< -o $@
$(BUILD)/modules/%.obj: modules/%.cpp $(KERNEL_HEADERS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(FILE_OPT) -MMD -MP -MF $(@:.obj=.d) -c $< -o $@

$(XK_VERSION_HEADER): FORCE
	@mkdir -p $(dir $@)
	@printf '#define XK_VERSION_TEXT "%s"\n#define XK_VERSION_NUMBER "%s"\n#define XK_RELEASE_VERSION %s\n' "$(XK_VERSION_TEXT)" \
	    "$(if $(VERSION),$(VERSION),DEV)" "$(if $(VERSION),1,0)" | cmp -s - $@ || printf \
	    '#define XK_VERSION_TEXT "%s"\n#define XK_VERSION_NUMBER "%s"\n#define XK_RELEASE_VERSION %s\n' "$(XK_VERSION_TEXT)" \
	    "$(if $(VERSION),$(VERSION),DEV)" "$(if $(VERSION),1,0)" > $@
$(BUILD)/graphics/text.obj $(BUILD)/storage/disk_layout.obj $(BUILD)/extensions/extension_runtime.obj $(BUILD)/core/startup.obj: \
    $(XK_VERSION_HEADER)
FORCE:

# The boot self-tests (SELFTEST=1 only).
$(BUILD)/kernel_self_tests/%.obj: $(SELF_TESTS_DIR)/%.cpp $(KERNEL_HEADERS) $(wildcard $(SELF_TESTS_DIR)/*.h)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(FILE_OPT) -MMD -MP -MF $(@:.obj=.d) -c $< -o $@
-include $(OBJS:.obj=.d)

$(BUILD)/%.obj: src/%.S $(COMPILER_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) -c $< -o $@

$(BUILD)/shared/%.obj: $(ROOT)/shared/%.S $(COMPILER_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) -DOXOS_KERNEL -c $< -o $@

$(COMPILER_STAMP):
	@mkdir -p $(dir $@)
	@rm -f $(BUILD)/.compiler_clang*
	@touch $@

# The kernel functions exports.txt names by their C++ names are found in the kernel's objects.
$(BUILD)/oxoskrnl.def: exports.txt $(ROOT)/tools/gen_def.py $(OBJS)
	@mkdir -p $(BUILD)
	python3 -I $(ROOT)/tools/gen_def.py exports.txt $@ --nm $(LLVM_DIR)llvm-nm $(OBJS)

ifeq ($(DEBUG),1)
# One link with the debug info; the kernel is the same file with the debug sections stripped, so its code and data sit at exactly the addresses gdb reads from
# oxoskrnl.dbg.exe.
$(BUILD)/oxoskrnl.exe: $(OBJS) $(BUILD)/oxoskrnl.def
	$(LD) $(filter-out /DEBUG:NONE,$(LDFLAGS)) /DEBUG:DWARF /DEF:$(BUILD)/oxoskrnl.def \
	    /OUT:$(BUILD)/oxoskrnl.dbg.exe $(OBJS)
	$(OBJCOPY) --strip-all $(BUILD)/oxoskrnl.dbg.exe $@
	$(GNU_OBJCOPY) -O elf32-i386 $(BUILD)/oxoskrnl.dbg.exe $(BUILD)/oxoskrnl.elf
else
# One link with the debug info (lld-link drops unused code and folds identical code under /DEBUG only when told to), and the kernel is that link stripped:
# oxoskrnl.dwarf.elf, its ELF copy, has the source lines and variables for crash dumps (the debug symbols zip). oxoskrnl.elf, gdb's symbols for live
# debugging (the release zip ships it, spec/oxos_internal/51): the kernel itself as ELF plus the names its map gives (tools/make_kernel_symbols.py).
$(BUILD)/oxoskrnl.exe: $(OBJS) $(BUILD)/oxoskrnl.def
	$(LD) $(filter-out /DEBUG:NONE,$(LDFLAGS)) /DEBUG:DWARF /OPT:REF /OPT:ICF /DEF:$(BUILD)/oxoskrnl.def \
	    /OUT:$(BUILD)/oxoskrnl.dbg.exe $(OBJS)
	$(OBJCOPY) --strip-all $(BUILD)/oxoskrnl.dbg.exe $@
	$(GNU_OBJCOPY) -O elf32-i386 $(BUILD)/oxoskrnl.dbg.exe $(BUILD)/oxoskrnl.dwarf.elf
	GNU_OBJCOPY=$(GNU_OBJCOPY) python3 -I $(ROOT)/tools/make_kernel_symbols.py $@ $(BUILD)/oxoskrnl.map $(BUILD)/oxoskrnl.elf
endif
	python3 -I $(ROOT)/tools/check_kernel_layout.py --exe $@ --map $(BUILD)/oxoskrnl.map --boot-objs $(BOOT_OBJS) \
	    --boot-entries $(BOOT_ENTRIES) --data-copy $(KI_DATA_COPY_SIZE) $(OBJS) || { rm -f $@; exit 1; }
	python3 -I $(ROOT)/tools/check_c_library_use.py $(ROOT) || { rm -f $@; exit 1; }

# Kernel test title (tests/kernel_test_title): a minimal freestanding "game" the boot tests run from a disc to check the title loader and the kernel functions
# titles rely on. PE at 0x10000 -> XBE.
TEST_TITLE := $(BUILD)/kernel_test_title
TEST_TITLE_CXXFLAGS := $(TARGET) $(ARCH) -std=c++23 -ffreestanding -fno-exceptions -fno-rtti -fno-builtin \
                       -fno-stack-protector -nostdlib -O2 -Wall -Werror
$(TEST_TITLE).obj: $(ROOT)/tests/kernel_test_title/kernel_test_title.cpp $(COMPILER_STAMP)
	@mkdir -p $(dir $@)
	$(CXX) $(TEST_TITLE_CXXFLAGS) -c $< -o $@

$(TEST_TITLE).exe: $(TEST_TITLE).obj
	$(LD) /NODEFAULTLIB /ENTRY:XkTitleEntry /SUBSYSTEM:NATIVE /BASE:0x10000 /FIXED /Brepro /DEBUG:NONE \
	    /MAP:$(TEST_TITLE).map /OUT:$@ $<

$(TEST_TITLE).xbe: $(TEST_TITLE).exe $(ROOT)/tools/mkxbe.py
	python3 -I $(ROOT)/tools/mkxbe.py --pe $< --map $(TEST_TITLE).map --out $@ --no-preload .extra \
	    --name "OXOS kernel test title"

# --- Open BIOS image parts (spec/stock/01 §5). XboxDev/cromwell (GPL-2.0) is fetched at a pinned commit for its X-code
# table and EEPROM key states. MCPX16=1 selects Cromwell's values for the 1.6 console's MCPX.
CROMWELL_DIR    := $(abspath $(ROOT)/third_party/cromwell)
CROMWELL_COMMIT := 86f547387184d1001d377cce97d3756c8acf91cc
MCPX16          ?= 0
# Every image is universal: one image for consoles 1.0-1.6 (spec/oxos_internal/28 §5). MCPX16=1 still builds the older 1.6-only image, for comparison.
UNIVERSAL       ?= $(if $(filter 1,$(MCPX16)),0,1)
OBJCOPY         := $(if $(LLVM),$(LLVM_DIR)llvm-objcopy,$(firstword $(shell command -v llvm-objcopy) $(lastword $(sort $(wildcard /usr/lib/llvm-*/bin/llvm-objcopy)))))  # any LLVM version
GNU_OBJCOPY     := objcopy
BOOT_FLAGS := --target=i386-unknown-none-elf -march=pentium -mno-sse -mno-mmx -ffreestanding -fno-exceptions \
              -fno-rtti -fno-builtin -fno-pic -fno-stack-protector -nostdlib -O2 -Wall -Wextra -Werror -Isrc -I$(ROOT)/shared \
              $(if $(filter 1,$(MCPX16)),-DMCPXREVD5) -DXK_UNIVERSAL=$(UNIVERSAL) -Iboot -DXK_NETBOOT=$(NETBOOT) -DXK_MCPX_DUMP=$(MCPX_DUMP) \
              -DXK_XCODE_ENTRY_SNAPSHOT=$(SERIAL) \
              -DXK_NETBOOT_IP=$(subst .,$(comma),$(NETBOOT_IP))
BOOT := $(BUILD)/boot

$(CROMWELL_DIR)/boot_rom/Xcodes.h:
	git clone -q https://github.com/XboxDev/cromwell $(CROMWELL_DIR)
	git -C $(CROMWELL_DIR) checkout -q $(CROMWELL_COMMIT)

# --- CPU microcode (spec/stock/01 §2 step 3): Intel's updates for the Xbox's Pentium III (signatures 0x686 and
# 0x68A, platform 4), loaded at start-up as the reference kernel does. The files are kept in the repo, unmodified, as Intel's licence allows
# (third_party/intel_ucode: the files, Intel's licence, where they came from); their SHA-256 is checked before each use. tools/mkucode.py picks the platform-4
# updates, unmodified.
UCODE_DIR    := $(abspath $(ROOT)/third_party/intel_ucode)
UCODE_FILES  := $(UCODE_DIR)/06-08-06 $(UCODE_DIR)/06-08-0a
$(BUILD)/ucode.inc: $(UCODE_FILES) $(UCODE_DIR)/SHA256SUMS $(ROOT)/tools/mkucode.py
	@mkdir -p $(dir $@)
	cd $(UCODE_DIR) && sha256sum --quiet -c SHA256SUMS
	python3 -I $(ROOT)/tools/mkucode.py $@ $(UCODE_FILES)
$(BUILD)/core/processor.obj: $(BUILD)/ucode.inc
$(BUILD)/core/processor.obj: CXXFLAGS += -I$(BUILD)

# Cromwell's X-codes, then write checks on the memory set-up (tools/harden_xcodes.py, spec/oxos_internal/27).
$(BOOT)/xcodes.bin: boot/xcodes.S boot/xcodes_1_6.inc boot/padcal_table.inc boot/universal_layout.h $(CROMWELL_DIR)/boot_rom/Xcodes.h \
                    $(ROOT)/tools/harden_xcodes.py $(COMPILER_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(BOOT_FLAGS) -I$(CROMWELL_DIR)/boot_rom -Iboot -c $< -o $(BOOT)/xcodes.o
	$(OBJCOPY) -O binary -j .xcodes $(BOOT)/xcodes.o $(BOOT)/xcodes_cromwell.bin
	python3 -I $(ROOT)/tools/harden_xcodes.py $(BOOT)/xcodes_cromwell.bin $@

$(BOOT)/reset.bin: boot/reset.S boot/universal_layout.h $(COMPILER_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(BOOT_FLAGS) -c $< -o $(BOOT)/reset.o
	$(OBJCOPY) -O binary -j .reset $(BOOT)/reset.o $@

# The 2BL: start.S and bl.cpp, and in NETBOOT=1 images netboot.cpp (the network boot).
BL_NETBOOT := $(if $(filter 1,$(NETBOOT)),$(BOOT)/netboot.o)
$(BOOT)/bl.bin: boot/start.S boot/bl.cpp boot/bl.h boot/universal_layout.h boot/netboot.cpp boot/bl.ld $(ROOT)/shared/inflate/inflate.h \
                $(ROOT)/shared/network/network_card.h $(COMPILER_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(BOOT_FLAGS) -c boot/start.S -o $(BOOT)/start.o
	$(CXX) $(BOOT_FLAGS) -std=c++23 -c boot/bl.cpp -o $(BOOT)/bl.o
	$(if $(BL_NETBOOT),$(CXX) $(BOOT_FLAGS) -std=c++23 -c boot/netboot.cpp -o $(BL_NETBOOT))
	$(LLVM_DIR)ld.lld -m elf_i386 -T boot/bl.ld -nostdlib $(BOOT)/start.o $(BOOT)/bl.o $(BL_NETBOOT) -o $(BOOT)/bl.elf
	$(OBJCOPY) -O binary $(BOOT)/bl.elf $@

bios: $(BUILD)/bios.bin
# A 256 KiB image (one bank, for 256 KiB flash chips and modchip banks), with the splash in the bank's spare space.
bios_256k: $(BUILD)/bios_256k.bin

# The console apps' build output: build/<their folder> (tools/xodk_app.mk).
APPS_BUILD := $(abspath $(ROOT)/build)

# XODK (github.com/kooscode/xodk), the development kit OXOS's console apps are built with: a third-party download at build time, never committed, shipped or
# put into OXOS's release zip (user, 2026-11-30). Its release SDK zip, pinned by version and sha256, is downloaded into third_party/ (git-ignored) by `make
# xodk` or the first app build, checked (a zip that does not match is deleted and the build stops) and unpacked. While the repository is private an
# anonymous download fails, and `gh release download` (the user's GitHub login) takes over. XODK_ZIP=FILE uses a local copy of that zip (checked all the
# same), XODK_SDK=DIR an SDK unpacked elsewhere (its xodk.mk is included as it is; for working on XODK itself).
include $(ROOT)/tools/xodk_version.mk
XODK_URL      := https://github.com/kooscode/xodk/releases/download/v$(XODK_VERSION)/$(XODK_ASSET).zip
XODK_ZIP      ?= $(ROOT)/third_party/$(XODK_ASSET).zip
XODK_UNPACKED := $(abspath $(ROOT)/third_party/$(XODK_PACKAGE))
XODK_SDK      ?= $(XODK_UNPACKED)/xodk
XODK_READY    := $(XODK_SDK)/xodk.mk
# An XODK app: make -C DIR with the SDK and its own build folder under build/ (the apps' Makefiles name XODK_TITLE and XODK_SOURCES and include xodk.mk).
XODK_ENV      := XODK_SDK=$(XODK_SDK) XODK_LLVM=$(abspath $(LLVM)/..)
# What every XODK app is built from besides its own folder (tools/xodk_app.mk).
XODK_APP_FILES := $(addprefix $(ROOT)/tools/,xodk_app.mk xodk_pin.mk xodk_version.mk sdl_screen/sdl_screen.cpp sdl_screen/sdl_screen.h) $(ROOT)/sdk/include/oxos_kernel.h
# XODK Dash as it ships (its rule is below), named here because a rule's prerequisites are read before later definitions.
XODK_DASH_SDK := $(XODK_SDK)/tools/xodk_dash
XODK_DASH_DIR := $(APPS_BUILD)/apps/xodk_dash
XODK_DASH_XBE := $(XODK_DASH_DIR)/default.xbe

# A release, in order, stopping at the first failure: every host unit test (tools/unit_tests.sh), the release images (1 MB and 256 KB, no self-tests, no serial
# log), the dashboard test on them (make test_dash), and a check that the 256 KB image is the 1 MB image's first bank. VERSION=X.Y.Z also packs the release file
# build/kernel/release/dist/oxos_vX.Y.Z.zip (release_zip, below: the three images, OXOS's apps, built with XODK, which `make xodk` fetches, the title
# patches, the shipped extensions and the trainers, in the C:\OXOS layout, with each kernel's symbols for gdb in OXOS\bios\debugger_symbols\),
# puts the kernel extension SDK's release file next to it (oxos_sdk_vX.Y.Z.zip, from sdk/Makefile), and prints the SHA-256 of each. SKIP_TESTS=1 skips the
# unit tests and the dashboard test, for fast iterations; it cannot be combined with VERSION, so files made for publishing are always tested.
release:
	$(if $(and $(filter 1,$(SKIP_TESTS)),$(VERSION)),$(error SKIP_TESTS=1 cannot be used with VERSION: a published release runs every test))
	$(if $(filter 1,$(SKIP_TESTS)),@echo "release: SKIP_TESTS=1 (unit tests and test_dash skipped)",$(ROOT)/tools/unit_tests.sh)
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin $(RELEASE_BUILD)/bios_256k.bin
	$(if $(VERSION),$(MAKE) BUILD=$(RELEASE_SERIAL_BUILD) SELFTEST=0 SERIAL=1 $(RELEASE_SERIAL_BUILD)/bios.bin $(RELEASE_SERIAL_BUILD)/bios_256k.bin)
	$(if $(filter 1,$(SKIP_TESTS)),,$(MAKE) test_dash)
	head -c 262144 $(RELEASE_BUILD)/bios.bin | cmp - $(RELEASE_BUILD)/bios_256k.bin
	$(if $(VERSION),$(MAKE) apps extensions)
	$(if $(VERSION),$(MAKE) -C $(ROOT)/sdk VERSION=$(VERSION))
	$(if $(VERSION),$(MAKE) release_zip VERSION=$(VERSION))

# The release zip, oxos_vVERSION.zip (spec/oxos_disk_layout.md, "The release zip"): OXOS\ as it goes on the console's C:\ (C:\OXOS), with the three BIOS
# images in OXOS\bios\ (and the same three with the debug serial log in OXOS\bios\serial_debug_bios\, bios_vVERSION_serial.bin and so on), OXOS's apps in OXOS\apps\ (the boot video player oxos_boot_video.xbe, the OXOS Boot Manager oxos_boot_manager.xbe, and XODK Dash, the FTP server and debug dashboard,
# xodk_dash.xbe with its xodk_dash.ini, taken from the pinned XODK download, user 2026-11-30; the ini with C:\OXOS added as title_folder2), the settings
# (oxos_settings.ini with the boot video off, oxos_title_patches.ini), the OXOS boot video in OXOS\boot_videos\ (splash/oxos_boot_video.mpg), the extensions
# OXOS ships (oxos_extensions.ini listing them: the in-game shortcuts on, the trainers off), the trainer pack in OXOS\trainers\ and the folders the kernel
# makes, and in OXOS\bios\ also oxos_vVERSION.xbe (the OXOS Loader, for a console without OXOS in its flash); beside it README.txt (how to install: settings/release_readme.txt, the version filled in, Windows line ends), OXOS's licence (LICENSE, GPL-2.0) and the third-party notices, XODK's
# among them (XODK_LICENSES\: XODK's own licence XODK_LICENSE, XODK_THIRD_PARTY.md listing what its programs link, and the licence
# texts). XODK itself (the SDK) is not in the zip.
# The SDK is its own zip, and so are the debug symbols (oxos_vVERSION_debug_symbols.zip, tools/make_debug_symbols.py: every kernel's and shipped extension's
# DWARF, for crash dumps; settings/debug_symbols_readme.md is its README), and so is a ready-to-boot xemu disk made from the release zip
# (oxos_vVERSION_xemu_disk.zip, tools/make_xemu_disk.py: C:\OXOS as shipped, booting into XODK Dash or a loaded disc, for `xodk xemu setup`). make release VERSION=X.Y.Z
# builds everything first; then the four zips and their SHA-256 sums are in build/kernel/release/dist.
RELEASE_DIST := $(RELEASE_BUILD)/dist
RELEASE_OXOS := $(RELEASE_DIST)/zip/OXOS
release_zip: $(XODK_READY) $(XODK_DASH_XBE)
	$(if $(VERSION),,$(error release_zip needs VERSION))
	rm -rf $(RELEASE_DIST)
	mkdir -p $(RELEASE_OXOS)/bios/debugger_symbols $(RELEASE_OXOS)/apps $(RELEASE_OXOS)/extensions $(RELEASE_OXOS)/trainers $(RELEASE_OXOS)/log $(RELEASE_OXOS)/cache
	cp $(RELEASE_BUILD)/bios.bin $(RELEASE_OXOS)/bios/bios_v$(VERSION).bin
	cp $(RELEASE_BUILD)/bios_256k.bin $(RELEASE_OXOS)/bios/bios_v$(VERSION)_256k.bin
	mkdir -p $(RELEASE_OXOS)/bios/serial_debug_bios
	cp $(RELEASE_SERIAL_BUILD)/bios.bin $(RELEASE_OXOS)/bios/serial_debug_bios/bios_v$(VERSION)_serial.bin
	cp $(RELEASE_SERIAL_BUILD)/bios_256k.bin $(RELEASE_OXOS)/bios/serial_debug_bios/bios_v$(VERSION)_serial_256k.bin
	cp extensions/oxos_extensions.ini settings/oxos_title_patches.ini $(RELEASE_OXOS)/
	# [kernel_from_disk]'s example file is this release's image (spec/oxos_internal/54 §2).
	sed 's/bios_vX\.Y\.Z_256k\.bin/bios_v$(VERSION)_256k.bin/' settings/oxos_settings.ini > $(RELEASE_OXOS)/oxos_settings.ini
	mkdir -p $(RELEASE_OXOS)/boot_videos
	cp splash/oxos_boot_video.mpg $(RELEASE_OXOS)/boot_videos/
	set -e; for name in $(SHIPPED_EXTENSIONS); do for kind in xos xbe ini; do file=$(SHIPPED_EXTENSIONS_DIR)/$$name/$$name.$$kind; \
	    if [ -f $$file ]; then cp $$file $(RELEASE_OXOS)/extensions/; fi; done; done
	cp $(ROOT)/third_party/xbox_trainers/trainers/*.etm $(RELEASE_OXOS)/trainers/
	cp $(OXOS_BOOT_VIDEO_XBE) $(RELEASE_OXOS)/apps/oxos_boot_video.xbe
	cp $(OXOS_BOOT_MANAGER_XBE) $(RELEASE_OXOS)/apps/oxos_boot_manager.xbe
	cp $(OXOS_DISK_CHECK_XBE) $(RELEASE_OXOS)/apps/oxos_disk_check.xbe
	cp $(OXOS_LOADER_XBE) $(RELEASE_OXOS)/bios/oxos_v$(VERSION).xbe
	cp $(XODK_DASH_SDK)/xodk_dash.xbe $(XODK_DASH_DIR)/xodk_dash.ini $(RELEASE_OXOS)/apps/
	cp $(ROOT)/LICENSE $(ROOT)/THIRD_PARTY_NOTICES.md $(RELEASE_DIST)/zip/
	cp -r $(XODK_SDK)/LICENSES $(RELEASE_DIST)/zip/XODK_LICENSES
	cp $(XODK_SDK)/THIRD_PARTY.md $(RELEASE_DIST)/zip/XODK_LICENSES/XODK_THIRD_PARTY.md
	cp $(XODK_SDK)/LICENSE $(RELEASE_DIST)/zip/XODK_LICENSES/XODK_LICENSE
	cp $(RELEASE_BUILD)/oxoskrnl.elf $(RELEASE_OXOS)/bios/debugger_symbols/oxoskrnl_v$(VERSION).elf
	sed -e 's/@VERSION@/$(VERSION)/g' $(if $(findstring -BETA,$(VERSION)),-e 's/^@BETA@//',-e '/^@BETA@/d') -e 's/$$/\r/' settings/release_readme.txt \
	    > $(RELEASE_DIST)/zip/README.txt
	cd $(RELEASE_DIST)/zip && python3 -I $(abspath $(ROOT)/tools/reproducible_zip.py) ../oxos_v$(VERSION).zip README.txt LICENSE OXOS THIRD_PARTY_NOTICES.md \
	    XODK_LICENSES
	cp $(abspath $(ROOT)/build/sdk/oxos_sdk_v$(VERSION).zip) $(RELEASE_DIST)/
	python3 -I $(ROOT)/tools/make_debug_symbols.py --version $(VERSION) --out $(RELEASE_DIST)/oxos_v$(VERSION)_debug_symbols.zip \
	    --readme settings/debug_symbols_readme.md --tool $(ROOT)/tools/oxos_crash_dump.py \
	    --kernel bios_v$(VERSION)=$(RELEASE_BUILD) --kernel bios_v$(VERSION)_serial=$(RELEASE_SERIAL_BUILD) \
	    $(foreach name,$(SHIPPED_EXTENSIONS),--extension $(SHIPPED_EXTENSIONS_DIR)/$(name)/$(name).dwarf.elf)
	python3 -I $(ROOT)/tools/make_xemu_disk.py $(RELEASE_DIST)/oxos_v$(VERSION).zip $(RELEASE_DIST)/oxos_v$(VERSION)_xemu_disk.zip
	cd $(RELEASE_DIST) && sha256sum oxos_v$(VERSION).zip oxos_sdk_v$(VERSION).zip oxos_v$(VERSION)_debug_symbols.zip oxos_v$(VERSION)_xemu_disk.zip \
	    zip/OXOS/bios/*.bin zip/OXOS/bios/serial_debug_bios/*.bin zip/OXOS/oxos_title_patches.ini zip/OXOS/apps/*.xbe

# The image to flash once for network boots (tools/netboot/README.md): its 2BL asks tools/netboot/netboot.py for a kernel at every power-on and boots its own (a
# serial-log build) when no PC answers.
NETBOOT_BUILD := $(OUT)/netboot
netboot:
	$(MAKE) BUILD=$(NETBOOT_BUILD) NETBOOT=1 SERIAL=1 SELFTEST=0 $(NETBOOT_BUILD)/bios_256k.bin $(NETBOOT_BUILD)/bios.bin

# The MCPX ROM dumper's payload (tools/mcpx_dump/README.md): a netboot image whose 2BL also sends the boot ROM.
MCPX_DUMP_BUILD := $(OUT)/mcpx_dump
mcpx_dump:
	$(MAKE) BUILD=$(MCPX_DUMP_BUILD) NETBOOT=1 MCPX_DUMP=1 SERIAL=1 SELFTEST=0 SPLASH= $(MCPX_DUMP_BUILD)/bios_256k.bin

# The kernel modules (spec/oxos_internal/43): KERNEL_MODULES_SRCS, compiled as the kernel is (the rules above) but linked into one image of their own at
# 0xB0000000 (XK_KERNEL_MODULES_BASE) against this kernel's addresses, then appended to the kernel image.
KERNEL_MODULES_OBJS := $(call KERNEL_OBJECT,$(KERNEL_MODULES_SRCS))
# The headers each module object includes, as the compiler listed them. Here, after the objects are named: where the kernel's own lists are read the name
# was still empty, so a header outside KERNEL_HEADERS (the SDK's oxos_sdk.h) did not rebuild a module that includes it.
-include $(KERNEL_MODULES_OBJS:.obj=.d)
KERNEL_MODULES := $(BUILD)/kernel_modules.exe
$(KERNEL_MODULES): $(KERNEL_MODULES_OBJS) $(BUILD)/oxoskrnl.exe $(ROOT)/tools/link_kernel_modules.py
	python3 -I $(ROOT)/tools/link_kernel_modules.py --kernel $(BUILD)/oxoskrnl.exe --map $(BUILD)/oxoskrnl.map \
	    --base 0xB0000000 --linker $(LD) --cc $(CC) --objcopy $(OBJCOPY) --gnu-objcopy $(GNU_OBJCOPY) --out $@ $(KERNEL_MODULES_OBJS)

SPLASH_ARGS = $(if $(wildcard $(SPLASH)),--splash $(SPLASH))
ifeq ($(IMAGE),base)
$(BUILD)/bios.bin: $(BUILD)/oxoskrnl.exe $(ROOT)/tools/mkbios.py $(wildcard $(SPLASH)) $(KERNEL_MODULES)
	python3 -I $(ROOT)/tools/mkbios.py --base $(BIOS_BASE) --mcpx-rom $(MCPX_ROM) \
	    --kernel $< --out $@ --flat-kernel $(BUILD)/oxoskrnl.flat.exe $(SPLASH_ARGS) --kernel-modules $(KERNEL_MODULES)
else
$(BUILD)/bios.bin: $(BUILD)/oxoskrnl.exe $(ROOT)/tools/mkbios.py $(wildcard $(SPLASH)) \
                   $(BOOT)/xcodes.bin $(BOOT)/bl.bin $(BOOT)/reset.bin $(KERNEL_MODULES)
	python3 -I $(ROOT)/tools/mkbios.py --open --xcodes $(BOOT)/xcodes.bin --loader $(BOOT)/bl.bin \
	    --reset $(BOOT)/reset.bin --cromwell $(CROMWELL_DIR) --kernel $< --out $@ \
	    --flat-kernel $(BUILD)/oxoskrnl.flat.exe $(SPLASH_ARGS) --kernel-modules $(KERNEL_MODULES) --version-text $(IMAGE_VERSION_TEXT) \
	    $(if $(filter 1,$(DEBUG)),--size 1M-large-kernel)
$(BUILD)/bios_256k.bin: $(BUILD)/oxoskrnl.exe $(ROOT)/tools/mkbios.py $(wildcard $(SPLASH)) \
                        $(BOOT)/xcodes.bin $(BOOT)/bl.bin $(BOOT)/reset.bin $(KERNEL_MODULES)
	python3 -I $(ROOT)/tools/mkbios.py --open --xcodes $(BOOT)/xcodes.bin --loader $(BOOT)/bl.bin \
	    --reset $(BOOT)/reset.bin --cromwell $(CROMWELL_DIR) --kernel $< --out $@ $(SPLASH_ARGS) --size 256K \
	    --kernel-modules $(KERNEL_MODULES) --version-text $(IMAGE_VERSION_TEXT)
endif

$(XDASH_HDD):
	python3 -I $(ROOT)/tools/fetch.py $(XDASH_URL)/LICENSE \
	    3c4d8c95fdcd47f61e106f1e597d8c9db37a57193d0239346edcbc9f4f2334f6 $(XDASH_DIR)/LICENSE
	python3 -I $(ROOT)/tools/fetch.py $(XDASH_URL)/xbox_hdd.qcow2 \
	    00d7df7a2bc235f8801764f00b7f40e194d1e392f7a9619d6b2396c89770f6dd $@
$(TEST_HDD): $(XDASH_HDD) ../tests/make_test_disk.py
	python3 -I ../tests/make_test_disk.py $(XDASH_HDD) $@

hdd_image: $(XDASH_HDD) $(TEST_HDD)

test: $(BUILD)/bios.bin $(TEST_TITLE).xbe $(HDD_FETCH)
	python3 -I $(ROOT)/tests/boot_test.py --bios $< $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) --map $(BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) \
	    --title $(TEST_TITLE).xbe --title-map $(TEST_TITLE).map $(if $(filter 1,$(SERIAL)),--serial)
	$(MAKE) test_dash test_relaunch test_fatal test_udf
	$(if $(MCPX_ROM),$(MAKE) test_mcpx)

# 48-bit addressing (spec/oxos_internal/04_lba48.md): the self-tests on a 2 TB disk, a sparse copy of the test disk grown with tests/qcow2.py --grow and kept in
# xemu_state/oxos_xemu_lba48/ (a few MB on the host). The kernel writes test patterns either side of sector 0x0FFFFFFF and at the end of the disk; boot_test.py
# then finds each one at exactly LBA * 512 in the image and checks that the start of the disk is untouched. The image itself is never written (boot_test.py
# attaches a copy).
LBA48_STATE := $(ROOT)/xemu_state/oxos_xemu_lba48
LBA48_HDD   := $(LBA48_STATE)/hdd.qcow2
$(LBA48_HDD): $(HDD_FETCH)
	mkdir -p $(LBA48_STATE)
	python3 -I $(ROOT)/tests/qcow2.py --grow $(HDD_IMAGE) $@ 2T
test_lba48: $(BUILD)/bios.bin $(TEST_TITLE).xbe $(LBA48_HDD)
	python3 -I $(ROOT)/tests/boot_test.py --bios $< $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) --map $(BUILD)/oxoskrnl.map \
	    --hdd $(LBA48_HDD) --title $(TEST_TITLE).xbe --title-map $(TEST_TITLE).map

# exFAT disks (spec/oxos_internal/07_exfat_driver.md): the self-tests on a GPT disk with one exFAT volume (256 GB, 16 KB clusters, sparse), the test disk's C:
# and E: copied into /C and /E by tests/exfat.py; kept in xemu_state/oxos_xemu_exfat/. The partition starts at sector 34 with its FAT at disk sector 2048, as
# Ubuntu's Disks app lays it out (spec/oxos_internal/05 §4); OXOS's own format (partition at 2048) is booted by test_format and test_upload. The FATX suite then
# runs on E: as a folder of the volume, and tests/exfat.py and the host's fsck.exfat check the whole volume afterwards (checksums, chains, bitmap); on the
# source disk fsck.exfat must find the defects built into it (XkStale.stale's chain, the stale checksums in XkTorn and XkTornKept) and nothing else. E:\XkPartly.partly is a file a PC sized and did not
# fill (100 of its 3 000 bytes written). The disk is built again when tests/exfat.py or this file changes.
EXFAT_STATE := $(ROOT)/xemu_state/oxos_xemu_exfat
EXFAT_HDD   := $(EXFAT_STATE)/hdd.qcow2
# The files with built-in defects, made in the folder $(1), and tests/exfat.py's options that add them to E: (test_exfat and test_exfat_large).
define MAKE_EXFAT_TEST_FILES
	mkdir -p $(1)
	printf 'stale FAT tail test' > $(1)/stale.bin
	mkdir -p $(1)/torn && printf 'torn entry set test' > $(1)/torn/stuck.torn
	mkdir -p $(1)/torn_kept && printf 'torn entry set test' > $(1)/torn_kept/kept.torn
	head -c 3000 /dev/zero | tr '\0' u > $(1)/partly.bin
endef
EXFAT_TEST_FILES = --add /E/XkStale.stale=$(1)/stale.bin --add /E/XkTorn=$(1)/torn --add /E/XkPartly.partly=$(1)/partly.bin --add /E/XkTornKept=$(1)/torn_kept
$(EXFAT_HDD): $(HDD_FETCH) $(ROOT)/tests/exfat.py Makefile
	$(call MAKE_EXFAT_TEST_FILES,$(EXFAT_STATE))
	python3 -I $(ROOT)/tests/exfat.py --from-fatx $(HDD_IMAGE) $@ --size 256G --cluster 16K --part-start 34 $(call EXFAT_TEST_FILES,$(EXFAT_STATE))
# Then a cold boot of the disk the first run left, with the release kernel (no self-tests to format X: again): the title finds X:'s format from the first
# boot, kept in C:\OXOS\cache\oxos_cache_partitions.cache (spec/oxos_internal/05 §5).
test_exfat: $(BUILD)/bios.bin $(TEST_TITLE).xbe $(EXFAT_HDD)
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	rm -f $(EXFAT_STATE)/after_first_boot.qcow2
	python3 -I $(ROOT)/tests/boot_test.py --bios $< $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) --map $(BUILD)/oxoskrnl.map \
	    --hdd $(EXFAT_HDD) --title $(TEST_TITLE).xbe --title-map $(TEST_TITLE).map --keep-hdd $(EXFAT_STATE)/after_first_boot.qcow2
	python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin --map $(RELEASE_BUILD)/oxoskrnl.map \
	    --hdd $(EXFAT_STATE)/after_first_boot.qcow2 --title $(TEST_TITLE).xbe --title-map $(TEST_TITLE).map --kept-cache-format; \
	    status=$$?; rm -f $(EXFAT_STATE)/after_first_boot.qcow2; exit $$status

# Volumes past 16 TiB: test_exfat's first run on a 20 TiB disk (sparse: a few MB on the host) whose root, folders and files tests/exfat.py puts 16 TiB
# into the volume (--data-past), so every directory and file the dashboard and the self-tests read and write lies past 32 bits of 4 KB blocks, at disk
# sectors past 32 bits, with FAT entries past 4 GB into the FAT. Until 2026-12-12 the file cache numbered its blocks in 32 bits, and a block past 16 TiB
# was read from the place 16 TiB lower. The host's fsck.exfat is skipped (a copy of the volume would be larger than a file on ext4); tests/exfat.py's own
# checker reads the volume afterwards. Kept in xemu_state/oxos_xemu_exfat_large/.
EXFAT_LARGE_STATE := $(ROOT)/xemu_state/oxos_xemu_exfat_large
EXFAT_LARGE_HDD   := $(EXFAT_LARGE_STATE)/hdd.qcow2
$(EXFAT_LARGE_HDD): $(HDD_FETCH) $(ROOT)/tests/exfat.py Makefile
	$(call MAKE_EXFAT_TEST_FILES,$(EXFAT_LARGE_STATE))
	python3 -I $(ROOT)/tests/exfat.py --from-fatx $(HDD_IMAGE) $@ --size 20T --cluster 16K --part-start 34 --data-past 16T \
	    $(call EXFAT_TEST_FILES,$(EXFAT_LARGE_STATE))
test_exfat_large: $(BUILD)/bios.bin $(TEST_TITLE).xbe $(EXFAT_LARGE_HDD)
	python3 -I $(ROOT)/tests/boot_test.py --bios $< $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) --map $(BUILD)/oxoskrnl.map \
	    --hdd $(EXFAT_LARGE_HDD) --title $(TEST_TITLE).xbe --title-map $(TEST_TITLE).map

# With a real MCPX boot ROM (MCPX_ROM=...): the dashboard phase again, reached through the overflow trick.
test_mcpx: $(HDD_FETCH)
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin --mcpx-rom $(MCPX_ROM) \
	    --map $(RELEASE_BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) --no-disc --dash

# Kernel From Disk (spec/oxos_internal/54): the release kernel in flash hands the console to another OXOS image on the disk (a build of its own with another
# version, so the two kernels differ), which starts the dashboard; the boot record names both. Then the OXOS Loader started while OXOS runs (spec 55 §3):
# the release kernel in flash finds it as C:\xboxdash.xbe and starts it; its image's kernel takes the console, as it does under another BIOS, and starts
# the OXOS Boot Manager; and with [dashboard] listing the loader, the loader is passed over and the Boot Manager starts all the same.
HANDOVER_TEST_BUILD := $(OUT)/handover_test
test_kernel_from_disk: $(HDD_FETCH) $(XODK_READY)
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	$(MAKE) BUILD=$(HANDOVER_TEST_BUILD) SELFTEST=0 VERSION=0.0.1 $(HANDOVER_TEST_BUILD)/bios_256k.bin
	python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) \
	    --map $(HANDOVER_TEST_BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) --no-disc --kfd $(HANDOVER_TEST_BUILD)/bios_256k.bin
	$(MAKE) oxos_loader oxos_boot_manager
	python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) --map $(RELEASE_BUILD)/oxoskrnl.map \
	    --hdd $(HDD_IMAGE) --no-disc --loader $(OXOS_LOADER_XBE) --loader-dash $(XODK_DASH_SDK)/xodk_dash.xbe --loader-boot-manager $(OXOS_BOOT_MANAGER_XBE)
	python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) --map $(RELEASE_BUILD)/oxoskrnl.map \
	    --hdd $(HDD_IMAGE) --no-disc --loader $(OXOS_LOADER_XBE) --loader-dash $(XODK_DASH_SDK)/xodk_dash.xbe --loader-boot-manager $(OXOS_BOOT_MANAGER_XBE) \
	    --dash-order 'C:\xboxdash.xbe'

# The OXOS Loader (apps/oxos_loader, spec/oxos_internal/55) under a kernel that is not OXOS: STOCK_BIOS, a BIOS that starts unsigned XBEs (your own, never in
# the repo; a modified 4627 BIOS), with the MCPX boot ROM it needs (STOCK_MCPX_ROM), starts the loader (the release image built in) as C:\xboxdash.xbe; its
# kernel takes the console and, never starting the Xbox dashboard after the loader, starts the OXOS Boot Manager. Then the same with Kernel From Disk turned on
# and no Boot Manager on the disk: the loader's kernel boots the other build's image as a kernel in flash would, which starts XODK Dash. Then [dashboard]
# listing the loader itself (passed over: XODK Dash starts first), and listing only a missing one (No Dashboard Found).
test_oxos_loader: $(HDD_FETCH) $(XODK_READY)
	$(if $(and $(STOCK_BIOS),$(STOCK_MCPX_ROM)),,$(error test_oxos_loader needs STOCK_BIOS=... and STOCK_MCPX_ROM=...))
	$(MAKE) oxos_loader oxos_boot_manager
	$(MAKE) BUILD=$(HANDOVER_TEST_BUILD) SELFTEST=0 VERSION=0.0.1 $(HANDOVER_TEST_BUILD)/bios_256k.bin
	python3 -I $(ROOT)/tests/boot_test.py --bios $(STOCK_BIOS) --mcpx-rom $(STOCK_MCPX_ROM) --map $(RELEASE_BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) \
	    --no-disc --loader $(OXOS_LOADER_XBE) --loader-dash $(XODK_DASH_SDK)/xodk_dash.xbe --loader-boot-manager $(OXOS_BOOT_MANAGER_XBE)
	python3 -I $(ROOT)/tests/boot_test.py --bios $(STOCK_BIOS) --mcpx-rom $(STOCK_MCPX_ROM) --map $(HANDOVER_TEST_BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) \
	    --no-disc --loader $(OXOS_LOADER_XBE) --loader-dash $(XODK_DASH_SDK)/xodk_dash.xbe --kfd $(HANDOVER_TEST_BUILD)/bios_256k.bin
	python3 -I $(ROOT)/tests/boot_test.py --bios $(STOCK_BIOS) --mcpx-rom $(STOCK_MCPX_ROM) --map $(RELEASE_BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) \
	    --no-disc --loader $(OXOS_LOADER_XBE) --loader-dash $(XODK_DASH_SDK)/xodk_dash.xbe --dash-order 'C:\xboxdash.xbe'
	python3 -I $(ROOT)/tests/boot_test.py --bios $(STOCK_BIOS) --mcpx-rom $(STOCK_MCPX_ROM) --map $(RELEASE_BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) \
	    --no-disc --loader $(OXOS_LOADER_XBE) --loader-dash $(XODK_DASH_SDK)/xodk_dash.xbe --dash-order 'C:\evoxdash.xbe'

# Dashboard phase: a build without self-tests, booted without a disc, so C:\xboxdash.xbe is launched.
test_dash: $(HDD_FETCH)
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) \
	    --map $(RELEASE_BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) --no-disc --dash
	# ... with EvoX installed (C:\evoxdash.xbe) but no [dashboard] in C:\OXOS\oxos_settings.ini: still the Xbox dashboard, as stock (spec/oxos_internal/19).
	python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) \
	    --map $(RELEASE_BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) --no-disc --dash --evox
	# ... with EvoX installed and listed first: EvoX.
	python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) \
	    --map $(RELEASE_BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) --no-disc --dash --evox --dash-order 'C:\evoxdash.xbe,C:\Dashboard\default.xbe'
	# ... with an EvoX whose file ends in the middle of a section (an interrupted upload) listed first: refused, the Xbox dashboard starts.
	python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) \
	    --map $(RELEASE_BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) --no-disc --dash --evox --evox-cut --dash-order 'C:\evoxdash.xbe,C:\xboxdash.xbe'
	# ... and with [compatibility] allow_broken_xbe = yes: the cut file is loaded and started.
	python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) \
	    --map $(RELEASE_BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) --no-disc --dash --evox --evox-cut --allow-broken \
	    --dash-order 'C:\evoxdash.xbe,C:\xboxdash.xbe'
	# ... with C:\xboxdash.xbe moved to C:\Dashboard\default.xbe and listed after a missing EvoX: started from there.
	python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) \
	    --map $(RELEASE_BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) --no-disc --dash --xbl --dash-order 'C:\evoxdash.xbe,C:\Dashboard\default.xbe'

# Quick-reboot phase: the release build runs the kernel test title from a disc with relaunch.txt; it relaunches itself as media\second.xbe through a persisted
# LaunchDataPage and HalReturnToFirmware(2). On a 64 MB and a 128 MB console: the kernel still manages all the RAM after the quick reboots (spec/stock/09 §10).
# A third run puts C:\OXOS\oxos_settings.ini [launch_redirect] on the test disk: the relaunch must start the disc's redirected\second.xbe instead
# (spec/oxos_internal/33 §6).
test_relaunch: $(TEST_TITLE).xbe $(HDD_FETCH)
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	for run in "--memory 64" "--memory 128" "--memory 64 --redirect"; do \
	    python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) \
	        --map $(RELEASE_BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) --title $(TEST_TITLE).xbe \
	        --title-map $(TEST_TITLE).map --relaunch --boot-wait 1 $$run || exit 1; \
	done
	# ... and on the serial-log kernel, whose log shows what each boot does to the drives: brought up at the cold boot only (spec/stock/29 §3).
	$(MAKE) BUILD=$(SERIAL_BUILD) SELFTEST=0 SERIAL=1 $(SERIAL_BUILD)/bios.bin
	python3 -I $(ROOT)/tests/boot_test.py --bios $(SERIAL_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) \
	    --map $(SERIAL_BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) --title $(TEST_TITLE).xbe \
	    --title-map $(TEST_TITLE).map --relaunch --boot-wait 1 --memory 64 --serial

# The kernel extensions OXOS ships (kernel/extensions/NAME/, one folder each), built with the extension SDK as it ships, like anyone's extension, into
# build/kernel/extensions/NAME/; an extension's app (NAME/app/, an XODK app) is built too and copied there as NAME.xbe, and its settings (NAME/NAME.ini) as
# NAME.ini. oxos_trainers (Universal Trainers, spec/oxos_internal/37) gets its oxos_trainers.ini generated from the trainer pack instead.
SHIPPED_EXTENSIONS := $(notdir $(patsubst %/,%,$(wildcard extensions/*/)))
SHIPPED_EXTENSIONS_DIR := $(abspath $(ROOT)/build/kernel/extensions)
# OXOS's own extensions and the test extensions get debug symbols for crash dumps: NAME.dwarf.elf next to each .xos (sdk/oxos_extension.mk).
EXTENSION_SYMBOLS := OXOS_OBJCOPY=$(OBJCOPY) OXOS_GNU_OBJCOPY=$(GNU_OBJCOPY) OXOS_SOURCE_ROOT=$(abspath $(ROOT))
extensions: $(XODK_READY)
	$(MAKE) -C $(ROOT)/sdk
	set -e; for name in $(SHIPPED_EXTENSIONS); do mkdir -p $(SHIPPED_EXTENSIONS_DIR)/$$name; \
	    $(MAKE) -C extensions/$$name $(EXTENSION_SYMBOLS) OXOS_OUT=$(SHIPPED_EXTENSIONS_DIR)/$$name; \
	    if [ -d extensions/$$name/app ]; then $(XODK_ENV) $(MAKE) -C extensions/$$name/app -j8; \
	        cp $(SHIPPED_EXTENSIONS_DIR)/$$name/app/xbox/default.xbe $(SHIPPED_EXTENSIONS_DIR)/$$name/$$name.xbe; fi; \
	    if [ -f extensions/$$name/$$name.ini ]; then cp extensions/$$name/$$name.ini $(SHIPPED_EXTENSIONS_DIR)/$$name/; fi; done
	python3 -I $(ROOT)/tools/gen_trainers_ini.py $(ROOT)/third_party/xbox_trainers $(SHIPPED_EXTENSIONS_DIR)/oxos_trainers/oxos_trainers.ini

# Kernel extensions (spec/oxos_internal/34 §9.3): the test extensions (tests/extensions), the SDK's examples and the shipped extensions, built with the SDK as
# it ships (build/sdk/oxos_sdk/), and an oxos_extensions.ini on the test disk; the relaunch's three launches must keep their state pages, run their hooks,
# events, RunLoops and Unloads (and log a slow RunLoop in C:\OXOS\log\extensions.log), and leave out the ones that fail, are refused or are not listed. The
# SDK's import definitions are brought up to date with exports.txt first (sdk/src/oxoskrnl.def, committed with it when they change). It boots twice: the
# relaunch (media\second.xbe) as the same build of the test title, which gets no second trainer menu, then as another build (--other-build), which gets one
# (spec/oxos_internal/37 §7.5b).
TEST_EXTENSIONS_DIR := $(abspath $(ROOT)/build/tests/extensions)
test_extensions: $(TEST_TITLE).xbe $(HDD_FETCH)
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	python3 -I $(ROOT)/tools/gen_oxos_sdk.py exports.txt src $(ROOT)/sdk/src/oxoskrnl.def $(ROOT)/sdk/include/oxos_kernel.h \
	    $(ROOT)/sdk/src/kernel_table_check.c $(ROOT)/sdk/src/oxos_c_library.cpp
	$(MAKE) -C $(ROOT)/sdk
	mkdir -p $(TEST_EXTENSIONS_DIR)
	$(MAKE) -C $(ROOT)/tests/extensions $(EXTENSION_SYMBOLS) OXOS_OUT=$(TEST_EXTENSIONS_DIR)
	cp $(ROOT)/build/sdk/examples/*/*.xos $(TEST_EXTENSIONS_DIR)/
	$(MAKE) extensions
	cp $(SHIPPED_EXTENSIONS_DIR)/*/*.xos $(SHIPPED_EXTENSIONS_DIR)/*/*.xbe $(TEST_EXTENSIONS_DIR)/
	for build in "" --other-build; do \
	    python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) \
	        --map $(RELEASE_BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) --title $(TEST_TITLE).xbe \
	        --title-map $(TEST_TITLE).map --relaunch --boot-wait 1 --memory 64 --extensions $(TEST_EXTENSIONS_DIR) $$build || exit 1; \
	done

# Video encoder phase: the encoder tables must be what tools/gen_av_tables.py makes from the specs (spec/stock/18-20); then the release build on each encoder
# xemu can present (Conexant, Focus, Xcalibur): the bus probe finds it, XboxHardwareInfo reports it, and the dashboard's mode set programs it (Conexant and
# Focus registers read back as written; the Xcalibur's writes are compared with spec/stock/20); then the self-test build on each encoder, whose boot self-test
# sets 15 mode words and the encoder options and checks them.
test_encoders: $(HDD_FETCH)
	@python3 -I $(ROOT)/tools/gen_av_tables.py --check src/hardware/video/video_modes.inc || { echo "src/hardware/video/video_modes.inc is stale: run tools/gen_av_tables.py --out src/hardware/video/video_modes.inc"; exit 1; }
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	for e in conexant focus xcalibur; do python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin \
	    $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) --map $(RELEASE_BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) --no-disc \
	    --encoder $$e --boot-wait 2 || exit 1; done
	$(MAKE) $(BUILD)/bios.bin
	for e in conexant focus xcalibur; do python3 -I $(ROOT)/tests/boot_test.py --bios $(BUILD)/bios.bin \
	    $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) --map $(BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) --no-disc \
	    --encoder $$e --boot-wait 2 || exit 1; done

# Fatal-error phase: no hard disk, so the disk driver reports a fatal error (EEPROM history, code on screen).
test_fatal:
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) \
	    --map $(RELEASE_BUILD)/oxoskrnl.map --no-disc --fatal --boot-wait 2

# Formatting at boot (spec/oxos_internal/30 §4): a new blank 16 GB disk (5 s countdown; 30 s in a numbered release: VERSION=X.Y.Z, so the regression tests the
# release it was built for), a blank one with the partition delete's marker asking for 0 s, and a PC disk (MBR, NTFS; 5 s, 30 s); each is formatted, then,
# with no dashboard on it, the upload server starts (no network link in these runs: it waits for one).
FORMAT_TEST = python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin \
    $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) --map $(RELEASE_BUILD)/oxoskrnl.map --no-disc --blank-hdd 16 --boot-wait 2 \
    $(if $(VERSION),--countdown 30)
test_format: $(HDD_FETCH)
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	$(FORMAT_TEST)
	$(FORMAT_TEST) --blank-marker 0
	$(FORMAT_TEST) --foreign
	$(FORMAT_TEST) --blank-marker 0 --x-at-error
	# ... and from a running title (tests/format_from_title_test.py): the test extension format_now calls oxos_disk_format on the dashboard disk, on the
	# serial-log kernel; then again without the kernel modules' cache, where the call must fail and leave the disk alone.
	$(MAKE) BUILD=$(SERIAL_BUILD) SELFTEST=0 SERIAL=1 $(SERIAL_BUILD)/bios.bin
	$(MAKE) -C $(ROOT)/sdk
	mkdir -p $(TEST_EXTENSIONS_DIR)
	$(MAKE) -C $(ROOT)/tests/extensions $(EXTENSION_SYMBOLS) OXOS_OUT=$(TEST_EXTENSIONS_DIR)
	python3 -I $(ROOT)/tests/format_from_title_test.py --bios $(SERIAL_BUILD)/bios.bin --format-now $(TEST_EXTENSIONS_DIR)/format_now.xos

# The upload server (spec/oxos_internal/31): a blank disk formatted at once (exFAT), no dashboard on it, so the kernel serves the upload page; the test uploads
# a file and the FTP server's XBE through xemu's NAT network and launches it. Then the same on two FATX disks (copies), opened with X held during the splash:
# the 8 GB dashboard disk (no F:), and that disk grown to 16 GB with an empty F: (tests/fatx.py --format-f; kept in xemu_state/oxos_xemu_fatx16/). Last, a
# disk with junk in sector 0, taken for FATX: Format Disk makes it exFAT, and after the reboot it takes an upload (spec/oxos_internal/31 §3).
FATX16_STATE := $(ROOT)/xemu_state/oxos_xemu_fatx16
FATX16_HDD   := $(FATX16_STATE)/hdd.qcow2
$(FATX16_HDD): $(XDASH_HDD)
	mkdir -p $(FATX16_STATE)
	python3 -I $(ROOT)/tests/qcow2.py --grow $(XDASH_HDD) $(FATX16_STATE)/grown.qcow2 16G
	python3 -I $(ROOT)/tests/fatx.py $(FATX16_STATE)/grown.qcow2 --format-f --out $@
	rm -f $(FATX16_STATE)/grown.qcow2
UPLOAD_FATX_TEST = python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin \
    $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) --map $(RELEASE_BUILD)/oxoskrnl.map --no-disc --boot-wait 2 \
    --upload 18080 --upload-xbe $(XODK_DASH_XBE)
# XODK Dash is made from the recipe: XODK_DASH_XBE is defined further down, so as a prerequisite here it would be empty (a fresh tree failed without it).
test_upload: $(XDASH_HDD) $(FATX16_HDD)
	$(MAKE) xodk_dash
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	$(FORMAT_TEST) --blank-marker 0 --upload 18080 --upload-xbe $(XODK_DASH_XBE)
	$(UPLOAD_FATX_TEST) --hdd $(XDASH_HDD)
	$(UPLOAD_FATX_TEST) --hdd $(FATX16_HDD)
	$(FORMAT_TEST) --junk --upload 18080

# UDF phase (milestone 8): the self-test build with a UDF disc (tests/mkudf.py) instead of the XISO. Then a title on the release build reads that disc
# (tests/dvd_video_title), from a FATX and an exFAT disk: UDF, a kernel module, is there while the title has the disc mounted and gone after it
# (spec/oxos_internal/43 §3); with a game disc in the drive it is never loaded, with a data disc it is given back at once. The
# title's rules are further down, with XODK's.
test_udf: $(BUILD)/bios.bin $(HDD_FETCH)
	python3 -I $(ROOT)/tests/boot_test.py --bios $(BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) --map $(BUILD)/oxoskrnl.map \
	    --hdd $(HDD_IMAGE) --udf --boot-wait 4
	$(MAKE) dvd_video_title
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	for options in "" --exfat --game-disc --data-disc; do \
	    python3 -I $(ROOT)/tests/dvd_video_test.py --bios $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) \
	        --xbe $(APPS_BUILD)/tests/dvd_video_title/xbox/default.xbe --hdd $(HDD_IMAGE) $$options || exit 1; \
	done

# Interactive: boot the release BIOS in xemu; optional ISO=path/to/game.iso. The HDD copy and EEPROM persist in STATE (saves and settings survive; made from
# PLAY_HDD the first time, which is never written): FRESH=1 starts it over, STATE= (empty) uses a throwaway copy. Display, by default widescreen in a 1920x1080
# window at twice the render resolution: WIDE=0 (no EEPROM widescreen flag; a flag already saved in STATE stays until FRESH=1 or the dashboard clears it),
# ASPECT=auto|native|4x3|16x9 (xemu's picture aspect; auto follows the widescreen signal each game sends), SIZE= (window size), SCALE=1..10, FULL=1 (full
# screen). HD=1: the HDTV AV pack and the EEPROM's 480p/720p/1080i flags (HD=480p,720p for a subset), so titles use their HD modes. ENCODER=focus or xcalibur:
# the video encoder xemu presents (default conexant).
# PLAY_HDD: the disk image the run targets start from, by default the stock Microsoft dashboard image when you have one (its Settings set up video modes, clock,
# language); the tests keep using HDD_IMAGE. One state directory per image, so switching images never mixes saves.
PLAY_HDD    ?= $(firstword $(wildcard $(ROOT)/xbox_files/hdd/msdash.qcow2) $(HDD_IMAGE))
# Each xemu instance keeps its state (hard-disk copy, EEPROM) in xemu_state/<bios>_<INSTANCE>: oxos_xemu (the default xemu_dashboard.qcow2), oxos_msdash
# (xbox_files/hdd/msdash.qcow2), or INSTANCE=name for any other disk (default: its file name); stock_<INSTANCE> for make run_stock.
INSTANCE    ?= $(if $(filter $(XDASH_HDD),$(abspath $(PLAY_HDD))),xemu,$(if $(findstring msdash,$(notdir $(PLAY_HDD))),msdash,$(subst -,_,$(basename $(notdir $(PLAY_HDD))))))
STATE       ?= $(ROOT)/xemu_state/oxos_$(INSTANCE)
# run_stock with another BIOS (BIOS_BASE=...): BIOS_NAME names its state, e.g. BIOS_NAME=evox -> evox_<INSTANCE>.
BIOS_NAME   ?= stock
STATE_STOCK ?= $(ROOT)/xemu_state/$(BIOS_NAME)_$(INSTANCE)
PLAY_FETCH   = $(filter $(XDASH_HDD),$(PLAY_HDD))
WIDE        ?= 1
SIZE        ?= 1920x1080
SCALE       ?= 2
ASPECT      ?= auto
RUN_OPTS     = --hdd $(PLAY_HDD) $(if $(ISO),--iso $(ISO)) $(if $(FRESH),--fresh) $(if $(filter 1,$(WIDE)),--widescreen) \
               $(if $(HD),--hd $(if $(filter 1,$(HD)),,$(HD))) $(if $(ENCODER),--encoder $(ENCODER)) \
               $(if $(MEMORY),--memory $(MEMORY)) \
               $(if $(ASPECT),--aspect $(ASPECT)) \
               $(if $(SIZE),--size $(SIZE)) $(if $(SCALE),--scale $(SCALE)) $(if $(FULL),--fullscreen)
run: $(PLAY_FETCH)
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	python3 -I $(ROOT)/tools/run.py $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) $(if $(STATE),--state $(STATE)) $(RUN_OPTS)

# The same with the debug serial port (spec/oxos_internal/03_debug_serial.md), whose output is printed in this terminal. No import tracing, so titles see the
# memory of a release build (plus the serial code); also the build to flash for troubleshooting on hardware.
run_trace_basic: $(PLAY_FETCH)
	$(MAKE) BUILD=$(TRACE_BASIC_BUILD) SELFTEST=0 SERIAL=1 $(TRACE_BASIC_BUILD)/bios.bin
	python3 -I $(ROOT)/tools/run.py $(TRACE_BASIC_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) $(if $(STATE),--state $(STATE)) $(RUN_OPTS) --serial

# Source-level debugging: the same as run_trace_basic with the debug kernel (DEBUG=1) and xemu's GDB server on localhost:$(GDB_PORT), paused at power-on. Attach
# with gdb-multiarch (symbols: $(DEBUG_BUILD)/oxoskrnl.elf, plus an app's own); tools/debug_app.py does the same for an XODK app, and tools/vscode/ sets it up
# for VS Code.
GDB_PORT    ?= 1234
run_gdb: $(PLAY_FETCH)
	$(MAKE) BUILD=$(DEBUG_BUILD) SELFTEST=0 SERIAL=1 DEBUG=1 $(DEBUG_BUILD)/bios.bin
	@echo "attach from another terminal: gdb-multiarch $(CURDIR)/$(DEBUG_BUILD)/oxoskrnl.elf -ex 'target remote localhost:$(GDB_PORT)'"
	python3 -I $(ROOT)/tools/run.py $(DEBUG_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) $(if $(STATE),--state $(STATE)) $(RUN_OPTS) \
	    --serial --gdb $(GDB_PORT)

# Import tracing: the same as run_trace_basic, plus a record of the title's last 32768 kernel calls. They are dumped by themselves when the kernel reports a
# crash and when xemu is closed (the last 30 in this terminal, all of them in $(TRACE_BUILD)/dumps/); at any other time, `make print_trace_dump` in another
# terminal prints them (tools/trace.py; LAST=N calls, ONLY=Name,Name, ALL=1 shows the common calls too). TRACE=2 (default) keeps the record above 64 MB, with
# xemu set to 128 MB, so titles get the memory of a release build (Halo 2 needs it) and the calls from before a quick reboot are kept. TRACE=1 keeps it in the
# console's 64 MB (2 MB less for the title). Each mode has its own build folder, because make does not rebuild when only the flags change; pass the same TRACE
# to print_trace_dump.
TRACE       ?= 2
TRACE_BUILD := $(OUT)/trace_full$(if $(filter 1,$(TRACE)),-64mb)
run_trace_full: $(PLAY_FETCH)
	$(MAKE) BUILD=$(TRACE_BUILD) SELFTEST=0 TRACE_IMPORTS=$(TRACE) SERIAL=1 $(TRACE_BUILD)/bios.bin
	python3 -I $(ROOT)/tools/run.py $(TRACE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) $(if $(STATE),--state $(STATE)) $(RUN_OPTS) \
	    --serial --qmp $(TRACE_BUILD)/qmp.sock $(if $(filter 2,$(TRACE)),--memory 128) \
	    --trace-map $(TRACE_BUILD)/oxoskrnl.map --dump-dir $(TRACE_BUILD)/dumps

print_trace_dump:
	python3 -I $(ROOT)/tools/trace.py --qmp $(TRACE_BUILD)/qmp.sock --map $(TRACE_BUILD)/oxoskrnl.map \
	    --exports exports.txt $(if $(LAST),--last $(LAST)) $(if $(ONLY),--only $(ONLY)) $(if $(filter 1,$(ALL)),--all)

$(XODK_UNPACKED)/xodk/xodk.mk:
	set -e; [ -f $(XODK_ZIP) ] || curl -fsSL --connect-timeout 20 --max-time 600 -o $(XODK_ZIP) $(XODK_URL) || \
	    timeout 600 gh release download v$(XODK_VERSION) --repo kooscode/xodk --pattern $(XODK_ASSET).zip --output $(XODK_ZIP)
	echo "$(XODK_SHA256)  $(XODK_ZIP)" | sha256sum -c --quiet || { rm -f $(XODK_ZIP); echo "$(XODK_ZIP): not XODK v$(XODK_VERSION) (sha256)"; exit 1; }
	rm -rf $(XODK_UNPACKED)
	unzip -q -o $(XODK_ZIP) -d $(ROOT)/third_party
	test -f $@ && touch $@
xodk: $(XODK_READY)

# Controller input test (tests/controller_test_title): a virtual uinput gamepad presses every input and the title reports what it received.
# CONTROLLER_BIOS=stock compares with the reference BIOS.
CONTROLLER_BIOS ?= ours
CONTROLLER_DIR  := $(ROOT)/tests/controller_test_title
CONTROLLER_XBE  := $(APPS_BUILD)/tests/controller_test_title/xbox/default.xbe
CONTROLLER_ISO  := $(APPS_BUILD)/tests/controller_test_title/controller_test_title.iso

$(CONTROLLER_XBE): $(XODK_READY) $(XODK_APP_FILES) $(CONTROLLER_DIR)/controller_test_title.cpp $(CONTROLLER_DIR)/Makefile
	$(XODK_ENV) $(MAKE) -C $(CONTROLLER_DIR) -j8
$(CONTROLLER_ISO): $(CONTROLLER_XBE) $(ROOT)/tests/mkxiso.py
	python3 -I $(ROOT)/tests/mkxiso.py $@ --add default.xbe=$<

# Image test title (tests/image_test_title, XODK): a picture decoded on the console, a status panel and the front LED changing once a second: the kernel, a
# title and video work. make image_test builds its disc image (PICTURE=other.jpg for another picture); make run_image_test boots it in xemu with the release
# BIOS (RUN_OPTS as make run).
IMAGE_TEST_DIR := $(ROOT)/tests/image_test_title
IMAGE_TEST_XBE := $(APPS_BUILD)/tests/image_test_title/xbox/default.xbe
IMAGE_TEST_ISO := $(APPS_BUILD)/tests/image_test_title/image_test.iso
PICTURE        ?= $(IMAGE_TEST_DIR)/picture.jpg
$(IMAGE_TEST_XBE): $(XODK_READY) $(XODK_APP_FILES) $(IMAGE_TEST_DIR)/image_test.cpp $(IMAGE_TEST_DIR)/Makefile $(IMAGE_TEST_DIR)/picture.jpg
	$(XODK_ENV) $(MAKE) -C $(IMAGE_TEST_DIR) -j8
$(IMAGE_TEST_ISO): $(IMAGE_TEST_XBE) $(PICTURE) $(ROOT)/tests/mkxiso.py FORCE
	python3 -I $(ROOT)/tests/mkxiso.py $@ --add default.xbe=$< --add picture.jpg=$(PICTURE)
image_test: $(IMAGE_TEST_ISO)
run_image_test: $(IMAGE_TEST_ISO) $(PLAY_FETCH)
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	python3 -I $(ROOT)/tools/run.py $(RELEASE_BUILD)/bios.bin --iso $(IMAGE_TEST_ISO) $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) $(RUN_OPTS)

test_controller: $(CONTROLLER_ISO) $(HDD_FETCH)
	$(if $(filter stock,$(CONTROLLER_BIOS)),,$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin)
	$(if $(filter stock,$(CONTROLLER_BIOS)),,$(MAKE) extensions)
	python3 -I $(ROOT)/tests/controller_test.py --bios $(if $(filter stock,$(CONTROLLER_BIOS)),$(BIOS_BASE),$(RELEASE_BUILD)/bios.bin) \
		$(if $(filter stock,$(CONTROLLER_BIOS)),--mcpx-rom $(STOCK_MCPX),$(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM))) \
		--hdd $(HDD_IMAGE) --iso $(CONTROLLER_ISO) $(if $(filter stock,$(CONTROLLER_BIOS)),,--igs $(SHIPPED_EXTENSIONS_DIR)/oxos_igs/oxos_igs.xos)

# The same through oxos_usb.xos (modern controllers in every title, spec/oxos_internal/50): the extension takes the USB controller over, and the title reads
# xemu's controller through its driver and the virtual controller it drives; the in-game shortcuts then check that the kernel still gets the pads' reports.
# Then a title that stops and starts its USB driver (tests/usb_restart_title), without the extension and through it. XODK up to 0.1.16-BETA does not find
# controllers again itself (its issue 18), so this part runs from the first XODK that does: its usb.hpp has IsStarted.
USB_RESTART_DIR := $(ROOT)/tests/usb_restart_title
USB_RESTART_XBE := $(APPS_BUILD)/tests/usb_restart_title/xbox/default.xbe
USB_RESTART_ISO := $(APPS_BUILD)/tests/usb_restart_title/usb_restart_title.iso
$(USB_RESTART_XBE): $(XODK_READY) $(XODK_APP_FILES) $(USB_RESTART_DIR)/usb_restart_title.cpp $(USB_RESTART_DIR)/Makefile
	$(XODK_ENV) $(MAKE) -C $(USB_RESTART_DIR) -j8
$(USB_RESTART_ISO): $(USB_RESTART_XBE) $(ROOT)/tests/mkxiso.py
	python3 -I $(ROOT)/tests/mkxiso.py $@ --add default.xbe=$<

test_usb: $(CONTROLLER_ISO) $(USB_RESTART_ISO) $(HDD_FETCH)
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	$(MAKE) extensions
	python3 -I $(ROOT)/tests/controller_test.py --bios $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) --hdd $(HDD_IMAGE) \
		--iso $(CONTROLLER_ISO) --igs $(SHIPPED_EXTENSIONS_DIR)/oxos_igs/oxos_igs.xos --usb $(SHIPPED_EXTENSIONS_DIR)/oxos_usb/oxos_usb.xos \
		--remote-pad $(SHIPPED_EXTENSIONS_DIR)/oxos_gdb/oxos_gdb.xos
	if grep -q IsStarted $(XODK_SDK)/include/xodk/input/usb.hpp; then \
	    python3 -I $(ROOT)/tests/usb_restart_test.py --bios $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) --hdd $(HDD_IMAGE) \
	        --iso $(USB_RESTART_ISO) && \
	    python3 -I $(ROOT)/tests/usb_restart_test.py --bios $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) --hdd $(HDD_IMAGE) \
	        --iso $(USB_RESTART_ISO) --usb $(SHIPPED_EXTENSIONS_DIR)/oxos_usb/oxos_usb.xos; \
	else echo "  SKIPPED: USB restart (XODK $(XODK_VERSION) does not find controllers again after a stop)"; fi

# Run an XBE from the hard disk, e.g. a homebrew app copied to F: on an exFAT disk: a disc with the XBE launcher (tools/xbe_launcher, XODK) and launch.txt = XBE
# boots, and the launcher starts that XBE the way a dashboard does (the XBE then runs from the disk, with D: its folder). XBE='F:\apps\demo\default.xbe'
# (quoted, for the backslashes).
# The disk: xemu_state/oxos_exfat/hdd.qcow2, an exFAT copy of PLAY_HDD made the first time (mount it on the PC to copy files in; unmount it before running), or
# STATE=... for another state folder. run_trace_xbe is the same with the trace build (run_trace_full): the debug serial port in this terminal, the kernel call
# record dumped on a crash.
LAUNCHER_DIR := $(ROOT)/tools/xbe_launcher
LAUNCHER_XBE := $(APPS_BUILD)/tools/xbe_launcher/xbox/default.xbe
XBE_STATE    := $(if $(filter command line,$(origin STATE)),$(STATE),$(ROOT)/xemu_state/oxos_exfat)

$(LAUNCHER_XBE): $(XODK_READY) $(XODK_APP_FILES) $(LAUNCHER_DIR)/xbe_launcher.cpp $(LAUNCHER_DIR)/Makefile
	$(XODK_ENV) $(MAKE) -C $(LAUNCHER_DIR) -j8

xbe_disc: $(LAUNCHER_XBE) $(PLAY_FETCH)
	@test -n '$(XBE)' || { printf '%s\n' "usage: make run_xbe (or run_trace_xbe) XBE='F:\\apps\\demo\\default.xbe' [STATE=...]"; exit 1; }
	@test -f $(XBE_STATE)/hdd.qcow2 || { mkdir -p $(XBE_STATE) && \
	    python3 -I $(ROOT)/tests/exfat.py --from-fatx $(PLAY_HDD) $(XBE_STATE)/hdd.qcow2 --size 256G --cluster 16K; }
	@echo "disk: $(XBE_STATE)/hdd.qcow2"
	@python3 -I $(ROOT)/tests/exfat.py --has $(XBE_STATE)/hdd.qcow2 '$(XBE)'; r=$$?; \
	    if [ $$r = 1 ]; then printf '%s\n' "$(XBE) is not on that disk (STATE=... picks another state folder)"; \
	        echo "F: holds:"; python3 -I $(ROOT)/tests/exfat.py --ls $(XBE_STATE)/hdd.qcow2 /F | grep . || echo "  (nothing)"; exit 1; fi
	@mkdir -p $(OUT)/run_xbe
	python3 -I $(ROOT)/tests/mkxiso.py $(OUT)/run_xbe/launcher.iso --add default.xbe=$(LAUNCHER_XBE) --text 'launch.txt=$(XBE)'

run_xbe: xbe_disc
	$(MAKE) run ISO=$(OUT)/run_xbe/launcher.iso STATE=$(XBE_STATE)

run_trace_xbe: xbe_disc
	$(MAKE) run_trace_full ISO=$(OUT)/run_xbe/launcher.iso STATE=$(XBE_STATE)

# Disc images (spec/oxos_internal/16_virtual_discs.md): XODK's ISO launcher (the pinned XODK download's tools/isonator/isonator_launcher.xbe; XODK's isonator,
# bin/isonator.py, makes game folders from images with it) mounts an image from the hard disk as the console's disc and starts its game. make test_iso: the release build boots a disc with the launcher; the image (the kernel test title, relaunch variant) is on an exFAT disk's
# F:\titles, as one .iso, a split .1.iso/.2.iso pair, a .cci and an image over 4 GB; the title runs from it, relaunches itself and ends in the dashboard. make
# run_iso ISO='F:\titles\Halo 2.iso' boots the launcher in xemu for an image on the run_xbe disk.
ISO_LAUNCHER_XBE := $(XODK_SDK)/tools/isonator/isonator_launcher.xbe
ISO_KINDS ?= plain split cci splitcci large

$(ISO_LAUNCHER_XBE): $(XODK_READY)
	@test -f $@ || { echo "XODK $(XODK_VERSION) has no ISO launcher ($@)" >&2; exit 1; }
iso_launcher: $(ISO_LAUNCHER_XBE)

# Title launcher (tools/title_launcher, XODK): lists F:\games, F:\titles (and game folders) and F:\Applications and starts a disc image (mounted) or an XBE
# chosen with the controller. make title_launcher builds build/tools/title_launcher/xbox/default.xbe.
TITLE_LAUNCHER_DIR := $(ROOT)/tools/title_launcher
TITLE_LAUNCHER_XBE := $(APPS_BUILD)/tools/title_launcher/xbox/default.xbe
$(TITLE_LAUNCHER_XBE): $(XODK_READY) $(XODK_APP_FILES) $(TITLE_LAUNCHER_DIR)/title_launcher.cpp $(TITLE_LAUNCHER_DIR)/Makefile
	$(XODK_ENV) $(MAKE) -C $(TITLE_LAUNCHER_DIR) -j8
title_launcher: $(TITLE_LAUNCHER_XBE)

# Disk report (tools/disk_report, XODK): reads the hard disk's sectors and writes OXOS_disk_report.zip for diagnosing a disk OXOS does not mount.
# make disk_report builds build/tools/disk_report/xbox/default.xbe.
DISK_REPORT_DIR := $(ROOT)/tools/disk_report
DISK_REPORT_XBE := $(APPS_BUILD)/tools/disk_report/xbox/default.xbe
$(DISK_REPORT_XBE): $(XODK_READY) $(XODK_APP_FILES) $(DISK_REPORT_DIR)/disk_report.cpp $(DISK_REPORT_DIR)/disk_probe.cpp $(DISK_REPORT_DIR)/disk_probe.h $(DISK_REPORT_DIR)/Makefile
	$(XODK_ENV) $(MAKE) -C $(DISK_REPORT_DIR) -j8
disk_report: $(DISK_REPORT_XBE)

# OXOS's apps (apps/, XODK; C:\OXOS\apps\ on the console, OXOS\apps\ in the release zip). make apps builds them all.
# XODK Dash, the FTP server and debug dashboard (C:\OXOS\apps\xodk_dash.xbe, from the pinned XODK download: its tools/xodk_dash/): make xodk_dash puts it
# and its settings in build/apps/xodk_dash/ as a title folder; netboot.py IMAGE --title build/apps/xodk_dash --title-name xodk_dash runs it.
# Its settings are XODK's, with C:\OXOS as the second title folder (after title_folder1), so the TITLES tab lists OXOS's apps (the Boot Manager)
# (user, 2026-12-05).
$(XODK_DASH_XBE): $(XODK_READY)
	mkdir -p $(XODK_DASH_DIR)
	cp $(XODK_DASH_SDK)/xodk_dash.xbe $@
	awk '{ print } /^title_folder1 *=/ { print "title_folder2 = C:\\OXOS" }' $(XODK_DASH_SDK)/xodk_dash.ini > $(XODK_DASH_DIR)/xodk_dash.ini
	grep -q '^title_folder2 = C:\\OXOS' $(XODK_DASH_DIR)/xodk_dash.ini
xodk_dash: $(XODK_DASH_XBE)
# Any XODK app's debug build (XODK_DEBUG=yes, into build/<its folder>/debug: xbox/default.xbe, bin/main.elf for gdb), for VS Code's debug configurations:
# make xodk_app_debug APP=../kernel/extensions/oxos_trainers/app.
xodk_app_debug: $(XODK_READY)
	$(if $(APP),,$(error APP=path/to/app is missing))
	$(XODK_ENV) XODK_DEBUG=yes $(MAKE) -C $(abspath $(APP)) -j$(shell nproc)
# The boot video player (apps/oxos_boot_video) is below, after the video decoders it needs.

test_iso: $(ISO_LAUNCHER_XBE) $(TEST_TITLE).xbe $(HDD_FETCH)
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	set -e; for kind in $(ISO_KINDS); do \
	    python3 -I $(ROOT)/tests/boot_test.py --bios $(RELEASE_BUILD)/bios.bin $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) \
	        --map $(RELEASE_BUILD)/oxoskrnl.map --hdd $(HDD_IMAGE) --title $(TEST_TITLE).xbe \
	        --title-map $(TEST_TITLE).map --iso-launch $(ISO_LAUNCHER_XBE) --iso-kind $$kind --boot-wait 1; done

iso_disc: $(ISO_LAUNCHER_XBE) $(PLAY_FETCH)
	@test -n '$(ISO)' || { printf '%s\n' "usage: make run_iso ISO='F:\\titles\\Halo 2.iso' [STATE=...]"; exit 1; }
	@test -f $(XBE_STATE)/hdd.qcow2 || { mkdir -p $(XBE_STATE) && \
	    python3 -I $(ROOT)/tests/exfat.py --from-fatx $(PLAY_HDD) $(XBE_STATE)/hdd.qcow2 --size 256G --cluster 16K; }
	@mkdir -p $(OUT)/run_iso
	python3 -I $(ROOT)/tests/mkxiso.py $(OUT)/run_iso/launcher.iso --add default.xbe=$(ISO_LAUNCHER_XBE) --text 'iso.txt=$(ISO)'

run_iso: iso_disc
	$(MAKE) run ISO=$(OUT)/run_iso/launcher.iso STATE=$(XBE_STATE)

# Memory test (tests/memory_test_title, an XODK title): how much memory a title is given, as built (XBE flag "limit to 64 MB") and with the flag cleared.
# MEMORY=128 for a 128 MB console; MEMORY_BIOS=... (with MCPX_ROM=...) runs another BIOS instead of the release build, e.g. for comparison.
MEMORY_DIR  := $(ROOT)/tests/memory_test_title
MEMORY_XBE  := $(APPS_BUILD)/tests/memory_test_title/xbox/default.xbe

$(MEMORY_XBE): $(XODK_READY) $(XODK_APP_FILES) $(MEMORY_DIR)/memory_test_title.cpp $(MEMORY_DIR)/Makefile
	$(XODK_ENV) $(MAKE) -C $(MEMORY_DIR) -j8

test_memory: $(MEMORY_XBE) $(HDD_FETCH)
	$(if $(MEMORY_BIOS),,$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin)
	python3 -I $(ROOT)/tests/memory_test.py --bios $(or $(MEMORY_BIOS),$(RELEASE_BUILD)/bios.bin) --xbe $(MEMORY_XBE) \
	    --both --memory $(or $(MEMORY),64) --hdd $(HDD_IMAGE) $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM))

# The DVD-video test title (tests/dvd_video_title), which test_udf runs.
DVD_VIDEO_DIR := $(ROOT)/tests/dvd_video_title
DVD_VIDEO_XBE := $(APPS_BUILD)/tests/dvd_video_title/xbox/default.xbe
$(DVD_VIDEO_XBE): $(XODK_READY) $(XODK_APP_FILES) $(DVD_VIDEO_DIR)/dvd_video_title.cpp $(DVD_VIDEO_DIR)/Makefile
	$(XODK_ENV) $(MAKE) -C $(DVD_VIDEO_DIR) -j8
dvd_video_title: $(DVD_VIDEO_XBE)

# Conformance (tests/conformance_title, an XODK title): the kernel calls titles make, run on a stock kernel and on OXOS, and what each returned compared
# (tests/conformance_test.py). make test_conformance runs the title on the release build and compares with the stock kernel's recorded answers
# (tests/conformance_title/stock_reference.json); the checks listed in expected_differences.txt may differ, those in skip_oxos.txt are left out
# (ONLY_CHECKS=id,id runs some). make conformance_reference records the stock kernel's answers again: STOCK_BIOS, a stock 4627 BIOS that starts unsigned
# XBEs (your own, never in the repo), with the MCPX boot ROM it needs (STOCK_MCPX_ROM); it leaves out the checks in skip_stock.txt.
CONFORMANCE_DIR := $(ROOT)/tests/conformance_title
CONFORMANCE_OUT := $(APPS_BUILD)/tests/conformance_title
CONFORMANCE_XBE := $(CONFORMANCE_OUT)/xbox/default.xbe

$(CONFORMANCE_XBE): $(XODK_READY) $(XODK_APP_FILES) $(wildcard $(CONFORMANCE_DIR)/*.cpp $(CONFORMANCE_DIR)/*.h) $(CONFORMANCE_DIR)/Makefile
	$(XODK_ENV) $(MAKE) -C $(CONFORMANCE_DIR) -j8

test_conformance: $(CONFORMANCE_XBE) $(HDD_FETCH)
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	python3 -I $(ROOT)/tests/conformance_test.py --bios $(RELEASE_BUILD)/bios.bin --xbe $(CONFORMANCE_XBE) --hdd $(HDD_IMAGE) \
	    $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) --reference $(CONFORMANCE_DIR)/stock_reference.json --expected $(CONFORMANCE_DIR)/expected_differences.txt \
	    --skip $(CONFORMANCE_DIR)/skip_oxos.txt --status-list $(CONFORMANCE_DIR)/stock_status_to_error.txt \
	    --save-status-list $(CONFORMANCE_OUT)/oxos_status_to_error.txt $(if $(ONLY_CHECKS),--only $(ONLY_CHECKS))

conformance_reference: $(CONFORMANCE_XBE) $(HDD_FETCH)
	$(if $(and $(STOCK_BIOS),$(STOCK_MCPX_ROM)),,$(error conformance_reference needs STOCK_BIOS=... and STOCK_MCPX_ROM=...))
	python3 -I $(ROOT)/tests/conformance_test.py --bios $(STOCK_BIOS) --mcpx-rom $(STOCK_MCPX_ROM) --xbe $(CONFORMANCE_XBE) --hdd $(HDD_IMAGE) \
	    --record $(CONFORMANCE_DIR)/stock_reference.json --skip $(CONFORMANCE_DIR)/skip_stock.txt \
	    --status-list $(CONFORMANCE_DIR)/stock_status_to_error.txt

# FATX disk layouts (spec/oxos_internal/45 §8, §9): large disks laid out and formatted as disk formatters do (tables with 48-bit entries,
# clusters up to 1 MB, F: or G: to the disk's end, a stale table at the end), each booted with the partition probe title (tests/partition_probe_title), which
# reports every partition's place and reads and writes a file on F: and G:.
PROBE_DIR := $(ROOT)/tests/partition_probe_title
PROBE_XBE := $(APPS_BUILD)/tests/partition_probe_title/xbox/default.xbe

$(PROBE_XBE): $(XODK_READY) $(XODK_APP_FILES) $(PROBE_DIR)/partition_probe_title.cpp $(PROBE_DIR)/Makefile
	$(XODK_ENV) $(MAKE) -C $(PROBE_DIR) -j8

test_fatx_layouts: $(PROBE_XBE) $(HDD_FETCH)
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	python3 -I $(ROOT)/tests/fatx_layout_test.py --bios $(RELEASE_BUILD)/bios.bin --xbe $(PROBE_XBE) --hdd $(HDD_IMAGE) \
	    $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) $(if $(ONLY_CASES),--only $(ONLY_CASES))

# The GDB stub (GDB=1 builds, kernel/src/debugger): tests/gdb_test.py boots a GDB_WAIT=1 kernel in xemu with the gdb test title (tests/gdb_test_title) on a
# disc and drives the stub over xemu's serial port as gdb does: the boot stop, Ctrl-C, a title breakpoint set before the title loads, threads, a step, a
# watchpoint, the title's access violation, attaching after the bug check, and the kernel's code left as it was.
GDB_BUILD      := $(OUT)/gdb_wait
GDB_TITLE_DIR   := $(ROOT)/tests/gdb_test_title
GDB_TITLE_BUILD := $(APPS_BUILD)/tests/gdb_test_title/debug
GDB_TITLE_XBE   := $(GDB_TITLE_BUILD)/xbox/default.xbe

$(GDB_TITLE_XBE): $(XODK_READY) $(XODK_APP_FILES) $(GDB_TITLE_DIR)/gdb_test_title.cpp $(GDB_TITLE_DIR)/Makefile
	$(XODK_ENV) XODK_DEBUG=yes $(MAKE) -C $(GDB_TITLE_DIR) -j8

test_gdb: $(GDB_TITLE_XBE) $(HDD_FETCH)
	$(MAKE) BUILD=$(GDB_BUILD) SELFTEST=0 DEBUG=1 GDB=1 GDB_WAIT=1 $(GDB_BUILD)/bios.bin
	python3 -I $(ROOT)/tests/gdb_test.py --bios $(GDB_BUILD)/bios.bin --map $(GDB_BUILD)/oxoskrnl.map --title $(GDB_TITLE_BUILD) \
	    --hdd $(HDD_IMAGE) $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM))
	# ... and a session in which the title uses up its stack: the double fault stops in gdb.
	python3 -I $(ROOT)/tests/gdb_test.py --bios $(GDB_BUILD)/bios.bin --map $(GDB_BUILD)/oxoskrnl.map --title $(GDB_TITLE_BUILD) \
	    --hdd $(HDD_IMAGE) --overflow $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM))

# The GDB debugger as a kernel extension (oxos_gdb.xos, kernel/extensions/oxos_gdb, spec/oxos_internal/51 §3): the release kernel with oxos_gdb.xos enabled
# on the test disk, its title waiting for gdb at its start; tests/gdb_test.py --extension drives the same session as test_gdb from there, through
# tools/gdb_bridge.py as gdb on the Modxo rig talks (--bridge).
GDB_EXTENSION := $(SHIPPED_EXTENSIONS_DIR)/oxos_gdb/oxos_gdb.xos
test_gdb_extension: $(GDB_TITLE_XBE) $(HDD_FETCH)
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	python3 -I $(ROOT)/tools/gen_oxos_sdk.py exports.txt src $(ROOT)/sdk/src/oxoskrnl.def $(ROOT)/sdk/include/oxos_kernel.h \
	    $(ROOT)/sdk/src/kernel_table_check.c $(ROOT)/sdk/src/oxos_c_library.cpp
	$(MAKE) -C $(ROOT)/sdk
	mkdir -p $(SHIPPED_EXTENSIONS_DIR)/oxos_gdb
	$(MAKE) -C extensions/oxos_gdb OXOS_OUT=$(SHIPPED_EXTENSIONS_DIR)/oxos_gdb
	python3 -I $(ROOT)/tests/gdb_test.py --bios $(RELEASE_BUILD)/bios.bin --map $(RELEASE_BUILD)/oxoskrnl.map --title $(GDB_TITLE_BUILD) \
	    --hdd $(HDD_IMAGE) --extension $(GDB_EXTENSION) --bridge $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM))
	python3 -I $(ROOT)/tests/gdb_test.py --bios $(RELEASE_BUILD)/bios.bin --map $(RELEASE_BUILD)/oxoskrnl.map --title $(GDB_TITLE_BUILD) \
	    --hdd $(HDD_IMAGE) --extension $(GDB_EXTENSION) --bridge --overflow $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM))

# The same session over the network (spec/oxos_internal/52): oxos_gdb.xos with transport = network, gdb straight to the console through xemu's NAT port
# forward to its port 2159; the TCP connection carries on through the quick reboot of vRun.
test_gdb_network: $(GDB_TITLE_XBE) $(HDD_FETCH)
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios.bin
	python3 -I $(ROOT)/tools/gen_oxos_sdk.py exports.txt src $(ROOT)/sdk/src/oxoskrnl.def $(ROOT)/sdk/include/oxos_kernel.h \
	    $(ROOT)/sdk/src/kernel_table_check.c $(ROOT)/sdk/src/oxos_c_library.cpp
	$(MAKE) -C $(ROOT)/sdk
	mkdir -p $(SHIPPED_EXTENSIONS_DIR)/oxos_gdb
	$(MAKE) -C extensions/oxos_gdb OXOS_OUT=$(SHIPPED_EXTENSIONS_DIR)/oxos_gdb
	python3 -I $(ROOT)/tests/gdb_test.py --bios $(RELEASE_BUILD)/bios.bin --map $(RELEASE_BUILD)/oxoskrnl.map --title $(GDB_TITLE_BUILD) \
	    --hdd $(HDD_IMAGE) --extension $(GDB_EXTENSION) --network $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM))
	python3 -I $(ROOT)/tests/gdb_test.py --bios $(RELEASE_BUILD)/bios.bin --map $(RELEASE_BUILD)/oxoskrnl.map --title $(GDB_TITLE_BUILD) \
	    --hdd $(HDD_IMAGE) --extension $(GDB_EXTENSION) --network --overflow $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM))


# The boot video player (apps/oxos_boot_video, spec/oxos_internal/38): the kernel starts it before the first title when C:\OXOS\oxos_settings.ini asks.
OXOS_BOOT_VIDEO_DIR := $(ROOT)/apps/oxos_boot_video
OXOS_BOOT_VIDEO_XBE := $(APPS_BUILD)/apps/oxos_boot_video/xbox/default.xbe
# Always handed to the app's own Makefile, which knows what it is built from (its sources, the shared code, the XODK pin).
$(OXOS_BOOT_VIDEO_XBE): $(XODK_READY) FORCE
	$(XODK_ENV) $(MAKE) -C $(OXOS_BOOT_VIDEO_DIR) -j8
oxos_boot_video: $(OXOS_BOOT_VIDEO_XBE)

# The OXOS Boot Manager (apps/oxos_boot_manager, spec/oxos_internal/54 §12, §13): the kernel that boots, OXOS's settings and extensions, Live Update; safe
# mode starts it. VERSION (make release) is the release it belongs to.
OXOS_BOOT_MANAGER_DIR := $(ROOT)/apps/oxos_boot_manager
OXOS_BOOT_MANAGER_XBE := $(APPS_BUILD)/apps/oxos_boot_manager/xbox/default.xbe
oxos_boot_manager: $(XODK_READY)
	$(XODK_ENV) $(MAKE) -C $(OXOS_BOOT_MANAGER_DIR) -j8 $(if $(VERSION),VERSION=$(VERSION))

# The disk check's app (apps/oxos_disk_check, spec/oxos_internal/61): the kernel starts it before the dashboard at a power-on that finds the exFAT disk
# was in use when the power went; it asks, has the kernel check and mend the disk, and goes on.
OXOS_DISK_CHECK_DIR := $(ROOT)/apps/oxos_disk_check
OXOS_DISK_CHECK_XBE := $(APPS_BUILD)/apps/oxos_disk_check/xbox/default.xbe
oxos_disk_check: $(XODK_READY)
	$(XODK_ENV) $(MAKE) -C $(OXOS_DISK_CHECK_DIR) -j8

# XboxDev/xbedump (GPL-2.0), fetched at a pinned commit and built for the PC: the XBE signer tools/sign_xbe.py runs. A build tool only: nothing of it ships.
XBEDUMP_DIR     := $(abspath $(ROOT)/third_party/xbedump)
XBEDUMP_COMMIT  := b8cd5cd0f8b1cbc4e64f41daf925a873d34dacf1
XBEDUMP_SOURCES := main.c xbedump.c xboxlib.c xbevalidate.c giants.c sha1.c
XBEDUMP         := $(abspath $(ROOT)/build/tools/xbedump/xbe_$(XBEDUMP_COMMIT))
$(XBEDUMP_DIR)/main.c:
	git clone -q https://github.com/XboxDev/xbedump $(XBEDUMP_DIR)
	git -C $(XBEDUMP_DIR) checkout -q $(XBEDUMP_COMMIT)
$(XBEDUMP): $(XBEDUMP_DIR)/main.c
	git -C $(XBEDUMP_DIR) checkout -q $(XBEDUMP_COMMIT)
	mkdir -p $(dir $@)
	$(CXX) -std=gnu++14 -O2 -w -o $@ $(addprefix $(XBEDUMP_DIR)/,$(XBEDUMP_SOURCES)) -lm
xbedump: $(XBEDUMP)

# The OXOS Loader (apps/oxos_loader, spec/oxos_internal/55), OXOS\bios\oxos_vVERSION.xbe in the release zip: OXOS on a console without OXOS in its flash, the release
# image built in. VERSION (make release) is the release it belongs to.
OXOS_LOADER_DIR := $(ROOT)/apps/oxos_loader
OXOS_LOADER_UNSIGNED := $(APPS_BUILD)/apps/oxos_loader/xbox/default.xbe
# What ships and what the tests start: the loader signed with the homebrew key (tools/sign_xbe.py), for softmods whose loader checks a signature.
OXOS_LOADER_XBE := $(APPS_BUILD)/apps/oxos_loader/signed/default.xbe
oxos_loader: $(XODK_READY) $(XBEDUMP)
	$(MAKE) BUILD=$(RELEASE_BUILD) SELFTEST=0 $(RELEASE_BUILD)/bios_256k.bin
	$(XODK_ENV) $(MAKE) -C $(OXOS_LOADER_DIR) -j8 LOADER_IMAGE=$(abspath $(RELEASE_BUILD)/bios_256k.bin) $(if $(VERSION),VERSION=$(VERSION))
	python3 -I $(ROOT)/tools/sign_xbe.py $(XBEDUMP) $(OXOS_LOADER_UNSIGNED) $(OXOS_LOADER_XBE)
apps: oxos_boot_video oxos_boot_manager oxos_disk_check oxos_loader xodk_dash

# The OXOS test video (spec/oxos_internal/38 §6), made from OXOS's own boot splash: its picture (splash/oxos_splash.svg, drawn by tools/vsplash) fading in and
# out over 8 s with a 440 Hz tone, in the boot video format (16:9 at 848x480 with the 640x480 picture in its middle; MPEG-2 video, MP2 sound at 48 kHz). The
# boot video test plays it. Made at build time with ffmpeg; no video is kept in the repository.
OXOS_INTRO_DIR   := $(APPS_BUILD)/apps/oxos_boot_video/intro
OXOS_INTRO_VIDEO := $(APPS_BUILD)/apps/oxos_boot_video/oxos_intro.mpg
$(OXOS_INTRO_VIDEO): splash/oxos_splash.svg $(ROOT)/tools/svg_splash.py $(ROOT)/tools/vsplash/render.cpp $(ROOT)/shared/graphics/vector_renderer.cpp
	$(MAKE) -C $(ROOT)/tools/vsplash
	rm -rf $(OXOS_INTRO_DIR)
	mkdir -p $(OXOS_INTRO_DIR)
	python3 -I $(ROOT)/tools/svg_splash.py splash/oxos_splash.svg $(OXOS_INTRO_DIR)/scene.bin
	$(ROOT)/build/tools/vsplash/vsplash $(OXOS_INTRO_DIR)/scene.bin $(OXOS_INTRO_DIR)/splash
	ffmpeg -loglevel error -y -loop 1 -framerate 30 -t 8 -i $(OXOS_INTRO_DIR)/splash-end.ppm -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=8" \
	    -filter_complex "[0:v]pad=848:480:104:0,fade=in:0:15,fade=out:st=7:d=1[v];\
	                     [1:a]volume=-12dB,afade=in:d=0.5,afade=out:st=7:d=1,aformat=channel_layouts=stereo[a]" \
	    -map "[v]" -map "[a]" -c:v mpeg2video -q:v 3 -c:a mp2 -ar 48000 -b:a 192k $@
	rm -rf $(OXOS_INTRO_DIR)
oxos_intro_video: $(OXOS_INTRO_VIDEO)

# Boot video test (tests/boot_video_test.py): cold boots of a serial-log kernel with the player, oxos_settings.ini and the OXOS boot video on the disk: plays,
# skipped with a button, missing file, switched off, no player.
test_boot_video: $(OXOS_BOOT_VIDEO_XBE) $(OXOS_INTRO_VIDEO) $(HDD_FETCH)
	$(MAKE) BUILD=$(SERIAL_BUILD) SELFTEST=0 SERIAL=1 $(SERIAL_BUILD)/bios.bin
	python3 -I $(ROOT)/tests/boot_video_test.py --bios $(SERIAL_BUILD)/bios.bin --player $(OXOS_BOOT_VIDEO_XBE) --video $(OXOS_INTRO_VIDEO)

# Crash dumps (spec/oxos_internal/53): oxos_gdb with save_crash_dump = yes and the test extension crash_now on xemu's FATX disk: a bug check, the next boot,
# an exception, the rotation; the dump read back from the disk, tools/oxos_crash_dump.py's core opened in gdb.
test_crash_dump: $(HDD_FETCH)
	$(MAKE) BUILD=$(SERIAL_BUILD) SELFTEST=0 SERIAL=1 $(SERIAL_BUILD)/bios.bin
	$(MAKE) -C $(ROOT)/sdk
	$(MAKE) extensions
	mkdir -p $(TEST_EXTENSIONS_DIR)
	$(MAKE) -C $(ROOT)/tests/extensions $(EXTENSION_SYMBOLS) OXOS_OUT=$(TEST_EXTENSIONS_DIR)
	python3 -I $(ROOT)/tests/crash_dump_test.py --bios $(SERIAL_BUILD)/bios.bin --gdb $(SHIPPED_EXTENSIONS_DIR)/oxos_gdb/oxos_gdb.xos \
	    --crash $(TEST_EXTENSIONS_DIR)/crash_now.xos --kernel-elf $(SERIAL_BUILD)/oxoskrnl.elf \
	    --symbols $(abspath $(SERIAL_BUILD)) --symbols $(TEST_EXTENSIONS_DIR) --symbols $(SHIPPED_EXTENSIONS_DIR)

# Power cuts (tests/power_cut_test.py; spec/oxos_internal/07_exfat_driver.md §2.0d): the test extension power_cut overwrites, cuts down, renames, moves,
# creates and deletes files on E: in a tight loop on the serial-log kernel; xemu is killed at a random moment, 20 times on an exFAT disk and 20 on the FATX
# dashboard disk (ROUNDS=N), and each disk the cut leaves is checked: clean, leaked clusters only, the interrupted rename's or move's file under two names,
# or damage. Damage fails the test (LENIENT=1: it is only reported); KEEP=DIR keeps the damaged disks and their serial logs.
test_power_cut: $(XDASH_HDD)
	$(MAKE) BUILD=$(SERIAL_BUILD) SELFTEST=0 SERIAL=1 $(SERIAL_BUILD)/bios.bin
	$(MAKE) -C $(ROOT)/sdk
	mkdir -p $(TEST_EXTENSIONS_DIR)
	$(MAKE) -C $(ROOT)/tests/extensions $(EXTENSION_SYMBOLS) OXOS_OUT=$(TEST_EXTENSIONS_DIR)
	python3 -I $(ROOT)/tests/power_cut_test.py --bios $(SERIAL_BUILD)/bios.bin --extension $(TEST_EXTENSIONS_DIR)/power_cut.xos --hdd $(XDASH_HDD) \
	    $(if $(ROUNDS),--rounds $(ROUNDS)) $(if $(filter 1,$(LENIENT)),,--strict) $(if $(KEEP),--keep $(abspath $(KEEP)))

# The disk check from a power-on (spec/oxos_internal/61, tests/disk_check_test.py): an exFAT disk as a power cut leaves it (its dirty flag set, a cluster
# marked used that nothing owns) with the disk check's app on it, booted on the serial-log kernel with a virtual controller: the kernel starts the app
# before the dashboard; A has the disk checked and mended, B leaves it; then the dashboard starts. KEEP=DIR keeps the disks and logs.
test_disk_check: oxos_disk_check $(XDASH_HDD)
	$(MAKE) BUILD=$(SERIAL_BUILD) SELFTEST=0 SERIAL=1 $(SERIAL_BUILD)/bios.bin
	python3 -I $(ROOT)/tests/disk_check_test.py --bios $(SERIAL_BUILD)/bios.bin --app $(OXOS_DISK_CHECK_XBE) --hdd $(XDASH_HDD) \
	    $(if $(KEEP),--keep $(abspath $(KEEP)))

# The full regression run (tests/README.md, "Regression run"): the host unit tests and every xemu phase above, one after another, with one summary in
# build/regression/. MCPX_ROM=... is used for test_mcpx only (skipped without it); ONLY=test_exfat,test_iso runs some phases.
regression:
	python3 -I $(ROOT)/tools/regression.py $(if $(MCPX_ROM),--mcpx-rom $(MCPX_ROM)) $(if $(STOCK_BIOS),--stock-bios $(STOCK_BIOS)) \
	    $(if $(STOCK_MCPX_ROM),--stock-mcpx-rom $(STOCK_MCPX_ROM)) $(if $(ONLY),--only $(ONLY))

# The same session on the reference BIOS (A/B comparison; your own BIOS and boot ROM, never committed). Its own state directory: the stock kernel signs saves
# with keys OXOS does not have, so the two cannot share saves.
# Another BIOS to compare with: BIOS_BASE=its image BIOS_NAME=name (state xemu_state/<name>_<INSTANCE>); MEMORY=128 for a 128 MB console (any run target).
run_stock: $(PLAY_FETCH)
	python3 -I $(ROOT)/tools/run.py $(BIOS_BASE) --mcpx-rom $(STOCK_MCPX) $(if $(STATE_STOCK),--state $(STATE_STOCK)) $(RUN_OPTS)

clean:
	rm -rf $(OUT)

.PHONY: xbedump all bios bios_256k release netboot mcpx_dump image_test run_image_test hdd_image test_exfat_large test_crash_dump test_power_cut test_disk_check oxos_disk_check test test_dash test_encoders test_mcpx test_relaunch test_extensions test_fatal test_format test_upload test_udf dvd_video_title test_controller test_usb test_memory test_conformance conformance_reference test_gdb test_gdb_extension test_gdb_network test_kernel_from_disk test_oxos_loader regression extensions release_zip xodk run run_xbe run_trace_xbe xbe_disc run_trace_basic run_trace_full print_trace_dump run_gdb run_stock clean iso_launcher title_launcher disk_report apps xodk_dash oxos_boot_video oxos_boot_manager oxos_loader oxos_intro_video test_boot_video test_iso iso_disc run_iso xodk_app_debug
