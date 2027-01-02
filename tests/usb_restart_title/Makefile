# USB restart test title (XODK, tools/xodk_app.mk): builds build/tests/usb_restart_title/xbox/default.xbe; the kernel Makefile puts it on
# usb_restart_title.iso for make -C kernel test_usb.
XODK_TITLE := OXOS USB restart test title
# Its own title ID: every XBE OXOS builds has one (XK-NNNN, listed in apps/README.md).
XODK_TITLE_ID := XK-1209
APP_SOURCES := usb_restart_title.cpp
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
