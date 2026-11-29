# ISO launcher (XODK + SDL3, tools/xodk_app.mk): mounts a disc image from the hard disk and starts its title (spec/oxos_internal/16). Builds in
# build/tools/iso_launcher (xbox/default.xbe). oxos_isonator copies it next to each image.
XODK_TITLE := OXOS ISO launcher
XODK_TITLE_ID := FFFF0002
APP_SOURCES := iso_launcher.cpp
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
