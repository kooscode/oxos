# oxos_boot_video.xbe, the boot video player (XODK; spec/oxos_internal/38): `make -C kernel oxos_boot_video`, which passes XODK_SDK and builds in
# build/apps/oxos_boot_video (the player as build/apps/oxos_boot_video/xbox/default.xbe). XODK plays the video (xodk/media/video.hpp); the settings parser is
# shared/ini_file; the boot splash it shows before the video (kernel/splash/oxos_splash.svg) becomes a scene header at build time (tools/svg_splash.py),
# drawn by shared/graphics/vector_renderer.cpp.
OXOS_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))../..)
include $(OXOS_ROOT)/tools/xodk_version.mk
XODK_SDK ?= $(OXOS_ROOT)/third_party/$(XODK_PACKAGE)/xodk
XODK_BUILD_DIR := $(OXOS_ROOT)/build/apps/oxos_boot_video
OXOS_BOOT_VIDEO_GENERATED := $(XODK_BUILD_DIR)/generated

XODK_TITLE := OXOS boot video
# Its own title ID: every XBE OXOS builds has one (XK-NNNN, listed in apps/README.md).
XODK_TITLE_ID := XK-1003
XODK_SOURCES := oxos_boot_video.cpp ../../shared/ini_file/ini_file.cpp ../../shared/ini_file/settings_ini.cpp ../../shared/ini_file/launch_redirect_ini.cpp \
    ../../shared/graphics/vector_renderer.cpp
XODK_CXXFLAGS_EXTRA := -I$(OXOS_ROOT)/shared -I$(OXOS_BOOT_VIDEO_GENERATED)

include $(XODK_SDK)/xodk.mk
include $(OXOS_ROOT)/tools/xodk_pin.mk

# The splash's scene, made before anything compiles (every object may include it).
$(OXOS_BOOT_VIDEO_GENERATED)/oxos_splash.h: $(OXOS_ROOT)/kernel/splash/oxos_splash.svg $(OXOS_ROOT)/tools/svg_splash.py
	mkdir -p $(dir $@)
	python3 -I $(OXOS_ROOT)/tools/svg_splash.py $< $@
$(TITLE_OBJECTS): $(OXOS_BOOT_VIDEO_GENERATED)/oxos_splash.h
