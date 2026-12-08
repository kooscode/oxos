# Builds oxos_usb.xos (modern controllers in every title, spec/oxos_internal/50) with the kernel extension SDK as it ships, like any extension: make -C kernel
# extensions builds it into build/kernel/extensions/oxos_usb/ (OXOS_OUT), after the SDK (make -C sdk: build/sdk/oxos_sdk/). The instruction decoder of its
# register trap is shared/x86_access (host unit tests: tests/unit/test_x86_access.cpp).
NAME := oxos_usb
SOURCES := oxos_usb.cpp virtual_ohci.cpp real_usb.cpp remote_pad.cpp register_trap.cpp x86_access.cpp
SHARED := ../../../shared
vpath %.cpp $(SHARED)/x86_access
EXTRA_OXOS_CXXFLAGS := -DOXOS_EXTENSION_BUILD -I$(SHARED)
EXTRA_OXOS_HEADERS := $(wildcard *.h $(SHARED)/c_library.h $(SHARED)/x86_access/*.h)
OXOS_SDK_PACKAGE ?= ../../../build/sdk/oxos_sdk
include $(OXOS_SDK_PACKAGE)/oxos_extension.mk
