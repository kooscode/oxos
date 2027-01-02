# Partition probe title (XODK, tools/xodk_app.mk; spec/oxos_internal/45): builds build/tests/partition_probe_title/xbox/default.xbe for make -C kernel
# test_fatx_layouts.
XODK_TITLE := OXOS partition probe
# Its own title ID: every XBE OXOS builds has one (XK-NNNN, listed in apps/README.md).
XODK_TITLE_ID := XK-1207
APP_SOURCES := partition_probe_title.cpp
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
