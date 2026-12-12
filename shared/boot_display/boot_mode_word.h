// The mode word of OXOS's boot screens (the splash, the fatal-error screens): the one the reference's boot animation would choose for the AV pack and the video
// standard (spec/stock/22 §8.3; 4:3), so the encoder sends what the cable expects (component YPbPr on the HDTV pack, not composite). Deviation
// (spec/oxos_internal/02_display_modes.md §7): on the HDTV pack the reference starts in 480i; OXOS uses 480p when the user's video flags allow it, the mode
// titles and dashboards then choose, so the next 640x480 mode set (the boot video player, spec/oxos_internal/38 §4) keeps the signal (user, 2026-11-17).
// And on a VGA pack a PAL console gets the word an NTSC one gets, where the reference's boot animation shows nothing (since 2026-12-11).
// Shared by the kernel (hardware/video/video.cpp) and oxos_loader.xbe, which shows the same picture in the same mode before it hands the console to OXOS
// (spec/oxos_internal/55 §3): the kernel then continues on the same signal. Header-only, no kernel calls: the caller reads the settings.
#pragma once

#include <c_library.h>

namespace oxos::boot_display {

constexpr uint32_t VIDEO_FLAG_480P = 0x80000; // the user's video flags (EEPROM setting 8): 480p allowed

// AvPack: the SMC's AV pack code (register 4, 7 = none). Standard: the factory setting 0x103's bits 8-15 (1 NTSC-M, 2 NTSC-J, 3 PAL). ReadVideoFlags returns
// EEPROM setting 8 (0 when it cannot be read); it is called only for the HDTV pack.
template <typename READ_VIDEO_FLAGS> inline uint32_t BootModeWord(uint32_t AvPack, uint32_t Standard, READ_VIDEO_FLAGS ReadVideoFlags) {
    bool pal = Standard == 3, japan = Standard == 2;
    switch (AvPack & 7) {
    case 0: // SCART
        return pal ? 0x60030307 : japan ? 0x20010103 : 0x20010101;
    case 1: // HDTV (component): 480p when the user's video flags allow it (setting 8, bit 19, as titles choose), else the interlaced SD row
        if (!pal && (ReadVideoFlags() & VIDEO_FLAG_480P))
            return 0x88070701;
        return pal ? 0x48030314 : 0x0801010D;
    case 2: // VGA: 640x480 at 60 Hz, which a VGA monitor shows whatever the console's TV standard is (the reference has no word for a 50 Hz PAL console)
        return 0x88070701;
    default: // composite, S-video, RF
        return pal ? 0x44030307 : japan ? 0x04010103 : 0x04010101;
    }
}

} // namespace oxos::boot_display
