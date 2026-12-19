# The XODK release OXOS's console apps are built with (github.com/kooscode/xodk): a third-party download at build time, never committed, shipped or put into
# OXOS's release zip (user, 2026-11-30). kernel/Makefile's `make xodk` fetches and checks it; tools/xodk_app.mk builds the apps with it. A new version: both
# lines here, then `make -C kernel xodk`.
XODK_VERSION := 0.1.15-BETA
XODK_SHA256  := be0bbd539d6d0a5be6351ca4a5794ce2b81f99d8cc626d7b180d9c03b67a4c17
XODK_PACKAGE := xodk_v$(XODK_VERSION)_linux_x86_64
# The release's zip: the package's name, with a letter after a replaced zip (v0.1.8's was xodk_v0.1.8_linux_x86_64b); the folder inside keeps XODK_PACKAGE.
XODK_ASSET   := $(XODK_PACKAGE)
