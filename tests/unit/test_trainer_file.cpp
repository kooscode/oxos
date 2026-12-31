// The checks of a trainer file before it runs (spec/oxos_internal/37 §3 step 5, kernel/extensions/oxos_trainers/trainer_checks.h).
#include "kernel_test.h"

#include <cstring>
#include <vector>

#include "../../kernel/extensions/oxos_trainers/trainer_checks.h"

namespace {

constexpr ULONG TITLE = 0x584B04B8;
constexpr ULONG SWITCHES = 0x40, TEXTS = 0x50, IDS = 0x70, ENTRY = 0x20, SIZE = 0x100;

// A good trainer with two cheats.
struct Trainer {
    std::vector<UCHAR> Bytes = std::vector<UCHAR>(SIZE);

    void Set(ULONG Offset, ULONG Value) {
        memcpy(&Bytes[Offset], &Value, 4);
    }
    Trainer() {
        Set(ETM_SIZE, SIZE);
        Bytes[ETM_FORMAT] = 1;
        Set(ETM_SWITCHES, SWITCHES);
        Set(ETM_TEXTS, TEXTS);
        Set(ETM_TITLE_IDS, IDS);
        Set(ETM_ENTRY, ENTRY);
        for (ULONG i = 0; i < 4; i++) // its name, its author, two cheats
            Set(TEXTS + 4 * i, 0x80);
        Set(IDS, TITLE);
    }
    ULONG Cheats() const {
        return CountCheats(Bytes.data(), Bytes.size());
    }
    const char *Check() const {
        return CheckTrainer(Bytes.data(), Bytes.size(), TITLE, Cheats());
    }
};

} // namespace

TEST(TrainerFile, GoodFile) {
    Trainer t;
    EXPECT_EQ(t.Cheats(), 2u);
    EXPECT_EQ(t.Check(), nullptr);
}

TEST(TrainerFile, SwitchesOutside) {
    Trainer t;
    t.Set(ETM_SWITCHES, SIZE - 2); // the last two bytes: still inside
    EXPECT_EQ(t.Check(), nullptr);
    t.Set(ETM_SWITCHES, SIZE - 1);
    EXPECT_NE(t.Check(), nullptr);
    t.Set(ETM_SWITCHES, 0xFFFFFFFF); // plus two cheats this wraps to 1: a write in front of the trainer
    EXPECT_NE(t.Check(), nullptr);
    t.Set(ETM_SWITCHES, 0xFFFFFFFE);
    EXPECT_NE(t.Check(), nullptr);
}

TEST(TrainerFile, EntryOutside) {
    Trainer t;
    t.Set(ETM_ENTRY, SIZE);
    EXPECT_NE(t.Check(), nullptr);
    t.Set(ETM_ENTRY, 0);
    EXPECT_NE(t.Check(), nullptr);
}

TEST(TrainerFile, TablesOutside) {
    for (ULONG at : {SIZE - 3, SIZE, (ULONG)0xFFFFFFF0, (ULONG)0xFFFFFFFF}) {
        Trainer t;
        t.Set(ETM_TEXTS, at);
        EXPECT_EQ(t.Cheats(), 0u) << at;
        t.Set(ETM_TITLE_IDS, at);
        EXPECT_NE(t.Check(), nullptr) << at;
    }
}

TEST(TrainerFile, CutShort) {
    Trainer t;
    t.Bytes.resize(SIZE - 1);
    EXPECT_NE(t.Check(), nullptr);
    t.Bytes.resize(4);
    EXPECT_NE(t.Check(), nullptr);
    t.Bytes.resize(0);
    EXPECT_NE(CheckTrainer(t.Bytes.data(), 0, TITLE, 0), nullptr);
}

TEST(TrainerFile, OtherTitle) {
    Trainer t;
    EXPECT_NE(CheckTrainer(t.Bytes.data(), SIZE, TITLE + 1, 2), nullptr);
}
