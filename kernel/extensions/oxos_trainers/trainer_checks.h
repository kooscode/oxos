// What oxos_trainers.xos checks in a trainer file (.etm, trainer_file.h) before it runs one: every offset inside the file, whatever a damaged file says.
// Apart from the extension so that the host unit tests run it (tests/unit/test_trainer_file.cpp). Include it after oxos_sdk.h or the kernel's types.
#pragma once
#include "trainer_file.h"

// The dword at Offset of the trainer's Size bytes, or 0 past its end.
inline ULONG ReadDword(const UCHAR *Trainer, ULONG Size, ULONG Offset) {
    if (Offset > Size || Size - Offset < 4)
        return 0;
    return *(const ULONG *)(Trainer + Offset);
}

// How many cheats the trainer has: its text table's entries after the name and the author. 0 when the table is damaged.
inline ULONG CountCheats(const UCHAR *Trainer, ULONG Size) {
    ULONG table = ReadDword(Trainer, Size, ETM_TEXTS);
    ULONG entries = 0;
    while (entries < ETM_MAX_CHEATS + 2 && table + 4 * entries + 4 <= Size && ReadDword(Trainer, Size, table + 4 * entries))
        entries++;
    return entries > 2 ? entries - 2 : 0;
}

// Why the trainer cannot run for TitleId, or null when it can: the checks a dashboard's stub makes, and that every offset is inside the file.
inline const char *CheckTrainer(const UCHAR *Trainer, ULONG Size, ULONG TitleId, ULONG Cheats) {
    if (Size < ETM_HEADER_BYTES || *(const USHORT *)(Trainer + ETM_FORMAT) != 1 || ReadDword(Trainer, Size, ETM_SIZE) > Size)
        return "not a trainer file (.etm, format 1)";
    if (ReadDword(Trainer, Size, ETM_HELPER_ENTRY))
        return "it needs a dashboard's helper routines, which OXOS does not have";
    ULONG entry = ReadDword(Trainer, Size, ETM_ENTRY);
    ULONG switches = ReadDword(Trainer, Size, ETM_SWITCHES);
    if (!entry || entry >= Size || switches > Size || Cheats > Size - switches)
        return "its header points outside the file";
    ULONG ids = ReadDword(Trainer, Size, ETM_TITLE_IDS);
    for (ULONG i = 0; i < 3; i++) {
        if (ReadDword(Trainer, Size, ids + 4 * i) == TitleId)
            return nullptr;
    }
    return "it is for other titles";
}
