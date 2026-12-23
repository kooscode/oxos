# Included after XODK's xodk.mk by every app's build (tools/xodk_app.mk; apps/oxos_boot_video, which includes xodk.mk itself).
# The SDK the app was last built with (its folder, version and checksum), kept in a file rewritten only when one changes: a new pin builds the app again.
# The files of XODK's release all carry one fixed time, so make sees a new release's libraries and headers as older than the objects built with the last.
OXOS_XODK_PIN := $(BUILD)/xodk_pin
$(shell mkdir -p '$(BUILD)' && printf '%s\n' '$(XODK_SDK)' '$(XODK_VERSION)' '$(XODK_SHA256)' > '$(OXOS_XODK_PIN).new' \
    && { cmp -s '$(OXOS_XODK_PIN).new' '$(OXOS_XODK_PIN)' && rm -f '$(OXOS_XODK_PIN).new' || mv -f '$(OXOS_XODK_PIN).new' '$(OXOS_XODK_PIN)'; })
$(TITLE_OBJECTS) $(BUILD)/main.exe: $(OXOS_XODK_PIN)
