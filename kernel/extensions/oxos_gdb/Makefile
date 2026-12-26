# Builds oxos_gdb.xos (the GDB debugger as a kernel extension, spec/oxos_internal/51) with the kernel extension SDK as it ships, like any extension: make -C
# kernel extensions builds it into build/kernel/extensions/oxos_gdb/ (OXOS_OUT), after the SDK (make -C sdk: build/sdk/oxos_sdk/), and copies oxos_gdb.ini
# next to it. The GDB stub and its serial transport are the ones GDB=1 kernels build in (shared/gdb_stub); the network transport runs on the network stack
# the kernel's File Manager uses (shared/network).
NAME := oxos_gdb
SOURCES := oxos_gdb.cpp crash_dump.cpp debug_text.cpp cpu_sampler.cpp memory_read.cpp performance_counters.cpp thread_list.cpp thread_switches.cpp memory_info.cpp nv2a_query.cpp remote_pad.cpp title_network.cpp gdb_stub.cpp serial_transport.cpp network_transport.cpp \
           card.cpp ip.cpp mdns.cpp tcp.cpp screen_capture.cpp display_registers.cpp
SHARED := ../../../shared
vpath %.cpp $(SHARED)/gdb_stub $(SHARED)/network $(SHARED)/screen_capture
# No frame over 4 KB: oxos_gdb runs on the kernel's small stacks without stack probes (the crash dump header once took 6.8 KB there and overran one).
EXTRA_OXOS_CXXFLAGS := -DOXOS_EXTENSION_BUILD -I$(SHARED) -Wframe-larger-than=4096
EXTRA_OXOS_HEADERS := $(wildcard *.h $(SHARED)/c_library.h $(SHARED)/gdb_stub/*.h $(SHARED)/network/*.h $(SHARED)/screen_capture/*.h $(SHARED)/sound_hold/*.h)
OXOS_SDK_PACKAGE ?= ../../../build/sdk/oxos_sdk
include $(OXOS_SDK_PACKAGE)/oxos_extension.mk
