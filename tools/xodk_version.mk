# The XODK release OXOS's console apps are built with (github.com/kooscode/xodk): a third-party download at build time, never committed, shipped or put into
# OXOS's release zip (user, 2026-11-30). kernel/Makefile's `make xodk` fetches and checks it; tools/xodk_app.mk builds the apps with it. A new version: both
# lines here, then `make -C kernel xodk`.
XODK_VERSION := 0.1.14-BETA2
XODK_SHA256  := 318f4b4c25372cfa289acd292b94be70be83cd82a7d940186ee847f02168e4ae
XODK_PACKAGE := xodk_v$(XODK_VERSION)_linux_x86_64
# The release's zip: the package's name, with a letter after a replaced zip (v0.1.8's was xodk_v0.1.8_linux_x86_64b); the folder inside keeps XODK_PACKAGE.
XODK_ASSET   := $(XODK_PACKAGE)
