// oxos_gdb's crash dumps (spec/oxos_internal/53): with save_crash_dump = yes, the console's memory is saved to C:\OXOS\crash\ at a bug check, for a bug
// report. At each title's start the reserved file is made ready (an earlier dump renamed and kept); at the crash it is written with polled DMA.
#pragma once
#include <oxos_sdk.h>

namespace crash_dump {

// At ExtensionStart, when save_crash_dump = yes: an earlier complete dump renamed oxos_crash_dump_YYYY-MM-DD_HH-MM-SS.crash after its crash (Kept of them at
// most, the oldest deleted, a toast says so), the reserved file (oxos_next_crash_dump.reserved) made ready and its sectors found, and the memory the writer
// needs taken. False when no dump can be written this launch.
bool Prepare(ULONG Kept);
// At ExtensionTerminate: the memory Prepare took.
void Release();

// The debugger's hooks pass these on: the frame of the exception nothing handled (a bug check 0x1E follows), and the bug check's code.
void RememberException(const OXOS_TRAP_FRAME *Frame);
void RememberBugCheck(ULONG Code);
// The bug check's stop with no gdb client attached, before the screen is up: a dump will be written, so the screen comes up with "DO NOT POWER OFF".
void AnnounceDump();
// WaitAfterBugCheck, the screen up: the dump written when AnnounceDump announced it (the screen's status lines show its progress), once.
void WriteAtCrash(const OXOS_DEBUG_PORT &Port);

} // namespace crash_dump
