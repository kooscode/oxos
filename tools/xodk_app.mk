# The build rules every OXOS console app shares (apps/*, tools/*, tests/*_title, kernel/extensions/*/app), on XODK (tools/xodk_version.mk). An app's Makefile
# sets XODK_TITLE, APP_SOURCES (its source files, in its folder) and XODK's options when it needs them (XODK_TITLE_ID, XODK_DISC_FILES, ...; xodk.mk lists
# them), then includes this file.
#
# The app builds in build/<its folder> at the repository root, e.g. build/apps/oxos_boot_video: xbox/default.xbe (with the title's data files), the .iso
# (`make iso`), and bin/ with main.exe (the image with its debug information) and the objects; XODK_DEBUG=yes is a debug build in its own folder (XODK's
# debug/). Its sources may use the kernel's functions (OXOS's SDK header, sdk/include/oxos_kernel.h) and OXOS's shared code (shared/, as
# <ini_file/...>). An app that shows its text with OXOS's SDL text screen (tools/sdl_screen: the test titles) sets
# OXOS_APP_TEXT_SCREEN := yes, which builds that screen into it; the apps drawn with XODK's widgets (xodk::ui) do not carry it. The SDK is XODK's pinned
# release, unpacked in third_party/ by `make -C kernel xodk`, or XODK_SDK=DIR.
OXOS_APP_DIR := $(abspath $(dir $(firstword $(MAKEFILE_LIST))))
OXOS_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)
include $(OXOS_ROOT)/tools/xodk_version.mk
XODK_SDK ?= $(OXOS_ROOT)/third_party/$(XODK_PACKAGE)/xodk
OXOS_APP_FOLDER := $(patsubst $(OXOS_ROOT)/%,%,$(OXOS_APP_DIR))
XODK_BUILD_DIR := $(OXOS_ROOT)/build/$(OXOS_APP_FOLDER)
# XODK names sources relative to the app's Makefile: the way up to the repository root, one ../ per folder.
OXOS_APP_UP := $(subst $() ,,$(foreach d,$(subst /, ,$(OXOS_APP_FOLDER)),../))
XODK_SOURCES := $(APP_SOURCES)
OXOS_APP_INCLUDES := -I$(OXOS_ROOT)/sdk/include -I$(OXOS_ROOT)/shared
ifeq ($(OXOS_APP_TEXT_SCREEN),yes)
XODK_SOURCES += $(OXOS_APP_UP)tools/sdl_screen/sdl_screen.cpp
OXOS_APP_INCLUDES += -I$(OXOS_ROOT)/tools/sdl_screen
endif
XODK_CXXFLAGS_EXTRA += $(OXOS_APP_INCLUDES)
# The apps' font (apps/oxos_theme) is XODK's share/fonts/vegur_*.otf, built in with #embed (C23, which clang takes in C++ as an extension).
XODK_CXXFLAGS_EXTRA += -Wno-c23-extensions --embed-dir=$(XODK_SDK)/share/fonts
XODK_CFLAGS_EXTRA += $(OXOS_APP_INCLUDES)

include $(XODK_SDK)/xodk.mk
include $(OXOS_ROOT)/tools/xodk_pin.mk
