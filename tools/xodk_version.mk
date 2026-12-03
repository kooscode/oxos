# The XODK release OXOS's console apps are built with (github.com/kooscode/xodk): a third-party download at build time, never committed, shipped or put into
# OXOS's release zip (user, 2026-11-30). kernel/Makefile's `make xodk` fetches and checks it; tools/xodk_app.mk builds the apps with it. A new version: both
# lines here, then `make -C kernel xodk`.
XODK_VERSION := 0.1.7
XODK_SHA256  := 01f853d4ea7c7326b652400aa731b6b975629bb46810b974941cac50a968a891
XODK_PACKAGE := xodk_v$(XODK_VERSION)_linux_x86_64
