// Test extension (spec/oxos_internal/34 §9.3): hooks NtOpenFile and registers a trap handler, then returns FALSE from its start. The kernel must unload it and
// drop both: a title call or a page fault through them would run freed memory.
#include <oxos_sdk.h>

static BOOLEAN ExtensionStart(void);

OXOS_DEFINE_EXTENSION(.Name = "failload", .Version = "1.0.0", .Start = ExtensionStart);

static NTSTATUS NTAPI RefuseNtOpenFile(PHANDLE File, ACCESS_MASK Access, POBJECT_ATTRIBUTES Name, PIO_STATUS_BLOCK Iosb, ULONG Share, ULONG Options) {
    return STATUS_ACCESS_DENIED;
}

static BOOLEAN RefuseTrap(OXOS_TRAP_FRAME *Frame, void *Context) {
    return FALSE;
}

static BOOLEAN ExtensionStart(void) {
    oxos_hook(NtOpenFile, RefuseNtOpenFile);
    oxos_trap_handler(RefuseTrap, nullptr);
    return FALSE;
}
