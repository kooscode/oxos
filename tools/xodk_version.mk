# The XODK release OXOS's console apps are built with (github.com/kooscode/xodk): a third-party download at build time, never committed, shipped or put into
# OXOS's release zip (user, 2026-11-30). kernel/Makefile's `make xodk` fetches and checks it; tools/xodk_app.mk builds the apps with it. A new version: both
# lines here, then `make -C kernel xodk`.
XODK_VERSION := 0.1.14-BETA3
XODK_SHA256  := ba2008f8e54b20927134cbcf8d34921ce0c3e8743c240afb7abbd80b88e22d08
XODK_PACKAGE := xodk_v$(XODK_VERSION)_linux_x86_64
# The release's zip: the package's name, with a letter after a replaced zip (v0.1.8's was xodk_v0.1.8_linux_x86_64b); the folder inside keeps XODK_PACKAGE.
XODK_ASSET   := $(XODK_PACKAGE)
