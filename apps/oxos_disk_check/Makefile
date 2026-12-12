# oxos_disk_check.xbe, the disk check (XODK, tools/xodk_app.mk; spec/oxos_internal/61): `make -C kernel oxos_disk_check` builds
# build/apps/oxos_disk_check/xbox/default.xbe, which goes on the console as C:\OXOS\apps\oxos_disk_check.xbe. The kernel does the checking (its export 417).
# Its dialog is the OXOS Boot Manager's: that app's drawing, controller and box code (XODK Dash's, MIT) is built into this one too.
APP_SOURCES := main.cpp ../oxos_boot_manager/widgets.cpp ../oxos_boot_manager/canvas.cpp ../oxos_boot_manager/pad.cpp
XODK_TITLE := OXOS disk check
# The dashboard's ID, as OXOS's other apps: the kernel's title patches and saves see no new title.
XODK_TITLE_ID := FFFF0002
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
