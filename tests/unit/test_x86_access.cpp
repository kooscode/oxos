// oxos_usb's instruction emulation (shared/x86_access, spec/oxos_internal/50 §5): the forms the XDK's and a clang-built title's USB code use on the OHCI
// registers.
#include "kernel_test.h"

#include <cstring>
#include <vector>

#include <x86_access/x86_access.h>

using namespace oxos::x86_access;

namespace {

constexpr uint32_t BASE = 0xFED00000, LAST = BASE + 0xFFF;
constexpr uint32_t CF = 0x1, PF = 0x4, ZF = 0x40, SF = 0x80, OF = 0x800;
enum REGISTER { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI };

// A fake register page and a log of the accesses.
struct FAKE_PAGE {
    uint8_t Bytes[0x1000] = {};
    std::vector<std::string> Log;
};

uint32_t ReadPage(uint32_t Address, uint32_t Size, void *Context) {
    auto &page = *static_cast<FAKE_PAGE *>(Context);
    uint32_t value = 0;
    std::memcpy(&value, page.Bytes + (Address - BASE), Size);
    char line[64];
    snprintf(line, sizeof(line), "R%u %03x", Size, Address - BASE);
    page.Log.push_back(line);
    return value;
}

void WritePage(uint32_t Address, uint32_t Size, uint32_t Value, void *Context) {
    auto &page = *static_cast<FAKE_PAGE *>(Context);
    std::memcpy(page.Bytes + (Address - BASE), &Value, Size);
    char line[64];
    snprintf(line, sizeof(line), "W%u %03x %x", Size, Address - BASE, Value);
    page.Log.push_back(line);
}

// Emulates Code (padded to 15 bytes) with Registers against Page.
X86_EMULATION Emulate(std::vector<uint8_t> Code, X86_REGISTERS &Registers, FAKE_PAGE &Page) {
    Code.resize(16, 0x90);
    X86_MEMORY memory = {ReadPage, WritePage, &Page};
    return EmulateAccess(Code.data(), Registers, BASE, LAST, memory);
}

X86_REGISTERS Fresh() {
    X86_REGISTERS r = {};
    r.General[ESI] = BASE;
    r.Eip = 0x1000;
    return r;
}

void Store32(FAKE_PAGE &Page, uint32_t Offset, uint32_t Value) {
    std::memcpy(Page.Bytes + Offset, &Value, 4);
}

uint32_t Load32(FAKE_PAGE &Page, uint32_t Offset) {
    uint32_t value;
    std::memcpy(&value, Page.Bytes + Offset, 4);
    return value;
}

} // namespace

TEST(X86Access, LoadBasePlusDisplacement) {
    FAKE_PAGE page;
    Store32(page, 0x08, 0x12345678);
    X86_REGISTERS r = Fresh();
    EXPECT_EQ(Emulate({0x8B, 0x46, 0x08}, r, page), X86_EMULATION::DONE); // mov eax, [esi+8]
    EXPECT_EQ(r.General[EAX], 0x12345678u);
    EXPECT_EQ(r.Eip, 0x1003u);
    EXPECT_EQ(page.Log, (std::vector<std::string>{"R4 008"}));
}

// A load through a base register alone, and through a 32-bit displacement.
TEST(X86Access, LoadAddressForms) {
    FAKE_PAGE page;
    Store32(page, 0x00, 0x10);
    Store32(page, 0x54, 0x0103);
    X86_REGISTERS r = Fresh();
    EXPECT_EQ(Emulate({0x8B, 0x0E}, r, page), X86_EMULATION::DONE); // mov ecx, [esi]
    EXPECT_EQ(r.General[ECX], 0x10u);
    r.General[EBX] = BASE;
    EXPECT_EQ(Emulate({0x8B, 0x93, 0x54, 0x00, 0x00, 0x00}, r, page), X86_EMULATION::DONE); // mov edx, [ebx+0x54]
    EXPECT_EQ(r.General[EDX], 0x103u);
    EXPECT_EQ(r.Eip, 0x1000u + 2 + 6);
}

TEST(X86Access, StoreRegisterAndImmediate) {
    FAKE_PAGE page;
    X86_REGISTERS r = Fresh();
    r.General[ECX] = 0xBE;
    EXPECT_EQ(Emulate({0x89, 0x4E, 0x04}, r, page), X86_EMULATION::DONE); // mov [esi+4], ecx
    EXPECT_EQ(Emulate({0xC7, 0x46, 0x10, 0x33, 0x00, 0x00, 0x80}, r, page), X86_EMULATION::DONE); // mov dword [esi+0x10], 0x80000033
    EXPECT_EQ(Load32(page, 0x04), 0xBEu);
    EXPECT_EQ(Load32(page, 0x10), 0x80000033u);
    EXPECT_EQ(r.Eip, 0x1000u + 3 + 7);
}

