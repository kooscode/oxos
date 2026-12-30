# DVD-video test title (XODK, tools/xodk_app.mk): builds build/tests/dvd_video_title/xbox/default.xbe, which tests/dvd_video_test.py puts on a test disk
# (make -C kernel test_udf).
XODK_TITLE := OXOS DVD-video test title
# Its own title ID: every XBE OXOS builds has one (XK-NNNN, listed in apps/README.md).
XODK_TITLE_ID := XK-1210
APP_SOURCES := dvd_video_title.cpp
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
