# Image test title (XODK + SDL3, tools/xodk_app.mk; README.md): builds build/tests/image_test_title/xbox/ (default.xbe and picture.jpg); make -C kernel
# image_test puts them on image_test.iso.
XODK_TITLE := OXOS image test
# Its own title ID: every XBE OXOS builds has one (XK-NNNN, listed in apps/README.md).
XODK_TITLE_ID := XK-1205
APP_SOURCES := image_test.cpp
XODK_DISC_FILES := picture.jpg
# Its text is shown with OXOS's SDL text screen (tools/sdl_screen).
OXOS_APP_TEXT_SCREEN := yes
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