TEST(X86Access, StoreScaledIndex) {
    FAKE_PAGE page;
    X86_REGISTERS r = Fresh();
    r.General[ECX] = 2;
    r.General[EAX] = 0x10;
    EXPECT_EQ(Emulate({0x89, 0x44, 0x8E, 0x54}, r, page), X86_EMULATION::DONE); // mov [esi+ecx*4+0x54], eax: port 3's status
    EXPECT_EQ(Load32(page, 0x5C), 0x10u);
}

TEST(X86Access, AbsoluteAddresses) {
    FAKE_PAGE page;
    Store32(page, 0x0C, 0x44);
    X86_REGISTERS r = Fresh();
    EXPECT_EQ(Emulate({0xA1, 0x0C, 0x00, 0xD0, 0xFE}, r, page), X86_EMULATION::DONE); // mov eax, [0xFED0000C]
    EXPECT_EQ(r.General[EAX], 0x44u);
    EXPECT_EQ(Emulate({0x8B, 0x0D, 0x0C, 0x00, 0xD0, 0xFE}, r, page), X86_EMULATION::DONE); // mov ecx, [0xFED0000C] (ModRM disp32)
    EXPECT_EQ(r.General[ECX], 0x44u);
    r.General[EAX] = 7;
    EXPECT_EQ(Emulate({0xA3, 0x20, 0x00, 0xD0, 0xFE}, r, page), X86_EMULATION::DONE); // mov [0xFED00020], eax
    EXPECT_EQ(Load32(page, 0x20), 7u);
}

TEST(X86Access, TestSetsFlags) {
    FAKE_PAGE page;
    Store32(page, 0x0C, 0x04);
    X86_REGISTERS r = Fresh();
    r.General[EAX] = 0x02;
    r.EFlags = CF | OF;
    EXPECT_EQ(Emulate({0x85, 0x46, 0x0C}, r, page), X86_EMULATION::DONE); // test [esi+0xC], eax: no common bit
    EXPECT_EQ(r.EFlags & (ZF | CF | OF), ZF);
    EXPECT_EQ(Emulate({0xF7, 0x46, 0x0C, 0x04, 0x00, 0x00, 0x00}, r, page), X86_EMULATION::DONE); // test dword [esi+0xC], 4
    EXPECT_EQ(r.EFlags & ZF, 0u);
    EXPECT_EQ(page.Log.size(), 2u); // reads only
}

TEST(X86Access, ReadModifyWrite) {
    FAKE_PAGE page;
    Store32(page, 0x04, 0x30);
    Store32(page, 0x10, 0xFF);
    X86_REGISTERS r = Fresh();
    EXPECT_EQ(Emulate({0x81, 0x0D, 0x04, 0x00, 0xD0, 0xFE, 0x80, 0x00, 0x00, 0x00}, r, page), X86_EMULATION::DONE); // or dword [0xFED00004], 0x80
    EXPECT_EQ(Load32(page, 0x04), 0xB0u);
    EXPECT_EQ(Emulate({0x83, 0x66, 0x10, 0xFE}, r, page), X86_EMULATION::DONE); // and dword [esi+0x10], -2
    EXPECT_EQ(Load32(page, 0x10), 0xFEu);
    r.General[EDX] = 0x100;
    EXPECT_EQ(Emulate({0x09, 0x56, 0x10}, r, page), X86_EMULATION::DONE); // or [esi+0x10], edx
    EXPECT_EQ(Load32(page, 0x10), 0x1FEu);
    EXPECT_EQ(page.Log, (std::vector<std::string>{"R4 004", "W4 004 b0", "R4 010", "W4 010 fe", "R4 010", "W4 010 1fe"}));
}

// Register-with-memory operations, and compare.
TEST(X86Access, RegisterOpMemory) {
    FAKE_PAGE page;
    Store32(page, 0x0C, 5);
    X86_REGISTERS r = Fresh();
    r.General[EAX] = 3;
    EXPECT_EQ(Emulate({0x3B, 0x46, 0x0C}, r, page), X86_EMULATION::DONE); // cmp eax, [esi+0xC]: 3 - 5 borrows, negative
    EXPECT_EQ(r.EFlags & (CF | ZF | SF), CF | SF);
    EXPECT_EQ(r.General[EAX], 3u);
    EXPECT_EQ(Emulate({0x0B, 0x46, 0x0C}, r, page), X86_EMULATION::DONE); // or eax, [esi+0xC]
    EXPECT_EQ(r.General[EAX], 7u);
    EXPECT_EQ(Emulate({0x83, 0x7E, 0x0C, 0x05}, r, page), X86_EMULATION::DONE); // cmp dword [esi+0xC], 5
    EXPECT_EQ(r.EFlags & (CF | ZF | PF), ZF | PF);
    EXPECT_EQ(Load32(page, 0x0C), 5u); // cmp writes nothing
}

