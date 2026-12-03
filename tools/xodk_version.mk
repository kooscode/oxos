# The XODK release OXOS's console apps are built with (github.com/kooscode/xodk): a third-party download at build time, never committed, shipped or put into
# OXOS's release zip (user, 2026-11-30). kernel/Makefile's `make xodk` fetches and checks it; tools/xodk_app.mk builds the apps with it. A new version: both
# lines here, then `make -C kernel xodk`.
XODK_VERSION := 0.1.5
XODK_SHA256  := 44c66728bf2dd95f8fc718f00bcc7496bffb7d701a3520ea9dee6297d13fe3d9
XODK_PACKAGE := xodk_v$(XODK_VERSION)_linux_x86_64
