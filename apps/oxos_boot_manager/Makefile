# oxos_boot_manager.xbe, the OXOS Boot Manager (XODK, tools/xodk_app.mk; spec/oxos_internal/54 §12): builds build/apps/oxos_boot_manager/xbox/default.xbe
# (C:\OXOS\apps\oxos_boot_manager.xbe on the console). It is drawn as XODK Dash is (screen.cpp, canvas.cpp and pad.cpp come from XODK Dash, MIT) and needs
# XODK's ini module (<xodk/runtime/files/ini.hpp>, XODK 0.1.9 and later; until OXOS pins that release, XODK_SDK=DIR names an XODK SDK that has it).
# Its logo: oxos_boot_manager_logo.svg drawn into the two PNG files (kept here, as XODK Dash keeps its own) by XODK's svg_to_png: make logo SVG_TO_PNG=...
XODK_TITLE := OXOS Boot Manager
# The dashboard's ID, as the trainers menu: safe mode starts it in the dashboard's place, and the kernel's title patches and saves see no new title.
XODK_TITLE_ID := FFFF0002
APP_SOURCES := main.cpp boot_data.cpp screen.cpp canvas.cpp pad.cpp live_update.cpp
# The OXOS release it belongs to (make release passes VERSION): older images get the extensions turned off.
BOOT_MANAGER_VERSION ?= $(if $(VERSION),$(VERSION),DEV)
# The logo and XODK's certificate authorities (for LIVE UPDATE's HTTPS) are built into the XBE with #embed (C23, which clang takes in C++ as an extension).
XODK_CXXFLAGS_EXTRA := -Wno-c23-extensions -DOXOS_BOOT_MANAGER_VERSION='"$(BOOT_MANAGER_VERSION)"' --embed-dir=$(XODK_SDK)/share/certificates
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk

# The logo's PNG files, after a change to the SVG.
.PHONY: logo
logo:
	$(SVG_TO_PNG) $(OXOS_APP_DIR)/oxos_boot_manager_logo.svg 640 104 $(OXOS_APP_DIR)/oxos_boot_manager_logo_480.png
	$(SVG_TO_PNG) $(OXOS_APP_DIR)/oxos_boot_manager_logo.svg 960 156 $(OXOS_APP_DIR)/oxos_boot_manager_logo_720.png
