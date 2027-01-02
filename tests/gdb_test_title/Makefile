# GDB test title (XODK, tools/xodk_app.mk): the kernel Makefile builds its debug build (XODK_DEBUG=yes) in build/tests/gdb_test_title/debug: xbox/default.xbe,
# and bin/main.exe with the symbol table tests/gdb_test.py reads the addresses from.
XODK_TITLE := OXOS gdb test title
# Its own title ID: every XBE OXOS builds has one (XK-NNNN, listed in apps/README.md).
XODK_TITLE_ID := XK-1204
APP_SOURCES := gdb_test_title.cpp
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
