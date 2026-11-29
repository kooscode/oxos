# Image test title (XODK + SDL3, tools/xodk_app.mk; README.md): builds build/tests/image_test_title/xbox/ (default.xbe and picture.jpg); make -C kernel
# image_test puts them on image_test.iso.
XODK_TITLE := OXOS image test
XODK_TITLE_ID := FFFF0002
APP_SOURCES := image_test.cpp
XODK_DISC_FILES := picture.jpg
include $(dir $(lastword $(MAKEFILE_LIST)))../../tools/xodk_app.mk
