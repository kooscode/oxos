# Disk speed title (XODK, tools/xodk_app.mk; spec/oxos_internal/57 §8): builds build/tests/disk_speed_title/xbox/default.xbe, which measures the hard
# disk's sequential write and read rates through a file on E:.
XODK_TITLE := OXOS disk speed
# Its own title ID: every XBE OXOS builds has one (XK-NNNN, listed in apps/README.md).
XODK_TITLE_ID := XK-1203
APP_SOURCES := disk_speed_title.cpp
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
