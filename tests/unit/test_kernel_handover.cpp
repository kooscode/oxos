// The kernel hand-over's image checks and staging (shared/kernel_handover, spec/oxos_internal/54 §3-§4, spec/oxos_internal/55): what Kernel From Disk and
// oxos_loader.xbe both use, on a small image built here (a payload header, a version record, a key block, a kernel stored as plain deflate blocks, a splash).
#include "kernel_test.h"

#include <cstring>
#include <vector>

#include <kernel_handover/audio_processor.h>
#include <kernel_handover/kernel_handover.h>

using namespace oxos::kernel_handover;

namespace {

constexpr uint32_t KERNEL_OFFSET = 0x7110, KEYS_OFFSET = 0x6040, KEYS_SIZE = 0x100, SPLASH_OFFSET = 0xA000, SPLASH_ROOM = 0x200;
constexpr uint32_t KERNEL_SIZE = 0x2345, ENTRY_RVA = 0x1234, STAGE_PHYSICAL = 0x01800000, SPLASH_LENGTH = 100;

void Put32(std::vector<uint8_t> &Bytes, uint32_t Offset, uint32_t Value) {
    std::memcpy(Bytes.data() + Offset, &Value, 4);
}

uint32_t Get32(const uint8_t *Bytes, uint32_t Offset) {
    uint32_t value;
    std::memcpy(&value, Bytes + Offset, 4);
    return value;
}

// A kernel image: a PE header at 0x80 with its entry point and image base, the rest a pattern.
std::vector<uint8_t> MakeKernel() {
    std::vector<uint8_t> kernel(KERNEL_SIZE);
    for (uint32_t i = 0; i < KERNEL_SIZE; i++)
        kernel[i] = (uint8_t)(i * 7 + 3);
    kernel[0] = 'M';
    kernel[1] = 'Z';
    Put32(kernel, 0x3C, 0x80);
    Put32(kernel, 0x80, 0x4550);
    Put32(kernel, 0x80 + 0x28, ENTRY_RVA);
    Put32(kernel, 0x80 + 0x34, KERNEL_BASE);
    return kernel;
}

// The image (256 KB): the payload header, the version record, the key block, the kernel as one stored deflate block and the splash.
std::vector<uint8_t> MakeImage(const std::vector<uint8_t> &Kernel) {
    std::vector<uint8_t> image(0x40000, 0xFF);
    uint32_t packed = 5 + (uint32_t)Kernel.size();
    Put32(image, PAYLOAD_OFFSET, PAYLOAD_MAGIC);
    Put32(image, PAYLOAD_OFFSET + 4, KERNEL_OFFSET);
    Put32(image, PAYLOAD_OFFSET + 8, packed);
    Put32(image, PAYLOAD_OFFSET + 12, (uint32_t)Kernel.size());
    Put32(image, PAYLOAD_OFFSET + 16, KEYS_OFFSET);
    Put32(image, PAYLOAD_OFFSET + 20, KEYS_SIZE);
    Put32(image, PAYLOAD_OFFSET + 24, SPLASH_OFFSET);
    Put32(image, PAYLOAD_OFFSET + 28, SPLASH_ROOM);
    Put32(image, VERSION_OFFSET, VERSION_MAGIC);
    std::memset(image.data() + VERSION_OFFSET + 4, 0, 16);
    std::memcpy(image.data() + VERSION_OFFSET + 4, "0.6.10", 6);
    Put32(image, VERSION_OFFSET + 20, 0x12345678);
    for (uint32_t i = 0; i < KEYS_SIZE; i++)
        image[KEYS_OFFSET + i] = (uint8_t)(0xA0 + i);
    // A final stored block (RFC 1951 §3.2.4): the header bits, then LEN and its complement, then the bytes.
    uint16_t length = (uint16_t)Kernel.size();
    image[KERNEL_OFFSET] = 0x01;
    std::memcpy(image.data() + KERNEL_OFFSET + 1, &length, 2);
    uint16_t complement = (uint16_t)~length;
    std::memcpy(image.data() + KERNEL_OFFSET + 3, &complement, 2);
    std::memcpy(image.data() + KERNEL_OFFSET + 5, Kernel.data(), Kernel.size());
    std::memcpy(image.data() + SPLASH_OFFSET, "XKSPLASH", 8);
    Put32(image, SPLASH_OFFSET + 8, 2);
    Put32(image, SPLASH_OFFSET + 12, SPLASH_LENGTH);
    return image;
}

const uint8_t TRAMPOLINE[] = {0xFA, 0xF4, 0xEB, 0xFD};

} // namespace

