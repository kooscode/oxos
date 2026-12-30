// The directory search template of NtQueryDirectoryFile (spec/stock/04b §2), one for every file system: FATX and exFAT (hddfs/), the game disc's
// (xdvdfs.cpp) and UDF (kernel/modules/udf.cpp).
#include <filesystems/filesystems.h>

namespace xk::filesystems {

// A handle's template, at its first directory query, into Stored: *Length 0 for one that lists everything (none, an empty one, or the single '*'). The
// handle keeps it: later queries' templates are ignored. STATUS_INVALID_PARAMETER for one longer than Stored.
NTSTATUS TakeNamePattern(const OBJECT_STRING *Template, CHAR *Stored, ULONG StoredSize, ULONG *Length) {
    *Length = 0;
    if (!Template || !Template->Length || (Template->Length == 1 && Template->Buffer[0] == '*'))
        return STATUS_SUCCESS;
    if (Template->Length > StoredSize)
        return STATUS_INVALID_PARAMETER;
    memcpy(Stored, Template->Buffer, Template->Length);
    PrepareNamePattern(Stored, Template->Length);
    *Length = Template->Length;
    return STATUS_SUCCESS;
}

// Takes a template as a title gave it (not empty, and not the single '*': those list everything and need no template): a-z become A-Z in place, every
// other byte stays. No template is refused: the stock kernel refuses one with a '*' that is neither its last byte nor followed by '.'.
void PrepareNamePattern(CHAR *Pattern, ULONG Length) {
    for (ULONG i = 0; i < Length; i++) {
        if (Pattern[i] >= 'a' && Pattern[i] <= 'z')
            Pattern[i] = (CHAR)(Pattern[i] - 'a' + 'A');
    }
}

// Whether a prepared template lists Name. As the stock kernel matches: a last '*' takes whatever is left; "*." takes the name up to and including its
// first '.', or all of it when it has none; '?' takes one byte, a '.' too; any other byte must be the name's, a-z of the name read as A-Z. OXOS's own:
// any other '*' takes any run of bytes, as short as lets the rest fit. An empty name is never listed.
bool MatchNamePattern(const CHAR *Pattern, ULONG PatternLength, const CHAR *Name, ULONG NameLength) {
    if (!NameLength)
        return false;
    ULONG i = 0, at = 0;
    ULONG star = PatternLength; // the last '*' that takes any run of bytes; PatternLength while there was none
    ULONG mark = 0;             // where in the name the bytes after that '*' are tried next
    for (;;) {
        if (i == PatternLength) {
            if (at == NameLength)
                return true;
        } else if (Pattern[i] == '*') {
            if (i + 1 == PatternLength)
                return true;
            if (Pattern[i + 1] == '.') {
                i += 2;
                while (at < NameLength && Name[at++] != '.') {
                }
            } else {
                star = i++;
                mark = at;
            }
            continue;
        } else if (at < NameLength) {
            CHAR c = Name[at];
            if (Pattern[i] == '?' || Pattern[i] == (c >= 'a' && c <= 'z' ? (CHAR)(c - 'a' + 'A') : c)) {
                i++;
                at++;
                continue;
            }
        }
        // Nothing fits here: the last such '*' takes one byte more of the name, when it has one.
        if (star == PatternLength || mark == NameLength)
            return false;
        i = star + 1;
        at = ++mark;
    }
}

} // namespace xk::filesystems
