// Test extension (spec/oxos_internal/34 §9.3): a run-once extension with a RunLoop, which would run in freed memory: the kernel must refuse it (§4.3a).
#include <oxos_sdk.h>

static BOOLEAN ExtensionStart(void) {
    return TRUE;
}

static void ExtensionRunLoop(void) {
}

OXOS_DEFINE_EXTENSION(.Name = "run_once_loop", .Version = "1.0.0", .Flags = OXOS_RUN_ONCE, .Start = ExtensionStart, .RunLoop = ExtensionRunLoop);
