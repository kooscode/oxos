// Title patch file parser (spec/oxos_internal/25 §3, shared/ini_file/title_patcher_ini.cpp).
#include "kernel_test.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include <ini_file/title_patcher_ini.h>

using namespace xk; // the kernel's subsystems as storage::, titles::, ...

namespace {
struct Rec {
    uint16_t Kind;
    uint32_t Address;
    std::vector<uint8_t> Original, Data;
    uint32_t Check;
};

std::vector<Rec> Parse(const std::string &text, uint32_t title, uint32_t version, INI_PATCH_COUNTS *c = nullptr, uint32_t room = 4096) {
    std::vector<uint8_t> out(room + 1, 0xCC);
    INI_PATCH_COUNTS counts;
    uint32_t used =
        oxos::ini_file::ParseTitlePatches(text.data(), (uint32_t)text.size(), title, version, out.data(), room, &counts);
    EXPECT_LE(used, room);
    EXPECT_EQ(out[room], 0xCC) << "wrote past the output";
    if (c)
        *c = counts;
    std::vector<Rec> recs;
    for (uint32_t at = 0; at < used;) {
        auto r = (const INI_PATCH_RECORD *)(out.data() + at);
        auto o = oxos::ini_file::PatchOriginal(r), d = oxos::ini_file::PatchData(r);
        recs.push_back({r->Kind, r->Address, std::vector<uint8_t>(o, o + r->OriginalLength), std::vector<uint8_t>(d, d + r->Length), r->Check});
        at += oxos::ini_file::PatchRecordSize(r);
    }
    return recs;
}

std::vector<uint8_t> B(std::initializer_list<int> v) {
    std::vector<uint8_t> out;
    for (int x : v)
        out.push_back((uint8_t)x);
    return out;
}

const char *const File = "; OXOS title patches\r\n"
                         "[4D4A000C]   ; every version\r\n"
                         "name = Ultra Bust-A-Move: intro\r\n"
                         "patch = 506D7: E8 D4 64 00 > EB 08\r\n"
                         "\r\n"
                         "[56550039/3]\n"
                         "name=Hulk\n"
                         "patch=0x209A8E:558BEC83>B8000800 00C20400 ; mov eax, 0x800; ret 4\n"
                         "[56550039/0x4]\n"
                         "patch = 20A53E: 55 8B EC 83 > C3\n";
} // namespace

// A title's section without a version matches every version.
TEST(Patches, NoVersion) {
    INI_PATCH_COUNTS c;
    auto r = Parse(File, 0x4D4A000C, 7, &c);
    ASSERT_EQ(r.size(), 2u);
    EXPECT_EQ(r[0].Kind, INI_PATCH_NAME);
    EXPECT_EQ(std::string(r[0].Data.begin(), r[0].Data.end()), "Ultra Bust-A-Move: intro");
    EXPECT_EQ(r[1].Kind, INI_PATCH_BYTES);
    EXPECT_EQ(r[1].Address, 0x506D7u);
    EXPECT_EQ(r[1].Original, B({0xE8, 0xD4, 0x64, 0x00}));
    EXPECT_EQ(r[1].Data, B({0xEB, 0x08}));
    EXPECT_EQ(c.Sections, 1u);
    EXPECT_EQ(c.Patches, 1u);
    EXPECT_EQ(c.Errors, 0u);
}

// Versioned sections only match their version.
TEST(Patches, VersionedSections) {
    auto v3 = Parse(File, 0x56550039, 3);
    ASSERT_EQ(v3.size(), 2u);
    EXPECT_EQ(v3[1].Address, 0x209A8Eu);
    EXPECT_EQ(v3[1].Original, B({0x55, 0x8B, 0xEC, 0x83}));
    EXPECT_EQ(v3[1].Data, B({0xB8, 0, 0x08, 0, 0, 0xC2, 0x04, 0})) << "bytes with and without spaces, comment";
    auto v4 = Parse(File, 0x56550039, 4);
    ASSERT_EQ(v4.size(), 1u);
    EXPECT_EQ(v4[0].Address, 0x20A53Eu);
    EXPECT_EQ(v4[0].Original.size(), 4u) << "an original longer than the new bytes";
    EXPECT_EQ(v4[0].Data, B({0xC3}));
    EXPECT_TRUE(Parse(File, 0x56550039, 5).empty());
    EXPECT_TRUE(Parse(File, 0x12345678, 3).empty());
}

// Sections for any title match every title and version.
TEST(Patches, AnyTitleSections) {
    const std::string text = "[*]\nname = any title\npatch = 11F40: 66 81 79 04 48 1F > 66 81 79 04 00 00\n[12345678]\npatch = 1000: 55 8B EC 83 > C3\n";
    INI_PATCH_COUNTS c;
    auto any = Parse(text, 0x454C0001, 1, &c);
    ASSERT_EQ(any.size(), 2u);
    EXPECT_EQ(any[1].Address, 0x11F40u);
    EXPECT_EQ(any[1].Original, B({0x66, 0x81, 0x79, 0x04, 0x48, 0x1F}));
    EXPECT_EQ(c.Sections, 1u);
    EXPECT_EQ(c.Errors, 0u);
    EXPECT_EQ(Parse(text, 0x12345678, 7).size(), 3u) << "[*] and the title's own section";
    INI_PATCH_COUNTS bad;
    Parse("[*/3]\npatch = 1000: 55 > C3\n[**]\n", 1, 3, &bad);
    EXPECT_EQ(bad.Errors, 2u) << "no version on [*], and nothing else is a wildcard";
}

