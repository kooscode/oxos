# oxos_loader.xbe, the OXOS Loader (XODK, tools/xodk_app.mk; spec/oxos_internal/55), released as oxos_vX.Y.Z.xbe: OXOS on a console without OXOS in its
# flash (a softmodded one, or a modchip with another BIOS). LOADER_IMAGE, the OXOS BIOS image it starts (the release's 256 KB image; make -C kernel
# oxos_loader passes it), is built into the XBE. Builds build/apps/oxos_loader/xbox/default.xbe, which make -C kernel oxos_loader signs with the homebrew
# key (tools/sign_xbe.py) into build/apps/oxos_loader/signed/default.xbe: the file that ships. The image's checks, the staging and the hand-over's
# trampoline are the kernel's Kernel From Disk code, shared (shared/kernel_handover); the splash picture is drawn by the kernel's renderer
# (shared/graphics) in the kernel's boot mode (shared/boot_display).
ifeq ($(LOADER_IMAGE),)
$(error LOADER_IMAGE=... names the OXOS BIOS image to build in (make -C kernel oxos_loader passes it))
endif
APP_SOURCES := main.cpp ../../shared/kernel_handover/handover_trampoline.S ../../shared/graphics/vector_renderer.cpp
# The OXOS release it belongs to (make release passes VERSION): its title, and on its error screen. It goes into loader_version.h in the build folder, and the
# image into oxos_image.bin there (main.cpp's #embed), each written only when it changes, so a new version or image rebuilds main.cpp.
LOADER_VERSION ?= $(if $(VERSION),$(VERSION),DEV)
XODK_TITLE := OXOS $(LOADER_VERSION)
# Its own title ID (XK-1004, apps/README.md): OXOS knows a loader's XBE by it and never starts one as its dashboard
# (kernel/modules/dashboard_resolver.cpp, spec/oxos_internal/55 §4).
XODK_TITLE_ID := XK-1004
LOADER_GENERATED := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))../../build/apps/oxos_loader/generated)
$(shell mkdir -p '$(LOADER_GENERATED)' \
    && printf '#define OXOS_LOADER_VERSION "%s"\n' '$(LOADER_VERSION)' > '$(LOADER_GENERATED)/version.new' \
    && { cmp -s '$(LOADER_GENERATED)/version.new' '$(LOADER_GENERATED)/loader_version.h' \
         || cp '$(LOADER_GENERATED)/version.new' '$(LOADER_GENERATED)/loader_version.h'; } && rm -f '$(LOADER_GENERATED)/version.new' \
    && { cmp -s '$(LOADER_IMAGE)' '$(LOADER_GENERATED)/oxos_image.bin' || cp '$(LOADER_IMAGE)' '$(LOADER_GENERATED)/oxos_image.bin'; })
# #embed is C23, which clang takes in C++ as an extension.
XODK_CXXFLAGS_EXTRA := -Wno-c23-extensions -I$(LOADER_GENERATED) --embed-dir=$(LOADER_GENERATED)
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
