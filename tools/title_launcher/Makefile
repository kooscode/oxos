# Title launcher (XODK + SDL3, tools/xodk_app.mk): lists the titles in F:\games and F:\titles and starts the one chosen with the controller. Builds in
# build/tools/title_launcher (xbox/default.xbe; `make iso`: OXOS_title_launcher.iso).
XODK_TITLE := OXOS title launcher
XODK_TITLE_ID := FFFF0002
APP_SOURCES := title_launcher.cpp
# Its text is shown with OXOS's SDL text screen (tools/sdl_screen).
OXOS_APP_TEXT_SCREEN := yes
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
