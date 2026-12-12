// The EEPROM settings (kernel/src/hardware/chipset/eeprom.cpp) on a chip that is blank or cannot be read (spec/stock/12 §3), over the harness's chip
// (host/fake_eeprom.cpp).
#include "kernel_test.h"
#include <hardware/chipset/chipset.h>

#include <cstring>

namespace host {
extern UCHAR FakeEeprom[256];
extern bool FakeEepromReadsFail, FakeEepromWritesFail;
extern ULONG FakeEepromWordsWritten;
} // namespace host

namespace {
constexpr NTSTATUS BLANK_EEPROM = (NTSTATUS)0xC0000184, IO_ERROR = (NTSTATUS)0xC0000185;
constexpr ULONG WHOLE_IMAGE = 0xFFFF, USER_SECTION = 0x60, USER_SECTION_SIZE = 0x60, LANGUAGE = 0x07, LANGUAGE_OFFSET = 0x30;

class Eeprom : public ::testing::Test {
  protected:
    // The chip with Fill in every byte, and the kernel's copy of it forgotten (a write that fails does that).
    void SetUp() override {
        host::FakeEepromReadsFail = false;
        host::FakeEepromWritesFail = true;
        static UCHAR differs;
        UCHAR image[256] = {};
        image[0] = ++differs; // never what the kernel's copy holds: a word is written, and fails
        ExSaveNonVolatileSetting(WHOLE_IMAGE, 3, image, sizeof(image));
        host::FakeEepromWritesFail = false;
        memset(host::FakeEeprom, 0xFF, sizeof(host::FakeEeprom));
        host::FakeEepromWordsWritten = 0;
    }
    void TearDown() override {
        host::FakeEepromReadsFail = false;
    }
};

// The section's sum with end-around carry: 0xFFFFFFFF for a valid one.
ULONG SectionSum(const UCHAR *section, ULONG bytes) {
    unsigned long long sum = 0;
    for (ULONG i = 0; i < bytes; i += 4) {
        ULONG word;
        memcpy(&word, section + i, 4);
        sum += word;
    }
    while (sum >> 32)
        sum = (sum & 0xFFFFFFFF) + (sum >> 32);
    return (ULONG)sum;
}
} // namespace

// A blank chip is not read as settings.
TEST_F(Eeprom, BlankChip) {
    ULONG type, value = 0x12345678, length;
    EXPECT_EQ(ExQueryNonVolatileSetting(LANGUAGE, &type, &value, sizeof(value), &length), BLANK_EEPROM);
    EXPECT_EQ(value, 0x12345678u) << "the caller's buffer is left alone";
    UCHAR all[256];
    EXPECT_EQ(ExQueryNonVolatileSetting(WHOLE_IMAGE, &type, all, sizeof(all), &length), BLANK_EEPROM);
}

// A whole image is written to a blank chip and to one that cannot be read.
TEST_F(Eeprom, WriteWholeImage) {
    UCHAR image[256];
    for (ULONG i = 0; i < sizeof(image); i++)
        image[i] = (UCHAR)(i * 7 + 1);
    EXPECT_EQ(ExSaveNonVolatileSetting(WHOLE_IMAGE, 3, image, sizeof(image)), STATUS_SUCCESS);
    EXPECT_EQ(memcmp(host::FakeEeprom, image, sizeof(image)), 0) << "a blank chip takes the image: this is how a console is restored";

    SetUp();
    host::FakeEepromReadsFail = true;
    EXPECT_EQ(ExSaveNonVolatileSetting(WHOLE_IMAGE, 3, image, sizeof(image)), STATUS_SUCCESS);
    EXPECT_EQ(memcmp(host::FakeEeprom, image, sizeof(image)), 0) << "and so does a chip whose reads fail";
    EXPECT_EQ(host::FakeEepromWordsWritten, 128u);
}

// A setting saved to a blank chip starts its section from zeros.
TEST_F(Eeprom, SaveToBlankChip) {
    ULONG language = 2;
    EXPECT_EQ(ExSaveNonVolatileSetting(LANGUAGE, 4, &language, sizeof(language)), STATUS_SUCCESS);
    const UCHAR *section = host::FakeEeprom + USER_SECTION;
    EXPECT_EQ(SectionSum(section, USER_SECTION_SIZE), 0xFFFFFFFFu) << "a valid checksum";
    ULONG saved;
    memcpy(&saved, section + LANGUAGE_OFFSET, 4);
    EXPECT_EQ(saved, 2u);
    for (ULONG i = 4; i < USER_SECTION_SIZE; i++) {
        if (i < LANGUAGE_OFFSET || i >= LANGUAGE_OFFSET + 4)
            ASSERT_EQ(section[i], 0) << "the other settings are zeros, not the blank chip's 0xFF: offset " << i;
    }
    EXPECT_EQ(host::FakeEeprom[0x10], 0xFF) << "nothing outside the user section is written";
}

// A setting is not saved when the chip cannot be read.
TEST_F(Eeprom, SaveToUnreadableChip) {
    // OXOS's own choice: the stock kernel writes the section from zeros here, which loses every other setting after one failed read.
    host::FakeEepromReadsFail = true;
    ULONG language = 2;
    EXPECT_EQ(ExSaveNonVolatileSetting(LANGUAGE, 4, &language, sizeof(language)), IO_ERROR);
    EXPECT_EQ(host::FakeEepromWordsWritten, 0u);
}
