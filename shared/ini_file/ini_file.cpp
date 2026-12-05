// The kernel's ini files: the line reader and the section writer (shared/ini_file/ini_file.h).
#include <ini_file/ini_file.h>
#include <c_library.h>

namespace oxos::ini_file {

namespace {

bool IsBlank(char c) {
    return c == ' ' || c == '\t' || c == '\r';
}

bool IsComment(char c) {
    return c == ';' || c == '#';
}

// The text between From and To without the blanks around it.
void Trim(const char *&From, const char *&To) {
    while (From < To && IsBlank(*From))
        From++;
    while (To > From && IsBlank(To[-1]))
        To--;
}

// [name] with only blanks or a comment after the ']'.
void ReadSection(const char *From, const char *To, INI_LINE *Line) {
    auto close = static_cast<const char *>(memchr(From + 1, ']', static_cast<size_t>(To - From - 1)));
    if (!close)
        close = To;
    Line->Text = From + 1;
    Line->TextLength = static_cast<uint32_t>(close - Line->Text);
    Line->Kind = INI_LINE_KIND::BAD_SECTION;
    if (close == To)
        return;
    const char *rest = close + 1;
    Trim(rest, To);
    if (rest == To || IsComment(*rest))
        Line->Kind = INI_LINE_KIND::SECTION;
}

// key = value: the key is one word.
void ReadKey(const char *From, const char *To, INI_LINE *Line) {
    const char *key = From;
    while (From < To && *From != '=' && !IsBlank(*From))
        From++;
    Line->Text = key;
    Line->TextLength = static_cast<uint32_t>(From - key);
    while (From < To && IsBlank(*From))
        From++;
    if (From == To || *From != '=' || !Line->TextLength) {
        Line->Kind = INI_LINE_KIND::BAD_LINE;
        return;
    }
    const char *value = From + 1;
    Trim(value, To);
    Line->Kind = INI_LINE_KIND::KEY;
    Line->Value = value;
    Line->ValueLength = static_cast<uint32_t>(To - value);
}

} // namespace

bool NextLine(INI_READER *Reader, INI_LINE *Line) {
    while (Reader->Next < Reader->End) {
        const char *from = Reader->Next;
        auto to = static_cast<const char *>(memchr(from, '\n', static_cast<size_t>(Reader->End - from)));
        if (!to)
            to = Reader->End;
        Reader->Next = to + 1;
        Trim(from, to);
        if (from == to || IsComment(*from))
            continue;
        if (*from == '[')
            ReadSection(from, to, Line);
        else
            ReadKey(from, to, Line);
        return true;
    }
    return false;
}

bool IsKey(const INI_LINE &Line, const char *Word) {
    return Line.TextLength == strlen(Word) && strncasecmp(Line.Text, Word, Line.TextLength) == 0;
}

namespace {

// Out as it is filled; Full once something did not fit.
struct INI_WRITER {
    char *Out;
    uint32_t Size;
    uint32_t Used;
    bool Full;
};

void Put(INI_WRITER &Writer, const char *From, uint32_t Length) {
    if (Writer.Full || Length > Writer.Size - Writer.Used) {
        Writer.Full = true;
        return;
    }
    memcpy(Writer.Out + Writer.Used, From, Length);
    Writer.Used += Length;
}

// Lines of Text (each ending in '\n') with the line ending NewLine.
void PutLines(INI_WRITER &Writer, const char *Text, const char *NewLine) {
    while (*Text) {
        auto end = static_cast<const char *>(memchr(Text, '\n', strlen(Text)));
        uint32_t length = end ? static_cast<uint32_t>(end - Text) : static_cast<uint32_t>(strlen(Text));
        Put(Writer, Text, length);
        Put(Writer, NewLine, static_cast<uint32_t>(strlen(NewLine)));
        Text += end ? length + 1 : length;
    }
}

// True when the line From..To is the header of the section Name ("[name]" in any case, blanks around it allowed).
bool IsHeaderOf(const char *From, const char *To, const char *Name) {
    Trim(From, To);
    if (From == To || *From != '[')
        return false;
    auto close = static_cast<const char *>(memchr(From, ']', static_cast<size_t>(To - From)));
    if (!close)
        return false;
    const char *name = From + 1;
    const char *nameEnd = close;
    Trim(name, nameEnd);
    return static_cast<size_t>(nameEnd - name) == strlen(Name) && strncasecmp(name, Name, static_cast<size_t>(nameEnd - name)) == 0;
}

// True when the line From..To is a section header (it starts with '[').
bool IsHeader(const char *From, const char *To) {
    Trim(From, To);
    return From != To && *From == '[';
}

} // namespace

uint32_t ReplaceSection(const char *Text, uint32_t Length, const char *Name, const char *Body, char *Out, uint32_t OutSize) {
    auto firstEnd = static_cast<const char *>(memchr(Text, '\n', Length));
    const char *newLine = firstEnd && firstEnd > Text && firstEnd[-1] == '\r' ? "\r\n" : "\n";
    INI_WRITER writer = {Out, OutSize, 0, false};
    bool replaced = false, skipping = false;
    const char *blankRun = nullptr; // while skipping: the blank lines just before this line, kept before the next section's header
    const char *end = Text + Length;
    for (const char *from = Text; from < end;) {
        auto lineEnd = static_cast<const char *>(memchr(from, '\n', static_cast<size_t>(end - from)));
        const char *next = lineEnd ? lineEnd + 1 : end;
        if (skipping && IsHeader(from, lineEnd ? lineEnd : end)) {
            skipping = false;
            if (blankRun)
                Put(writer, blankRun, static_cast<uint32_t>(from - blankRun));
        }
        if (skipping) {
            const char *textFrom = from;
            const char *textTo = lineEnd ? lineEnd : end;
            Trim(textFrom, textTo);
            blankRun = textFrom == textTo ? (blankRun ? blankRun : from) : nullptr;
        }
        if (!replaced && IsHeaderOf(from, lineEnd ? lineEnd : end, Name)) {
            Put(writer, "[", 1);
            Put(writer, Name, static_cast<uint32_t>(strlen(Name)));
            Put(writer, "]", 1);
            Put(writer, newLine, static_cast<uint32_t>(strlen(newLine)));
            PutLines(writer, Body, newLine);
            replaced = skipping = true;
        } else if (!skipping) {
            Put(writer, from, static_cast<uint32_t>(next - from));
            if (!lineEnd) // the last line had no line ending: it gets one before anything is added after it
                Put(writer, newLine, static_cast<uint32_t>(strlen(newLine)));
        }
        from = next;
    }
    if (!replaced) {
        if (writer.Used)
            Put(writer, newLine, static_cast<uint32_t>(strlen(newLine))); // a blank line between the sections
        Put(writer, "[", 1);
        Put(writer, Name, static_cast<uint32_t>(strlen(Name)));
        Put(writer, "]", 1);
        Put(writer, newLine, static_cast<uint32_t>(strlen(newLine)));
        PutLines(writer, Body, newLine);
    }
    return writer.Full ? 0 : writer.Used;
}

} // namespace oxos::ini_file
