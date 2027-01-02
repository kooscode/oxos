// Test extension (spec/oxos_internal/34 §9.3), listed after extension_test.xos: hooks the same NtOpenFile, so every title call passes extension_test's hook,
// then this one, then the kernel; extension_test's own NtOpenFile calls come here too. Its trap handler is asked after extension_test's.
#include <oxos_sdk.h>
#include "trap_page.h"

static BOOLEAN ExtensionStart(void);

OXOS_DEFINE_EXTENSION(.Name = "chain", .Version = "1.0.0", .Start = ExtensionStart);

#define SAVED_MAGIC 0x4E414843UL // "CHAN"

// The state page as boot_test.py reads it.
struct SAVED {
    ULONG Magic;
    ULONG Launches;
    LONG OpenCalls; // NtOpenFile calls through this hook: the title's, and extension_test's own from its RunLoop
    ULONG TrapOk;   // its trap handler beside extension_test's at every launch (spec/oxos_internal/50 §4.1): 1 passed, else the first step that failed
};

static SAVED *Saved;
static TRAP_PAGE Trap; // the page its trap handler answers for

constexpr ULONG TRAP_VALUE = 0x4E494843; // "CHIN", in that page

static NTSTATUS NTAPI CountNtOpenFile(PHANDLE File, ACCESS_MASK Access, POBJECT_ATTRIBUTES Name, PIO_STATUS_BLOCK Iosb, ULONG Share, ULONG Options) {
    InterlockedIncrement(&Saved->OpenCalls);
    return oxos_next(NtOpenFile)(File, Access, Name, Iosb, Share, Options);
}

// extension_test removed its trap handler in its own title-loaded event, just before this one: this extension's stays.
static void CheckTrapHandler(const OXOS_TITLE_LOADED *Title, void *UserData) {
    if (Saved->TrapOk == 1 && Trap.ReadAway() != TRAP_VALUE)
        Saved->TrapOk = 4;
}

static BOOLEAN ExtensionStart(void) {
    Saved = (SAVED *)oxos_state();
    Saved->Magic = SAVED_MAGIC;
    Saved->Launches++;
    // extension_test has a handler; failload's, whose place in the list this extension took, is gone.
    if (!Saved->TrapOk || Saved->TrapOk == 1)
        Saved->TrapOk = Trap.Take(TRAP_VALUE) != STATUS_SUCCESS ? 2 : Trap.ReadAway() != TRAP_VALUE ? 3 : 1;
    oxos_on_title_loaded(CheckTrapHandler, nullptr);
    return oxos_hook(NtOpenFile, CountNtOpenFile);
}
