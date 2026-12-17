# Disk report (XODK + SDL3, tools/xodk_app.mk): reads the hard disk's sectors and writes OXOS_disk_report.zip for diagnosing a disk OXOS does not mount.
# Builds in build/tools/disk_report (xbox/default.xbe; `make iso`: OXOS_disk_report.iso).
XODK_TITLE := OXOS disk report
# Its own title ID: every XBE OXOS builds has one (OX-NNN, listed in apps/README.md).
XODK_TITLE_ID := OX-103
APP_SOURCES := disk_report.cpp disk_probe.cpp
# Its text is shown with OXOS's SDL text screen (tools/sdl_screen).
OXOS_APP_TEXT_SCREEN := yes
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
