// Test extension (spec/oxos_internal/34 §9.3): a 1.4.0 extension in the old two-part encoding (major << 16 | minor = 0x00010004), which a later
// 1.x kernel still loads (§4.2).
#include <oxos_sdk.h>

static BOOLEAN ExtensionStart(void) {
    return TRUE;
}

extern "C" __declspec(dllexport) const OXOS_EXTENSION oxos_extension = {
    .Magic = OXOS_EXTENSION_MAGIC, .ApiVersion = (1u << 16) | 4, .Context = &oxos_context, .Name = "legacyversion", .Start = ExtensionStart};
