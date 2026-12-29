# OXOS memory test title (XODK + SDL3, tools/xodk_app.mk): what a title is given (tests/memory_test.py, make -C kernel test_memory). Builds in
# build/tests/memory_test_title (xbox/default.xbe).
XODK_TITLE := OXOS memory test title
# Its own title ID: every XBE OXOS builds has one (XK-NNNN, listed in apps/README.md).
XODK_TITLE_ID := XK-1206
APP_SOURCES := memory_test_title.cpp
# Its text is shown with OXOS's SDL text screen (tools/sdl_screen).
OXOS_APP_TEXT_SCREEN := yes
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
