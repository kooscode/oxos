// The kernel's ini files in C:\OXOS: the line reader that oxos_title_patches.ini (spec/oxos_internal/25 §3.1), oxos_settings.ini (spec/oxos_internal/19,
// 33 §1, 38) and oxos_extensions.ini (spec/oxos_internal/34) share. It makes no kernel calls, so the host unit tests run it unchanged
// (tests/unit/test_ini_file.cpp, test_title_patcher_ini.cpp, test_launch_redirect_ini.cpp).
//
//   ; a comment (also # ...)
//   [section]   ; a comment may follow a section header
//   key = value
#pragma once
#include <stddef.h>
#include <stdint.h>

// What a line holds: a section header, a key and its value, or something that cannot be read: a broken section header (it still ends the section before it) or
// any other line.
enum class INI_LINE_KIND { SECTION, KEY, BAD_SECTION, BAD_LINE };

struct INI_LINE {
    INI_LINE_KIND Kind;
    const char *Text;   // SECTION: what is between the brackets; KEY: the key
    uint32_t TextLength;
    const char *Value;  // KEY: everything after '=' (a comment there included), without the blanks around it
    uint32_t ValueLength;
};

// The text still to read.
struct INI_READER {
    const char *Next;
    const char *End;
};

namespace oxos::ini_file {

// The next line that is not blank or a comment, in *Line; false at the end of the text. Lines end in LF or CR LF. A section header must close its bracket, with
// only blanks or a comment after it; a key is one word followed by '='. Lines that cannot be read come back as BAD_SECTION or BAD_LINE, for the caller to
// count.
bool NextLine(INI_READER *Reader, INI_LINE *Line);

// True when the KEY line's key is Word (lower case), in any case.
bool IsKey(const INI_LINE &Line, const char *Word);

// The one writer (spec/oxos_internal/54 §5: C:\OXOS\cache\oxos_boot_info.ini): Text with the section Name's lines, from its header to the next section header,
// replaced by "[Name]" and Body, in Out; a section the text does not have is added at its end after a blank line. Body is lines ending in '\n', written with
// the text's line ending (CR LF when its first line ends so, else LF). Everything outside the section is kept as it is. The length written, or 0 when Out is
// too small. The apps edit ini files with XODK's ini module instead.
uint32_t ReplaceSection(const char *Text, uint32_t Length, const char *Name, const char *Body, char *Out, uint32_t OutSize);

} // namespace oxos::ini_file