TEST(KernelHandover, ReadsAnImage) {
    std::vector<uint8_t> image = MakeImage(MakeKernel());
    IMAGE found;
    ASSERT_EQ(ReadImage(image.data(), (uint32_t)image.size(), found), Problem::NONE);
    EXPECT_EQ(found.KernelOffset, KERNEL_OFFSET);
    EXPECT_EQ(found.KernelSize, KERNEL_SIZE);
    EXPECT_EQ(found.KeysOffset, KEYS_OFFSET);
    EXPECT_EQ(found.KeysSize, KEYS_SIZE);
    EXPECT_STREQ(found.Version, "0.6.10");
    EXPECT_EQ(found.Stamp, 0x12345678u);
    EXPECT_EQ(found.SplashOffset, SPLASH_OFFSET);
    EXPECT_EQ(found.SplashSize, 20 + SPLASH_LENGTH);
    EXPECT_EQ(GetStageSize(found), STAGE_KERNEL + 0x3000 + 0x1000);
}

// Stages the kernel, the keys, the splash and the record.
TEST(KernelHandover, Stages) {
    std::vector<uint8_t> kernel = MakeKernel();
    std::vector<uint8_t> image = MakeImage(kernel);
    IMAGE found;
    ASSERT_EQ(ReadImage(image.data(), (uint32_t)image.size(), found), Problem::NONE);
    std::vector<uint8_t> stage(GetStageSize(found), 0xCC);
    ASSERT_EQ(StageImage(found, stage.data(), STAGE_PHYSICAL, TRAMPOLINE, sizeof(TRAMPOLINE)), Problem::NONE);

    EXPECT_EQ(std::memcmp(stage.data() + STAGE_KERNEL, kernel.data(), kernel.size()), 0);
    EXPECT_EQ(std::memcmp(stage.data() + STAGE_KEYS, image.data() + KEYS_OFFSET, KEYS_SIZE), 0);
    uint32_t splashStage = STAGE_KERNEL + RoundUp(KERNEL_SIZE, 0x1000);
    EXPECT_EQ(std::memcmp(stage.data() + splashStage, image.data() + SPLASH_OFFSET, 20 + SPLASH_LENGTH), 0);
    EXPECT_EQ(std::memcmp(stage.data() + TRAMPOLINE_CODE, TRAMPOLINE, sizeof(TRAMPOLINE)), 0);

    // Page 2's splash record and the record's own part.
    EXPECT_EQ(Get32(stage.data(), STAGE_PAGE2 + SPLASH_RECORD), SPLASH_RECORD_MAGIC);
    EXPECT_EQ(Get32(stage.data(), STAGE_PAGE2 + SPLASH_RECORD + 4), SPLASH_RAM);
    EXPECT_EQ(Get32(stage.data(), STAGE_PAGE2 + SPLASH_RECORD + 8), 20 + SPLASH_LENGTH);
    RECORD &record = GetStagedRecord(stage.data());
    EXPECT_EQ(record.Magic, RECORD_MAGIC);
    EXPECT_EQ(record.Self, STAGE_PHYSICAL + STAGE_RECORD);
    EXPECT_EQ(record.Version, RECORD_VERSION);
    EXPECT_EQ(record.Flags, 0u);

    // The trampoline's parameters: the entry, the keys, the record, the three copies and the flat GDT.
    auto p = (const TRAMPOLINE_PARAMETERS *)stage.data();
    EXPECT_EQ(p->Entry, KERNEL_BASE + ENTRY_RVA);
    EXPECT_EQ(p->Keys, STAGE_PHYSICAL + STAGE_KEYS);
    EXPECT_EQ(p->Record, STAGE_PHYSICAL + STAGE_RECORD);
    ASSERT_EQ(p->CopyCount, 3u);
    EXPECT_EQ(p->Copies[0].Source, STAGE_PHYSICAL + STAGE_KERNEL);
    EXPECT_EQ(p->Copies[0].Destination, KERNEL_PHYSICAL);
    EXPECT_EQ(p->Copies[0].Bytes, KERNEL_SIZE);
    EXPECT_EQ(p->Copies[1].Source, STAGE_PHYSICAL + STAGE_PAGE2);
    EXPECT_EQ(p->Copies[1].Destination, 0x2000u);
    EXPECT_EQ(p->Copies[1].Bytes, 0x1000u);
    EXPECT_EQ(p->Copies[2].Source, STAGE_PHYSICAL + splashStage);
    EXPECT_EQ(p->Copies[2].Destination, SPLASH_RAM);
    EXPECT_EQ(p->Copies[2].Bytes, 20 + SPLASH_LENGTH);
    EXPECT_EQ(p->Gdt[1], 0x00CF9A000000FFFFULL);
    EXPECT_EQ(p->Gdt[2], 0x00CF92000000FFFFULL);
    EXPECT_EQ(p->GdtLimit, 23);
    EXPECT_EQ(p->GdtBase, STAGE_PHYSICAL + 0x80);

    // A frame under the kernel's copy is written over; one at 8 MB is not.
    EXPECT_TRUE(CopiesWriteInto(stage.data(), 0x00011000, 0x1000));
    EXPECT_TRUE(CopiesWriteInto(stage.data(), SPLASH_RAM - 0x1000, 0x1001));
    EXPECT_FALSE(CopiesWriteInto(stage.data(), 0x00800000, 0x12C000));
}

