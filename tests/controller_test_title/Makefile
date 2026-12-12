# Controller test title (XODK + SDL3, tools/xodk_app.mk): builds build/tests/controller_test_title/xbox/default.xbe; the kernel Makefile puts it on
# controller_test_title.iso for make -C kernel test_controller.
XODK_TITLE := OXOS controller test title
XODK_TITLE_ID := FFFF0002
APP_SOURCES := controller_test_title.cpp
# Its text is shown with OXOS's SDL text screen (tools/sdl_screen).
OXOS_APP_TEXT_SCREEN := yes
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
