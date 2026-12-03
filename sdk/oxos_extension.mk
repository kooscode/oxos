# SPDX-License-Identifier: MIT
# OXOS kernel extension SDK: build rules for .xos extensions (spec/oxos_internal/34 §9), for GNU make on Windows, macOS and Linux.
#
#   NAME := my_extension             # builds $(OXOS_OUT)/my_extension.xos
#   SOURCES := my_extension.cpp      # C (.c) or C++ (.cpp), in the Makefile's folder
#   include path/to/the/sdk/oxos_extension.mk
#
# Needs only clang and lld-link (LLVM 18 or newer; OXOS checks it with 21) on the PATH, or in the folder LLVM names (LLVM=C:/LLVM/bin). The library is
# prebuilt in lib/. The rules run no other command (no shell utilities), so they work from cmd.exe, PowerShell, bash or zsh alike. OXOS_OUT (default: the
# current folder) must exist; the object files go there too, named after the extension. Several extensions in one Makefile: define each with $(eval $(call OXOS_EXTENSION_RULES,name,sources)).

OXOS_SDK := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
OXOS_OUT ?= .
LLVM ?=
OXOS_CC := $(if $(LLVM),$(LLVM)/)clang
OXOS_LD := $(if $(LLVM),$(LLVM)/)lld-link

# Kernel code: no floating point or SIMD (the kernel does not save those registers for extensions), no exceptions, RTTI or static constructors
# (spec/oxos_internal/34 §8), no stack probes (kernel stacks are always in memory: a frame over 4 KB needs no __chkstk), and no headers but the SDK's
# (-nostdinc: nothing from the host's C library or SDKs); objects without a time stamp, so the same sources build the same bytes on any system. C++: new
# returns null when the pool has no room, so the compiler checks it before constructing (-fcheck-new; new and delete are the SDK's, §8.3).
OXOS_TARGET_FLAGS := --target=i386-pc-win32 -march=pentium -mno-sse -mno-mmx -mno-80387 -mno-stack-arg-probe -ffreestanding -fno-builtin \
                     -fno-stack-protector -mno-incremental-linker-compatible -nostdinc -nostdlib -O2 -Wall -Wextra \
                     -Werror -Wno-unused-parameter -Wno-missing-field-initializers -I$(OXOS_SDK)/include
OXOS_CFLAGS := $(OXOS_TARGET_FLAGS) -std=c17 $(EXTRA_OXOS_CFLAGS)
OXOS_CXXFLAGS := $(OXOS_TARGET_FLAGS) -std=c++23 -fno-exceptions -fno-rtti -fno-threadsafe-statics -fcheck-new \
                 $(EXTRA_OXOS_CXXFLAGS)
# A kernel-mode image (/DRIVER), its sections packed at 32 bytes, as the kernel links itself: a loaded image takes the pages its bytes need, not one per
# section. /DEBUG:SYMTAB: a COFF symbol table after the sections, gdb's names for the extension's functions and variables (spec/oxos_internal/51 §6.1); the
# loader maps only the sections, so it costs titles nothing. /OPT:REF,ICF as without it.
OXOS_LDFLAGS := /DLL /DRIVER /NOENTRY /NODEFAULTLIB /SUBSYSTEM:NATIVE /MACHINE:X86 /BASE:0x10000000 /SAFESEH:NO \
                /Brepro /DEBUG:SYMTAB /OPT:REF /OPT:ICF /ALIGN:0x20 /FILEALIGN:0x20 /NOIMPLIB

# The SDK's one library: the kernel's import library, prebuilt in lib/ (the helpers are inline in oxos_sdk.h). The SDK's source has no lib/: extensions are
# built with the SDK as it ships (in the OXOS repository, make -C sdk makes it in build/sdk/oxos_sdk/).
OXOS_LIBRARIES ?= $(OXOS_SDK)/lib/oxos_sdk.lib
ifeq ($(wildcard $(OXOS_LIBRARIES)),)
$(OXOS_LIBRARIES):
	$(error $(OXOS_LIBRARIES) is missing: build extensions with the SDK as it ships (make -C sdk: build/sdk/oxos_sdk/))
endif
# The headers every object depends on: the SDK's, and any an extension lists in EXTRA_OXOS_HEADERS (its own, shared code's).
OXOS_HEADERS := $(wildcard $(OXOS_SDK)/include/*.h) $(EXTRA_OXOS_HEADERS)

# --- One extension: $(1) its name, $(2) its sources

define OXOS_EXTENSION_RULES
$(OXOS_OUT)/$(1)_%.obj: %.c $(OXOS_HEADERS)
	$(OXOS_CC) $(OXOS_CFLAGS) -c $$< -o $$@

$(OXOS_OUT)/$(1)_%.obj: %.cpp $(OXOS_HEADERS)
	$(OXOS_CC) $(OXOS_CXXFLAGS) -c $$< -o $$@

$(OXOS_OUT)/$(1).xos: $(patsubst %,$(OXOS_OUT)/$(1)_%.obj,$(basename $(2))) $(OXOS_LIBRARIES) $(OXOS_SDK)/oxos_extension.mk
	$(OXOS_LD) $(OXOS_LDFLAGS) /OUT:$$@ $$(filter-out %.mk,$$^)
endef

ifdef NAME
$(eval $(call OXOS_EXTENSION_RULES,$(NAME),$(SOURCES)))
all: $(OXOS_OUT)/$(NAME).xos
endif