// Refuses what it cannot hand over.
TEST(KernelHandover, Refuses) {
    std::vector<uint8_t> kernel = MakeKernel();
    IMAGE found;

    std::vector<uint8_t> image = MakeImage(kernel);
    EXPECT_EQ(ReadImage(image.data(), 0x20000, found), Problem::NOT_OXOS); // too small for an image

    image = MakeImage(kernel);
    Put32(image, PAYLOAD_OFFSET, 0);
    EXPECT_EQ(ReadImage(image.data(), (uint32_t)image.size(), found), Problem::NOT_OXOS);

    image = MakeImage(kernel);
    Put32(image, PAYLOAD_OFFSET + 8, 0x40000); // the stream runs past the end
    EXPECT_EQ(ReadImage(image.data(), (uint32_t)image.size(), found), Problem::NOT_OXOS);

    image = MakeImage(kernel);
    Put32(image, VERSION_OFFSET, 0); // built before Kernel From Disk
    EXPECT_EQ(ReadImage(image.data(), (uint32_t)image.size(), found), Problem::TOO_OLD);

    kernel[0x80] = 'X'; // not a PE image
    image = MakeImage(kernel);
    ASSERT_EQ(ReadImage(image.data(), (uint32_t)image.size(), found), Problem::NONE);
    std::vector<uint8_t> stage(GetStageSize(found));
    EXPECT_EQ(StageImage(found, stage.data(), STAGE_PHYSICAL, TRAMPOLINE, sizeof(TRAMPOLINE)), Problem::NO_UNPACK);

    kernel = MakeKernel();
    image = MakeImage(kernel);
    image[KERNEL_OFFSET + 3] ^= 1; // LEN's complement wrong: the stream does not unpack
    ASSERT_EQ(ReadImage(image.data(), (uint32_t)image.size(), found), Problem::NONE);
    EXPECT_EQ(StageImage(found, stage.data(), STAGE_PHYSICAL, TRAMPOLINE, sizeof(TRAMPOLINE)), Problem::NO_UNPACK);
}