// Bad lines are counted and skipped.
TEST(Patches, BadLines) {
    INI_PATCH_COUNTS c;
    auto r = Parse("[ABC]\n"
                   "patch = 1000: E > 90\n"     // odd digit count
                   "patch = 1000 90 > 90\n"     // no colon
                   "patch = 1000: 90\n"         // no original bytes
                   "patch = 1000: > 90\n"       // empty original
                   "patch = 1000: 90 >\n"       // empty new bytes
                   "patch = 1000: 90 > 90 > 90\n" // two '>'
                   "patch = 1000: ZZ > 90\n"    // not hex
                   "nonsense\n"                 // no '='
                   "[123456789]\n"              // 9 hex digits
                   "[ABC/x]\n"                  // bad version
                   "other = ignored\n"          // unknown key: not an error
                   "[ABC]\n"
                   "patch = 2000: 8B FF > 90 90\n",
                   0xABC, 0, &c);
    ASSERT_EQ(r.size(), 1u);
    EXPECT_EQ(r[0].Address, 0x2000u);
    EXPECT_EQ(c.Errors, 10u);
    EXPECT_EQ(c.Sections, 2u);
}

// Output that does not fit is an error.
TEST(Patches, OutputTooSmall) {
    INI_PATCH_COUNTS c;
    auto r = Parse("[1]\npatch=10:00>01\npatch=20:00>02\n", 1, 0, &c, 16); // room for one 16-byte record
    ASSERT_EQ(r.size(), 1u);
    EXPECT_EQ(r[0].Address, 0x10u);
    EXPECT_EQ(c.Errors, 1u);
}

TEST(Patches, LongestPatchAndName) {
    std::string bytes(2 * INI_PATCH_MAX_BYTES, 'A');
    std::string name(200, 'n');
    auto r = Parse("[1]\nname = " + name + "\npatch = 10: " + bytes + " > " + bytes + "\npatch = 10: " + bytes + "AA > 90\npatch = 10: 90 > " + bytes + "AA\n",
                       1, 0, nullptr, 1 << 16);
    ASSERT_EQ(r.size(), 2u);
    EXPECT_EQ(r[0].Data.size(), INI_PATCH_MAX_NAME) << "names are cut";
    EXPECT_EQ(r[1].Original.size(), INI_PATCH_MAX_BYTES);
    EXPECT_EQ(r[1].Data.size(), INI_PATCH_MAX_BYTES) << "one byte too many, on either side, is an error";
}

// Spaces and tabs between bytes do not matter.
TEST(Patches, SpacesAndTabs) {
    auto want = B({0xF0, 0xF4, 0xB7, 0xC9});
    for (const char *line : {"patch = 10: F0 F4 B7 C9 > F0F4B7C9", "patch = 10: F0F4B7C9>F0 F4 B7 C9",
                             "patch\t=\t10:\tF0\tF4  \t B7C9   >   F0F4 B7\t\tC9\t; comment", "patch=0x10:f0f4b7c9>f0f4b7c9\r"}) {
        INI_PATCH_COUNTS c;
        auto r = Parse(std::string("[1]\n") + line + "\n", 1, 0, &c);
        ASSERT_EQ(r.size(), 1u) << line;
        EXPECT_EQ(r[0].Address, 0x10u) << line;
        EXPECT_EQ(r[0].Original, want) << line;
        EXPECT_EQ(r[0].Data, want) << line;
        EXPECT_EQ(c.Errors, 0u) << line;
    }
    INI_PATCH_COUNTS c;
    EXPECT_TRUE(Parse("[1]\npatch = 10: F 0 > 90\n", 1, 0, &c).empty()) << "a byte's two digits stay together";
    EXPECT_EQ(c.Errors, 1u);
}

