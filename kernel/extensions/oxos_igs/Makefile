# Builds oxos_igs.xos (in-game shortcuts, spec/oxos_internal/48) with the kernel extension SDK as it ships, like any extension: make -C kernel extensions
# builds it into build/kernel/extensions/oxos_igs/ (OXOS_OUT), after the SDK (make -C sdk: build/sdk/oxos_sdk/), and copies oxos_igs.ini next to it. The
# screenshot's picture and PNG are shared/screen_capture (host unit tests: tests/unit/test_screen_capture.cpp).
NAME := oxos_igs
SOURCES := oxos_igs.cpp screenshot.cpp screen_capture.cpp display_registers.cpp
SHARED := ../../../shared
vpath %.cpp $(SHARED)/screen_capture
EXTRA_OXOS_CXXFLAGS := -DOXOS_EXTENSION_BUILD -I$(SHARED)
EXTRA_OXOS_HEADERS := $(wildcard *.h $(SHARED)/c_library.h $(SHARED)/screen_capture/*.h $(SHARED)/sound_hold/*.h)
OXOS_SDK_PACKAGE ?= ../../../build/sdk/oxos_sdk
include $(OXOS_SDK_PACKAGE)/oxos_extension.mk
