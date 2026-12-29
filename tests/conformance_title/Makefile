# OXOS conformance title (XODK, tools/xodk_app.mk): the kernel calls titles make and what each returned, for the comparison of a stock kernel with OXOS
# (tests/conformance_test.py; make -C kernel test_conformance, conformance_reference). Builds in build/tests/conformance_title (xbox/default.xbe).
XODK_TITLE := OXOS conformance title
# Its own title ID: every XBE OXOS builds has one (XK-NNNN, listed in apps/README.md).
XODK_TITLE_ID := XK-1201
APP_SOURCES := conformance_title.cpp title_helpers.cpp checks_memory.cpp checks_objects.cpp checks_threads.cpp checks_files.cpp checks_runtime.cpp \
               checks_system.cpp
# Its text is shown with OXOS's SDL text screen (tools/sdl_screen).
OXOS_APP_TEXT_SCREEN := yes
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