// A match line checks patches that have no original bytes.
TEST(Patches, MatchLine) {
    INI_PATCH_COUNTS c;
    auto r = Parse("[1]\n"
                   "match = 1000: 8B F0 56 E8\n"
                   "patch = 1000: 8B F0 56 E8 00 F0 03 00 > B8 7C D0 07 00 90 90 90\n"
                   "patch = 2000: > 90 90\n"
                   "patch = 3000:>05\n"
                   "[2]\n"
                   "patch = 4000: > 90\n", // no match line in this section
                   1, 0, &c);
    ASSERT_EQ(r.size(), 3u);
    EXPECT_EQ(r[0].Check, 0u) << "a patch with its own original bytes";
    EXPECT_EQ(r[0].Original.size(), 8u);
    EXPECT_EQ(r[1].Address, 0x2000u);
    EXPECT_EQ(r[1].Check, 0x1000u);
    EXPECT_EQ(r[1].Original, B({0x8B, 0xF0, 0x56, 0xE8})) << "the match bytes";
    EXPECT_EQ(r[1].Data, B({0x90, 0x90}));
    EXPECT_EQ(r[2].Check, 0x1000u);
    EXPECT_EQ(r[2].Data, B({0x05}));
    EXPECT_EQ(c.Patches, 3u);
    EXPECT_EQ(c.Errors, 1u) << "a patch without original bytes and without a match line";
    auto other = Parse("[1]\nmatch = 1000: 8B\n[1]\npatch = 2000: > 90\n", 1, 0, &c);
    EXPECT_TRUE(other.empty()) << "a match line holds for its own section only";
    EXPECT_EQ(c.Errors, 1u);
    Parse("[1]\nmatch = 1000:\nmatch = 0: 90\nmatch 1000: 90\n", 1, 0, &c);
    EXPECT_EQ(c.Errors, 3u) << "no bytes, address 0, no '='";
}

// No newline at the end.
TEST(Patches, NoFinalNewline) {
    auto r = Parse("[1]\npatch = 10: CC > 90", 1, 0);
    ASSERT_EQ(r.size(), 1u);
    EXPECT_EQ(r[0].Data, B({0x90}));
}

// The file shipped in kernel/title_patches parses without a single bad line, checks 4 bytes or more, and never has fewer new bytes than original ones (shorter
// NEW is allowed, but not used there, for readability; longer only where the rest of the original is not known).
TEST(Patches, ShippedFileParses) {
    std::string path = XK_KERNEL_DIR "/settings/oxos_title_patches.ini";
    FILE *f = fopen(path.c_str(), "rb");
    ASSERT_NE(f, nullptr) << path;
    std::string text;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;)
        text.append(buf, n);
    fclose(f);
    INI_PATCH_COUNTS c;
    auto r = Parse(text, 0x41560010, 2, &c, 1 << 16); // Wolfenstein: seven one-byte patches (no [*] section since 2026-12-09, spec/oxos_internal/56)
    EXPECT_EQ(c.Errors, 0u);
    EXPECT_EQ(c.Sections, 1u);
    EXPECT_EQ(c.Patches, 7u);
    // [*] applies to every title, so a patch the shipped file puts there checks 6 bytes or more.
    for (auto &p : Parse(text, 0x00000001, 1, nullptr, 1 << 16)) {
        if (p.Kind == INI_PATCH_BYTES)
            EXPECT_GE(p.Original.size(), 6u) << std::hex << p.Address << ": a [*] patch checks 6 bytes or more";
    }
    // Each title with the certificate version its patches were observed in (spec/oxos_internal/44 §7).
    const std::pair<uint32_t, uint32_t> observed[] = {{0x56550013u, 1}, {0x4541038Bu, 3}, {0x4D530031u, 5}, {0x56550041u, 2}, {0x48450001u, 2},
                                                      {0x53430007u, 2}, {0x56550039u, 3}, {0x45410042u, 3},
                                                      {0x434D0050u, 1}};
    for (auto [title, version] : observed) {
        INI_PATCH_COUNTS t;
        for (auto &p : Parse(text, title, version, &t, 1 << 16)) {
            if (p.Kind == INI_PATCH_BYTES) {
                EXPECT_GE(p.Original.size(), 4u) << std::hex << title << " " << p.Address << ": check 4 bytes or more";
                if (!p.Check) { // a patch checked against its section's match line has no bytes of its own
                    EXPECT_GE(p.Data.size(),
                        p.Original.size()) << std::hex << title << " " << p.Address << ": the shipped file spells out every byte on both sides";
                }
            }
        }
        EXPECT_GT(t.Patches, 0u) << std::hex << title;
    }
}

// force_480p = no in the title's section makes one record without data; in another title's, or with another value, none.
TEST(TitlePatcherIni, Keep480i) {
    auto kinds = [](const std::string &text) {
        alignas(4) uint8_t out[256];
        INI_PATCH_COUNTS counts;
        uint32_t used = oxos::ini_file::ParseTitlePatches(text.data(), (uint32_t)text.size(), 0x4D530031, 5, out, sizeof(out), &counts);
        EXPECT_EQ(counts.Errors, 0u);
        std::vector<int> found;
        for (uint32_t at = 0; at < used; at += oxos::ini_file::PatchRecordSize((INI_PATCH_RECORD *)(out + at)))
            found.push_back(((INI_PATCH_RECORD *)(out + at))->Kind);
        return found;
    };
    EXPECT_EQ(kinds("[4D530031]\nforce_480p = no\n"), std::vector<int>{INI_PATCH_KEEP_480I});
    EXPECT_TRUE(kinds("[4D530031]\nforce_480p = yes\n").empty());
    EXPECT_TRUE(kinds("[4D530032]\nforce_480p = no\n").empty());
}
