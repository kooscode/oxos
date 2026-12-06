# The XODK release OXOS's console apps are built with (github.com/kooscode/xodk): a third-party download at build time, never committed, shipped or put into
# OXOS's release zip (user, 2026-11-30). kernel/Makefile's `make xodk` fetches and checks it; tools/xodk_app.mk builds the apps with it. A new version: both
# lines here, then `make -C kernel xodk`.
XODK_VERSION := 0.1.12
XODK_SHA256  := ffdf97e0daf19a889abe3922a4698aaf77a704ac13edcf8549cba027686ff766
XODK_PACKAGE := xodk_v$(XODK_VERSION)_linux_x86_64
# The release's zip: the package's name, with a letter after a replaced zip (v0.1.8's was xodk_v0.1.8_linux_x86_64b); the folder inside keeps XODK_PACKAGE.
XODK_ASSET   := $(XODK_PACKAGE)