TEST(KernelHandover, ImageWithoutSplash) {
    std::vector<uint8_t> image = MakeImage(MakeKernel());
    Put32(image, PAYLOAD_OFFSET + 24, 0);
    IMAGE found;
    ASSERT_EQ(ReadImage(image.data(), (uint32_t)image.size(), found), Problem::NONE);
    EXPECT_EQ(found.SplashSize, 0u);
    std::vector<uint8_t> stage(GetStageSize(found));
    ASSERT_EQ(StageImage(found, stage.data(), STAGE_PHYSICAL, TRAMPOLINE, sizeof(TRAMPOLINE)), Problem::NONE);
    EXPECT_EQ(((const TRAMPOLINE_PARAMETERS *)stage.data())->CopyCount, 2u);
    EXPECT_EQ(Get32(stage.data(), STAGE_PAGE2 + SPLASH_RECORD + 8), 0u);
}

// --- The audio processor stopped (spec/oxos_internal/46 §3a)

namespace {

// Memory in place of the APU's registers, as a title leaves them with a voice playing: the front end waiting at a trap, both DSPs running.
struct ApuRegisters {
    std::vector<uint32_t> Words = std::vector<uint32_t>(0x60000 / 4, 0x5A5A5A5A);
    uint32_t &operator[](uint32_t Offset) {
        return Words[Offset / 4];
    }
    ApuRegisters() {
        (*this)[APU_INTERRUPT_ENABLE] = 0x71;
        (*this)[APU_FRONT_END_WRITABLE] = 0;
        (*this)[APU_FRONT_END_CONTROL] = 0x00079FEF;
        (*this)[APU_SETUP_ENGINE_CONTROL] = 0x0F;
        (*this)[APU_GLOBAL_DSP_RESET] = 3;
        (*this)[APU_ENCODE_DSP_RESET] = 3;
    }
};

} // namespace

// A running APU is halted, given time to end its frame, and only then loses its voices and DSPs; no other register changes.
TEST(AudioProcessor, StopRunning) {
    ApuRegisters apu;
    auto expected = apu;
    int stalls = 0;
    StopAudioProcessor((uintptr_t)apu.Words.data(), [&](uint32_t microSeconds) {
        stalls++;
        EXPECT_GE(microSeconds, 667u);
        EXPECT_EQ(apu[APU_INTERRUPT_ENABLE], 0x70u);
        EXPECT_EQ(apu[APU_FRONT_END_WRITABLE], 1u);
        EXPECT_EQ(apu[APU_FRONT_END_CONTROL], 0x00079F8Fu);
        EXPECT_EQ(apu[APU_SETUP_ENGINE_CONTROL], 0x07u);
        EXPECT_EQ(apu[APU_FIRST_VOICE_LIST], 0x5A5A5A5Au) << "the voice lists wait for the frame's end";
        EXPECT_EQ(apu[APU_GLOBAL_DSP_RESET], 3u) << "so do the DSPs";
    });
    EXPECT_EQ(stalls, 1);
    expected[APU_INTERRUPT_ENABLE] = 0x70;
    expected[APU_FRONT_END_WRITABLE] = 1;
    expected[APU_FRONT_END_CONTROL] = 0x00079F8F;
    expected[APU_SETUP_ENGINE_CONTROL] = 0x07;
    for (uint32_t list = 0x2054; list <= 0x2074; list += 4)
        expected[list] = 0xFFFF;
    expected[APU_GLOBAL_DSP_RESET] = 0;
    expected[APU_ENCODE_DSP_RESET] = 1;
    EXPECT_EQ(apu.Words, expected.Words);
}

// An APU whose setup engine is off is left as it is.
TEST(AudioProcessor, StopIdle) {
    ApuRegisters apu;
    apu[APU_SETUP_ENGINE_CONTROL] = 0x07;
    auto expected = apu;
    StopAudioProcessor((uintptr_t)apu.Words.data(), [](uint32_t) {
        ADD_FAILURE() << "nothing to wait for";
    });
    EXPECT_EQ(apu.Words, expected.Words);
}