TEST(X86Access, NarrowForms) {
    FAKE_PAGE page;
    Store32(page, 0x00, 0x8091A2B3);
    X86_REGISTERS r = Fresh();
    r.General[EAX] = 0xFFFFFFFF;
    EXPECT_EQ(Emulate({0x0F, 0xB7, 0x46, 0x02}, r, page), X86_EMULATION::DONE); // movzx eax, word [esi+2]
    EXPECT_EQ(r.General[EAX], 0x8091u);
    EXPECT_EQ(Emulate({0x0F, 0xBE, 0x46, 0x03}, r, page), X86_EMULATION::DONE); // movsx eax, byte [esi+3]
    EXPECT_EQ(r.General[EAX], 0xFFFFFF80u);
    r.General[ECX] = 0x11223344;
    EXPECT_EQ(Emulate({0x66, 0x8B, 0x0E}, r, page), X86_EMULATION::DONE); // mov cx, [esi]
    EXPECT_EQ(r.General[ECX], 0x1122A2B3u);
    EXPECT_EQ(Emulate({0x8A, 0x26}, r, page), X86_EMULATION::DONE); // mov ah, [esi]
    EXPECT_EQ(r.General[EAX] & 0xFF00, 0xB300u);
    r.General[EBX] = 0x5A;
    EXPECT_EQ(Emulate({0x88, 0x5E, 0x01}, r, page), X86_EMULATION::DONE); // mov [esi+1], bl
    EXPECT_EQ(Load32(page, 0x00), 0x80915AB3u);
}

// The flags of logic and arithmetic.
TEST(X86Access, Flags) {
    FAKE_PAGE page;
    Store32(page, 0x00, 0x7FFFFFFF);
    X86_REGISTERS r = Fresh();
    EXPECT_EQ(Emulate({0x83, 0x06, 0x01}, r, page), X86_EMULATION::DONE); // add dword [esi], 1: signed overflow
    EXPECT_EQ(r.EFlags & (OF | SF | CF | ZF), OF | SF);
    EXPECT_EQ(Load32(page, 0x00), 0x80000000u);
    r.EFlags = CF | OF;
    EXPECT_EQ(Emulate({0x81, 0x26, 0x00, 0x00, 0x00, 0x00}, r, page), X86_EMULATION::DONE); // and dword [esi], 0
    EXPECT_EQ(r.EFlags & (OF | CF | ZF | PF), ZF | PF);
}

TEST(X86Access, PrefixesAccepted) {
    FAKE_PAGE page;
    Store32(page, 0x08, 0x99);
    X86_REGISTERS r = Fresh();
    EXPECT_EQ(Emulate({0x3E, 0x8B, 0x46, 0x08}, r, page), X86_EMULATION::DONE); // ds: mov eax, [esi+8]
    EXPECT_EQ(r.General[EAX], 0x99u);
    EXPECT_EQ(Emulate({0xF0, 0x09, 0x46, 0x08}, r, page), X86_EMULATION::DONE); // lock or [esi+8], eax
    EXPECT_EQ(r.Eip, 0x1000u + 4 + 4);
}

TEST(X86Access, Refusals) {
    FAKE_PAGE page;
    X86_REGISTERS r = Fresh();
    EXPECT_EQ(Emulate({0xFF, 0x36}, r, page), X86_EMULATION::UNSUPPORTED);                   // push dword [esi]
    EXPECT_EQ(Emulate({0x64, 0xA1, 0x00, 0x00, 0x00, 0x00}, r, page), X86_EMULATION::UNSUPPORTED); // fs: mov eax, [0]
    EXPECT_EQ(Emulate({0xA5}, r, page), X86_EMULATION::UNSUPPORTED);                         // movsd
    EXPECT_EQ(Emulate({0x13, 0x06}, r, page), X86_EMULATION::UNSUPPORTED);                   // adc eax, [esi]
    EXPECT_EQ(Emulate({0x89, 0xC8}, r, page), X86_EMULATION::UNSUPPORTED);                   // mov eax, ecx (no memory)
    EXPECT_EQ(Emulate({0xC7, 0x4E, 0x04, 1, 0, 0, 0}, r, page), X86_EMULATION::UNSUPPORTED); // C7 /1: not mov
    r.General[ESI] = BASE + 0xFFE;
    EXPECT_EQ(Emulate({0x8B, 0x06}, r, page), X86_EMULATION::OUTSIDE); // a dword across the page's end
    r.General[ESI] = 0x80000000;
    EXPECT_EQ(Emulate({0x8B, 0x06}, r, page), X86_EMULATION::OUTSIDE);
    EXPECT_EQ(r.Eip, 0x1000u); // nothing moved
    EXPECT_TRUE(page.Log.empty());
}
