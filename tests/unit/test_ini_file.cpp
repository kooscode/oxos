// The kernel's ini line reader (shared/ini_file/ini_file.cpp), shared by oxos_title_patches.ini (spec/oxos_internal/25 §3.1), oxos_settings.ini
// (spec/oxos_internal/19, 33 §1, 38) and oxos_extensions.ini (spec/oxos_internal/34).
#include "kernel_test.h"

#include <string>
#include <vector>

#include <ini_file/ini_file.h>

using namespace xk; // the kernel's subsystems as storage::, titles::, ...

namespace {

// Each line the reader returns, as "S:text", "K:key=value", "BS" or "BL".
std::vector<std::string> Lines(const std::string &text) {
    INI_READER reader = {text.data(), text.data() + text.size()};
    INI_LINE line;
    std::vector<std::string> out;
    while (oxos::ini_file::NextLine(&reader, &line)) {
        switch (line.Kind) {
        case INI_LINE_KIND::SECTION:
            out.push_back("S:" + std::string(line.Text, line.TextLength));
            break;
        case INI_LINE_KIND::KEY:
            out.push_back("K:" + std::string(line.Text, line.TextLength) + "=" +
                          std::string(line.Value, line.ValueLength));
            break;
        case INI_LINE_KIND::BAD_SECTION:
            out.push_back("BS");
            break;
        case INI_LINE_KIND::BAD_LINE:
            out.push_back("BL");
            break;
        }
    }
    return out;
}

using V = std::vector<std::string>;

} // namespace

TEST(IniFile, SectionsKeysAndComments) {
    EXPECT_EQ(Lines("; comment\r\n# also\r\n\r\n  [one]  ; note\r\nkey = value  \r\n\tother=x ; kept\r\n"), (V{"S:one", "K:key=value", "K:other=x ; kept"}));
}

// Values may be empty or hold equals signs.
TEST(IniFile, EmptyAndEqualsValues) {
    EXPECT_EQ(Lines("a =\nb = c=d\n"), (V{"K:a=", "K:b=c=d"}));
}

TEST(IniFile, BrokenLines) {
    EXPECT_EQ(Lines("[open\n[x] extra\nno equals\ntwo words = 1\n= 2\n"), (V{"BS", "BS", "BL", "BL", "BL"}));
}

TEST(IniFile, LastLineWithoutNewline) {
    EXPECT_EQ(Lines("[a]\nk = v"), (V{"S:a", "K:k=v"}));
}

// Keys match in any case.
TEST(IniFile, KeysAnyCase) {
    const std::string text = "SoUrCe = x";
    INI_READER reader = {text.data(), text.data() + text.size()};
    INI_LINE line;
    ASSERT_TRUE(oxos::ini_file::NextLine(&reader, &line));
    EXPECT_TRUE(oxos::ini_file::IsKey(line, "source"));
    EXPECT_FALSE(oxos::ini_file::IsKey(line, "sourc"));
    EXPECT_FALSE(oxos::ini_file::IsKey(line, "sources"));
}

namespace {

// ReplaceSection's result as a string ("" when it did not fit).
std::string Replace(const std::string &text, const char *name, const char *body, uint32_t size = 4096) {
    std::string out(size, '\0');
    uint32_t n = oxos::ini_file::ReplaceSection(text.data(), static_cast<uint32_t>(text.size()), name, body, out.data(), size);
    return out.substr(0, n);
}

} // namespace

// Replacing a section keeps the others.
TEST(IniFile, ReplaceSection) {
    const std::string text = "; head\n[flash]\nversion = 0.6.6\n\n[booted]\n; why\nversion = 0.6.6\nfrom = flash\n";
    EXPECT_EQ(Replace(text, "booted", "version = 0.6.7+kfd\nfrom = disk\n"),
              "; head\n[flash]\nversion = 0.6.6\n\n[booted]\nversion = 0.6.7+kfd\nfrom = disk\n");
    EXPECT_EQ(Replace(text, "flash", "version = 0.6.8\n"), "; head\n[flash]\nversion = 0.6.8\n\n[booted]\n; why\nversion = 0.6.6\nfrom = flash\n")
        << "the blank line before the next section is kept";
}

// Replacing a section the file does not have adds it.
TEST(IniFile, ReplaceMissingSection) {
    EXPECT_EQ(Replace("", "flash", "version = 1\n"), "[flash]\nversion = 1\n");
    EXPECT_EQ(Replace("[a]\nk = v", "flash", "version = 1\n"), "[a]\nk = v\n\n[flash]\nversion = 1\n");
}

// Replacing a section keeps CR LF line ends and matches its name in any case.
TEST(IniFile, ReplaceSectionCRLF) {
    EXPECT_EQ(Replace("[Flash] ; old\r\nversion = 1\r\n[b]\r\nx = 2\r\n", "flash", "version = 2\n"), "[flash]\r\nversion = 2\r\n[b]\r\nx = 2\r\n");
}

// Of two sections with one name, only the first is replaced.
TEST(IniFile, ReplaceFirstOfTwo) {
    EXPECT_EQ(Replace("[s]\na = 1\n[s]\na = 2\n", "s", "a = 3\n"), "[s]\na = 3\n[s]\na = 2\n");
}

TEST(IniFile, ReplaceSectionTooSmall) {
    EXPECT_EQ(Replace("[a]\nk = v\n", "a", "k = longer value\n", 8), "");
}
