# oxos_trainers.xbe, Universal Trainers' menu (XODK's widgets in OXOS's theme, tools/xodk_app.mk; spec/oxos_internal/37 §4a): builds
# build/kernel/extensions/oxos_trainers/app/xbox/default.xbe, which make -C kernel extensions copies beside oxos_trainers.xos. Its logo header is generated from
# assets/oxos_trainers_logo.svg (tools/svg_splash.py).
OXOS_TRAINERS_GENERATED := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))../../../../build/kernel/extensions/oxos_trainers/app/generated)
XODK_TITLE := OXOS Trainers
# Its own title ID: every XBE OXOS builds has one (OX-NNN, listed in apps/README.md).
XODK_TITLE_ID := OX-005
APP_SOURCES := oxos_trainers_app.cpp ../../../../shared/graphics/vector_renderer.cpp
XODK_CXXFLAGS_EXTRA := -I$(OXOS_TRAINERS_GENERATED)
include $(dir $(lastword $(MAKEFILE_LIST)))../../../../tools/xodk_app.mk

$(OXOS_TRAINERS_GENERATED)/oxos_trainers_logo.h: $(OXOS_APP_DIR)/assets/oxos_trainers_logo.svg $(OXOS_ROOT)/tools/svg_splash.py
	mkdir -p $(dir $@)
	python3 -I $(OXOS_ROOT)/tools/svg_splash.py $< $@
$(TITLE_OBJECTS): $(OXOS_TRAINERS_GENERATED)/oxos_trainers_logo.h
