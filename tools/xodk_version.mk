# The XODK release OXOS's console apps are built with (github.com/kooscode/xodk): a third-party download at build time, never committed, shipped or put into
# OXOS's release zip (user, 2026-11-30). kernel/Makefile's `make xodk` fetches and checks it; tools/xodk_app.mk builds the apps with it. A new version: both
# lines here, then `make -C kernel xodk`.
XODK_VERSION := 0.1.8
XODK_SHA256  := 39c4b68c7f43fbcb8e4847b90de2d3ca210f3e4ddce2400ca3255522de1f11e3
XODK_PACKAGE := xodk_v$(XODK_VERSION)_linux_x86_64
