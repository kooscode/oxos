# The XODK release OXOS's console apps are built with (github.com/kooscode/xodk): a third-party download at build time, never committed, shipped or put into
# OXOS's release zip (user, 2026-11-30). kernel/Makefile's `make xodk` fetches and checks it; tools/xodk_app.mk builds the apps with it. A new version: both
# lines here, then `make -C kernel xodk`.
XODK_VERSION := 0.1.2
XODK_SHA256  := b15f9809e0fb8935ea76c80ab3506e5778c7d761c32676df52f59784801fe93b
XODK_PACKAGE := xodk_v$(XODK_VERSION)_linux_x86_64
