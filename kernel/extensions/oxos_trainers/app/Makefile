# oxos_trainers.xbe, Universal Trainers' menu (XODK's widgets in OXOS's theme, tools/xodk_app.mk; spec/oxos_internal/37 §4a): builds
# build/kernel/extensions/oxos_trainers/app/xbox/default.xbe, which make -C kernel extensions copies beside oxos_trainers.xos. Its logo:
# assets/oxos_trainers_logo.svg drawn into the two PNG files (kept beside it) by XODK's svg_to_png: make logo SVG_TO_PNG=...
OXOS_TRAINERS_GENERATED := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))../../../../build/kernel/extensions/oxos_trainers/app/generated)
XODK_TITLE := OXOS Trainers
# Its own title ID: every XBE OXOS builds has one (XK-NNNN, listed in apps/README.md).
XODK_TITLE_ID := XK-1005
APP_SOURCES := oxos_trainers_app.cpp
XODK_CXXFLAGS_EXTRA := -Wno-c23-extensions -I$(OXOS_TRAINERS_GENERATED)
include $(dir $(lastword $(MAKEFILE_LIST)))../../../../tools/xodk_app.mk

# The logo's PNG files, after a change to the SVG.
.PHONY: logo
logo:
	$(SVG_TO_PNG) $(OXOS_APP_DIR)/assets/oxos_trainers_logo.svg 640 104 $(OXOS_APP_DIR)/assets/oxos_trainers_logo_480.png
	$(SVG_TO_PNG) $(OXOS_APP_DIR)/assets/oxos_trainers_logo.svg 960 156 $(OXOS_APP_DIR)/assets/oxos_trainers_logo_720.png
