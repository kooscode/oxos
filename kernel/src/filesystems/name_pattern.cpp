// The directory search template of NtQueryDirectoryFile (spec/stock/04b §2), one for every file system: FATX and exFAT (hddfs/), the game disc's
// (xdvdfs.cpp) and UDF (udf.cpp).
#include <filesystems/filesystems.h>

namespace xk::filesystems {

// A handle's template, at its first directory query, into Stored: *Length 0 for one that lists everything (none, an empty one, or the single '*'). The
// handle keeps it: later queries' templates are ignored. STATUS_INVALID_PARAMETER for a refused template, and for one longer than Stored.
NTSTATUS TakeNamePattern(const OBJECT_STRING *Template, CHAR *Stored, ULONG StoredSize, ULONG *Length) {
    *Length = 0;
    if (!Template || !Template->Length || (Template->Length == 1 && Template->Buffer[0] == '*'))
        return STATUS_SUCCESS;
    if (Template->Length > StoredSize)
        return STATUS_INVALID_PARAMETER;
    memcpy(Stored, Template->Buffer, Template->Length);
    if (!PrepareNamePattern(Stored, Template->Length))
        return STATUS_INVALID_PARAMETER;
    *Length = Template->Length;
    return STATUS_SUCCESS;
}

// Takes a template as a title gave it (not empty, and not the single '*': those list everything and need no template): a-z become A-Z in place, every
// other byte stays. False for a template that is refused: a '*' that is neither its last byte nor followed by '.'.
bool PrepareNamePattern(CHAR *Pattern, ULONG Length) {
    for (ULONG i = 0; i < Length; i++) {
        if (Pattern[i] == '*' && i + 1 < Length && Pattern[i + 1] != '.')
            return false;
        if (Pattern[i] >= 'a' && Pattern[i] <= 'z')
            Pattern[i] = (CHAR)(Pattern[i] - 'a' + 'A');
    }
    return true;
}

// Whether a prepared template lists Name. A last '*' takes whatever is left; "*." takes the name up to and including its first '.', or all of it when
// it has none; '?' takes one byte, a '.' too; any other byte must be the name's, a-z of the name read as A-Z. An empty name is never listed.
bool MatchNamePattern(const CHAR *Pattern, ULONG PatternLength, const CHAR *Name, ULONG NameLength) {
    if (!NameLength)
        return false;
    ULONG at = 0;
    for (ULONG i = 0; i < PatternLength; i++) {
        CHAR p = Pattern[i];
        if (p == '*') {
            if (i + 1 == PatternLength)
                return true;
            i++; // the '.'
            while (at < NameLength && Name[at++] != '.') {
            }
            continue;
        }
        if (at == NameLength)
            return false;
        CHAR c = Name[at++];
        if (p != '?' && p != (c >= 'a' && c <= 'z' ? (CHAR)(c - 'a' + 'A') : c))
            return false;
    }
    return at == NameLength;
}

} // namespace xk::filesystems
