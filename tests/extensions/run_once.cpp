// Test extension (spec/oxos_internal/34 §9.3): a run-once extension (§4.3a), listed between others that stay. It gets the title-loading and title-loaded events
// and may take no hook and no other event; the kernel frees its image before the title starts, its trap handler with it, and keeps its state page.
#include <oxos_sdk.h>

static BOOLEAN ExtensionStart(void);

OXOS_DEFINE_EXTENSION(.Name = "run_once", .Version = "1.0.0", .Flags = OXOS_RUN_ONCE, .Start = ExtensionStart);

#define SAVED_MAGIC 0x45434E4FUL // "ONCE"

// The state page as boot_test.py reads it.
struct SAVED {
    ULONG Magic;
    ULONG Launches;
    ULONG Loading;  // title-loading events
    ULONG Loaded;   // title-loaded events
    ULONG Accepted; // a hook, a pad event or a title-exiting event the kernel took: must stay 0
    ULONG Traps;    // launches at which the kernel took its trap handler
};

static SAVED *Saved;

static NTSTATUS NTAPI RefuseNtOpenFile(PHANDLE File, ACCESS_MASK Access, POBJECT_ATTRIBUTES Name, PIO_STATUS_BLOCK Iosb, ULONG Share, ULONG Options) {
    return STATUS_ACCESS_DENIED;
}

static void TitleLoading(const OXOS_TITLE_LOADING *Title, void *UserData) {
    Saved->Loading++;
}

static void TitleLoaded(const OXOS_TITLE_LOADED *Title, void *UserData) {
    Saved->Loaded++;
}

static void PadChanged(const OXOS_PAD_STATE &State, void *UserData) {
}

static void TitleExiting(const OXOS_TITLE_EXITING *Title, void *UserData) {
}

static BOOLEAN RefuseTrap(OXOS_TRAP_FRAME *Frame, void *Context) {
    return FALSE;
}

static BOOLEAN ExtensionStart(void) {
    Saved = (SAVED *)oxos_state();
    Saved->Magic = SAVED_MAGIC;
    Saved->Launches++;
    Saved->Accepted += oxos_hook(NtOpenFile, RefuseNtOpenFile) + oxos_on_pad_changed(PadChanged, nullptr) + oxos_on_title_exiting(TitleExiting, nullptr);
    Saved->Traps += NT_SUCCESS(oxos_trap_handler(RefuseTrap, nullptr));
    return oxos_on_title_loading(TitleLoading, nullptr) && oxos_on_title_loaded(TitleLoaded, nullptr);
}
