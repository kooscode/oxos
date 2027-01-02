# Title launcher (XODK + SDL3, tools/xodk_app.mk): lists the titles in F:\games and F:\titles and starts the one chosen with the controller. Builds in
# build/tools/title_launcher (xbox/default.xbe; `make iso`: OXOS_title_launcher.iso).
XODK_TITLE := OXOS title launcher
# Its own title ID: every XBE OXOS builds has one (XK-NNNN, listed in apps/README.md).
XODK_TITLE_ID := XK-1101
APP_SOURCES := title_launcher.cpp
# Its screen is XODK's widgets in OXOS's theme (apps/oxos_theme).
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
