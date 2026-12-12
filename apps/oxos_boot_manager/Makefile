# oxos_boot_manager.xbe, the OXOS Boot Manager (XODK, tools/xodk_app.mk; spec/oxos_internal/54 §12): builds build/apps/oxos_boot_manager/xbox/default.xbe
# (C:\OXOS\apps\oxos_boot_manager.xbe on the console). It is drawn as XODK Dash is (screen.cpp, widgets.cpp, canvas.cpp and pad.cpp come from XODK Dash,
# MIT) and needs XODK 0.1.9 or later (its ini, JSON, zip and SHA-256 modules and HTTPS downloads); make -C kernel apps builds it, and make release ships
# it. Its logo: assets/oxos_boot_manager_logo.svg drawn into the two PNG files (kept beside it, as XODK Dash keeps its own) by XODK's svg_to_png:
# make logo SVG_TO_PNG=...
XODK_TITLE := OXOS Boot Manager
# The dashboard's ID, as the trainers menu: safe mode starts it in the dashboard's place, and the kernel's title patches and saves see no new title.
XODK_TITLE_ID := FFFF0002
APP_SOURCES := main.cpp boot_data.cpp screen.cpp widgets.cpp canvas.cpp pad.cpp live_update.cpp udma_tab.cpp ../../shared/disk_udma/disk_udma.cpp \
               ../../shared/disk_udma/udma_tests.cpp
# The OXOS release it belongs to (make release passes VERSION): older images get the extensions turned off. It goes into boot_manager_version.h in the
# build folder, written only when it changes, so a new version rebuilds what includes it.
BOOT_MANAGER_VERSION ?= $(if $(VERSION),$(VERSION),DEV)
BOOT_MANAGER_GENERATED := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))../../build/apps/oxos_boot_manager/generated)
$(shell mkdir -p '$(BOOT_MANAGER_GENERATED)' \
    && printf '#define OXOS_BOOT_MANAGER_VERSION "%s"\n' '$(BOOT_MANAGER_VERSION)' > '$(BOOT_MANAGER_GENERATED)/version.new' \
    && { cmp -s '$(BOOT_MANAGER_GENERATED)/version.new' '$(BOOT_MANAGER_GENERATED)/boot_manager_version.h' \
         || cp '$(BOOT_MANAGER_GENERATED)/version.new' '$(BOOT_MANAGER_GENERATED)/boot_manager_version.h'; } && rm -f '$(BOOT_MANAGER_GENERATED)/version.new')
# The logo and XODK's certificate authorities (for LIVE UPDATE's HTTPS) are built into the XBE with #embed (C23, which clang takes in C++ as an extension).
XODK_CXXFLAGS_EXTRA := -Wno-c23-extensions -I$(BOOT_MANAGER_GENERATED) --embed-dir=$(XODK_SDK)/share/certificates
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk

# The logo's PNG files, after a change to the SVG.
.PHONY: logo
logo:
	$(SVG_TO_PNG) $(OXOS_APP_DIR)/assets/oxos_boot_manager_logo.svg 640 104 $(OXOS_APP_DIR)/assets/oxos_boot_manager_logo_480.png
	$(SVG_TO_PNG) $(OXOS_APP_DIR)/assets/oxos_boot_manager_logo.svg 960 156 $(OXOS_APP_DIR)/assets/oxos_boot_manager_logo_720.png
