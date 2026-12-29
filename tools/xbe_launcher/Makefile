# XBE launcher (XODK + SDL3, tools/xodk_app.mk): started from a disc image that `make run_xbe` builds, it launches the XBE named in the disc's launch.txt, e.g.
# F:\apps\demo\default.xbe, the way a dashboard would. Builds in build/tools/xbe_launcher (xbox/default.xbe).
XODK_TITLE := OXOS XBE launcher
# Its own title ID: every XBE OXOS builds has one (XK-NNNN, listed in apps/README.md).
XODK_TITLE_ID := XK-1102
APP_SOURCES := xbe_launcher.cpp
# Its screen is XODK's widgets in OXOS's theme (apps/oxos_theme).
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
