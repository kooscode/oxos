# oxos_disk_check.xbe, the disk check (XODK, tools/xodk_app.mk; spec/oxos_internal/61): `make -C kernel oxos_disk_check` builds
# build/apps/oxos_disk_check/xbox/default.xbe, which goes on the console as C:\OXOS\apps\oxos_disk_check.xbe. The kernel does the checking (its export 417).
# Its dialogs are XODK's (xodk::ui), in OXOS's theme (apps/oxos_theme).
APP_SOURCES := main.cpp
XODK_TITLE := OXOS disk check
# Its own title ID: every XBE OXOS builds has one (XK-NNNN, listed in apps/README.md).
XODK_TITLE_ID := XK-1002
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
