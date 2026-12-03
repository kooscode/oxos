// Test extension (spec/oxos_internal/34 §9.3): built for API 1.0, whose export ordinals the kernel no longer has (1.1 renumbered them, §9.1), so the kernel
// refuses it rather than let it call the wrong functions. It writes its descriptor itself, with that version (OXOS_DEFINE_EXTENSION always writes the SDK's
// own).
#include <oxos_sdk.h>

static BOOLEAN ExtensionStart(void) {
    return TRUE;
}

extern "C" __declspec(dllexport) const OXOS_EXTENSION oxos_extension = {
    .Magic = OXOS_EXTENSION_MAGIC, .ApiVersion = (1u << 16) | 0, .Context = &oxos_context, .Name = "oldversion", .Start = ExtensionStart};
