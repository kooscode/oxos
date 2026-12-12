// The mode word of OXOS's own boot screens (shared/boot_display/boot_mode_word.h): which word each AV pack and video standard gets (spec/stock/22 §8.3,
// spec/oxos_internal/02_display_modes.md §7).
#include "kernel_test.h"

#include <boot_display/boot_mode_word.h>

namespace {

constexpr uint32_t SCART = 0, HDTV = 1, VGA = 2, COMPOSITE = 6, NTSC = 1, JAPAN = 2, PAL = 3;

// The word for a console whose user's video flags are Flags.
uint32_t Word(uint32_t avPack, uint32_t standard, uint32_t flags = 0) {
    return oxos::boot_display::BootModeWord(avPack, standard, [flags] {
        return flags;
    });
}

} // namespace

// Each pack gets the word its cable shows.
TEST(BootModeWord, EachPack) {
    EXPECT_EQ(Word(COMPOSITE, NTSC), 0x04010101u);
    EXPECT_EQ(Word(COMPOSITE, JAPAN), 0x04010103u);
    EXPECT_EQ(Word(COMPOSITE, PAL), 0x44030307u);
    EXPECT_EQ(Word(SCART, NTSC), 0x20010101u);
    EXPECT_EQ(Word(SCART, PAL), 0x60030307u);
    EXPECT_EQ(Word(HDTV, NTSC), 0x0801010Du) << "interlaced, unless the user's video flags allow 480p";
    EXPECT_EQ(Word(HDTV, NTSC, oxos::boot_display::VIDEO_FLAG_480P), 0x88070701u);
    EXPECT_EQ(Word(HDTV, PAL, oxos::boot_display::VIDEO_FLAG_480P), 0x48030314u);
    EXPECT_EQ(Word(VGA, NTSC), 0x88070701u);
}

// A VGA pack gets 640x480 on a PAL console too.
TEST(BootModeWord, VGAOnPAL) {
    // A VGA monitor shows 640x480 at 60 Hz whatever the console's TV standard is. The stock kernel has no word for a VGA pack on a 50 Hz PAL console
    // and shows nothing; following it, OXOS's splash, File Manager and error screens had no picture there either.
    EXPECT_EQ(Word(VGA, PAL), 0x88070701u);
}
