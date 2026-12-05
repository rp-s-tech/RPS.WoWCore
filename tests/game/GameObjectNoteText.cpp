/*
 * Text rules of a gameobject note: what is accepted, how it is cleaned and how it is shown.
 */

#include "GameObjectNoteText.h"

#include "catch2/catch_test_macros.hpp"

using GameObjectNoteText::Verdict;

namespace
{
// "я" repeated: two bytes per character, so a byte limit would cut the text in half.
std::string Cyrillic(std::size_t characters)
{
    std::string text;
    for (std::size_t i = 0; i < characters; ++i)
        text += "\xD1\x8F";
    return text;
}

// The stored form of a text that must be accepted.
std::string Normalized(std::string_view raw)
{
    std::string text;
    REQUIRE(GameObjectNoteText::Normalize(raw, text) == Verdict::Ok);
    return text;
}

Verdict VerdictOf(std::string_view raw)
{
    std::string text;
    return GameObjectNoteText::Normalize(raw, text);
}
}

TEST_CASE("Note length is counted in characters, not bytes", "[GameObjectSettings][note]")
{
    REQUIRE(Normalized(Cyrillic(1000)) == Cyrillic(1000));
    REQUIRE(VerdictOf(Cyrillic(1001)) == Verdict::TooLong);
    // Four-byte characters count as one each too.
    REQUIRE(Normalized("\xF0\x9F\x99\x82") == "\xF0\x9F\x99\x82");
}

TEST_CASE("Note length is checked after cleaning", "[GameObjectSettings][note]")
{
    // 1000 characters wrapped in spaces and empty lines still fit.
    REQUIRE(Normalized("  \n\n" + Cyrillic(1000) + "  \n\n ") == Cyrillic(1000));
}

TEST_CASE("Empty note is refused", "[GameObjectSettings][note]")
{
    REQUIRE(VerdictOf("") == Verdict::Empty);
    REQUIRE(VerdictOf("   ") == Verdict::Empty);
    REQUIRE(VerdictOf(" \n \n\t\r\n") == Verdict::Empty);
    // No-break space and zero width space: the text would look empty.
    REQUIRE(VerdictOf("\xC2\xA0\xE2\x80\x8B") == Verdict::Empty);
    // Word joiner, braille blank and Hangul filler: invisible as well.
    REQUIRE(VerdictOf("\xE2\x81\xA0\xE2\xA0\x80\xE3\x85\xA4") == Verdict::Empty);
    // Nothing but characters that are removed.
    REQUIRE(VerdictOf("\x01\x02\xE2\x80\xAE") == Verdict::Empty);
}

TEST_CASE("Note that is not UTF-8 is refused", "[GameObjectSettings][note]")
{
    REQUIRE(VerdictOf("abc\xFF") == Verdict::Invalid);
    // A two-byte character cut in half.
    REQUIRE(VerdictOf("abc\xD1") == Verdict::Invalid);
    // An overlong encoding of '/'.
    REQUIRE(VerdictOf("\xC0\xAF") == Verdict::Invalid);
    // A surrogate half.
    REQUIRE(VerdictOf("\xED\xA0\x80") == Verdict::Invalid);

    // A refused text leaves the output alone.
    std::string text = "untouched";
    REQUIRE(GameObjectNoteText::Normalize("abc\xFF", text) == Verdict::Invalid);
    REQUIRE(text == "untouched");
}

TEST_CASE("Control characters are removed from a note, line feeds stay", "[GameObjectSettings][note]")
{
    REQUIRE(Normalized(std::string_view("a\0b", 3)) == "ab");
    REQUIRE(Normalized("a\x07" "b\x7F") == "ab");
    // A tab separates words, so it becomes a space instead of gluing them together.
    REQUIRE(Normalized("a\tb") == "a b");
    REQUIRE(Normalized("one\ntwo") == "one\ntwo");
    // Windows line ends come out as plain line feeds.
    REQUIRE(Normalized("one\r\ntwo\r\n") == "one\ntwo");
    // C1 controls (U+0085).
    REQUIRE(Normalized("a\xC2\x85" "b") == "ab");
}

TEST_CASE("Characters that switch the text direction are removed from a note", "[GameObjectSettings][note]")
{
    // U+202E right-to-left override and its neighbours U+202A..U+202D.
    REQUIRE(Normalized("a\xE2\x80\xAE" "b") == "ab");
    REQUIRE(Normalized("a\xE2\x80\xAA\xE2\x80\xAB\xE2\x80\xAC\xE2\x80\xAD" "b") == "ab");
    // Isolates U+2066..U+2069, marks U+200E, U+200F and U+061C.
    REQUIRE(Normalized("a\xE2\x81\xA6\xE2\x81\xA9" "b") == "ab");
    REQUIRE(Normalized("a\xE2\x80\x8E\xE2\x80\x8F\xD8\x9C" "b") == "ab");
    // Their neighbours in the table are ordinary characters: U+2029 and U+2030 stay.
    REQUIRE(Normalized("a\xE2\x80\xA9\xE2\x80\xB0" "b") == "a\xE2\x80\xA9\xE2\x80\xB0" "b");
}

TEST_CASE("Runs of empty lines in a note shrink to one", "[GameObjectSettings][note]")
{
    REQUIRE(Normalized("a\n\n\n\n\n\nb") == "a\n\nb");
    // Lines of spaces are empty lines too.
    REQUIRE(Normalized("a\n \n\t\n  \nb") == "a\n\nb");
    // One empty line and plain line breaks are kept as they are.
    REQUIRE(Normalized("a\n\nb\nc") == "a\n\nb\nc");
}

TEST_CASE("Note is trimmed, the indent inside it stays", "[GameObjectSettings][note]")
{
    REQUIRE(Normalized("\n\n  first  \n  second  \n\n") == "first\n  second");
}

TEST_CASE("Bars of a note are doubled for display", "[GameObjectSettings][note]")
{
    REQUIRE(GameObjectNoteText::EscapeForDisplay("|cffff0000red|r") == "||cffff0000red||r");
    REQUIRE(GameObjectNoteText::EscapeForDisplay("a || b") == "a |||| b");
    REQUIRE(GameObjectNoteText::EscapeForDisplay(Cyrillic(3)) == Cyrillic(3));
    REQUIRE(GameObjectNoteText::EscapeForDisplay("") == "");
}

TEST_CASE("Bars are stored as typed", "[GameObjectSettings][note]")
{
    // SQL-looking text and client escape codes are just text.
    REQUIRE(Normalized("'); DROP TABLE x; --") == "'); DROP TABLE x; --");
    REQUIRE(Normalized("|cffff0000x|r") == "|cffff0000x|r");
}

TEST_CASE("Note preview is one line of limited length", "[GameObjectSettings][note]")
{
    REQUIRE(GameObjectNoteText::Preview("short", 80) == "short");
    REQUIRE(GameObjectNoteText::Preview("one\ntwo\n\nthree", 80) == "one two  three");
    REQUIRE(GameObjectNoteText::Preview(Cyrillic(80), 80) == Cyrillic(80));
    REQUIRE(GameObjectNoteText::Preview(Cyrillic(81), 80) == Cyrillic(80) + "...");
    REQUIRE(GameObjectNoteText::Preview("", 80) == "");
}

namespace
{
// The stored form of a title that must be accepted.
std::string NormalizedTitle(std::string_view raw)
{
    std::string title = "not written";
    REQUIRE(GameObjectNoteText::NormalizeTitle(raw, title) == Verdict::Ok);
    return title;
}

Verdict TitleVerdictOf(std::string_view raw)
{
    std::string title;
    return GameObjectNoteText::NormalizeTitle(raw, title);
}
}

TEST_CASE("Note title is one trimmed line", "[GameObjectSettings][note]")
{
    REQUIRE(NormalizedTitle("  Letter  ") == "Letter");
    // Line breaks and tabs separate words like spaces do.
    REQUIRE(NormalizedTitle("one\ntwo\tthree\r\n") == "one two three");
    // Other control characters and direction marks are removed, as in the text.
    REQUIRE(NormalizedTitle("a\x07" "b\xE2\x80\xAE" "c") == "abc");
    REQUIRE(NormalizedTitle("|cffff0000x|r") == "|cffff0000x|r");
}

TEST_CASE("Note title may be empty", "[GameObjectSettings][note]")
{
    REQUIRE(NormalizedTitle("") == "");
    REQUIRE(NormalizedTitle(" \t\n\xC2\xA0\x01") == "");
}

TEST_CASE("Note title length is counted in characters after cleaning", "[GameObjectSettings][note]")
{
    REQUIRE(NormalizedTitle(Cyrillic(64)) == Cyrillic(64));
    REQUIRE(NormalizedTitle("  " + Cyrillic(64) + "\n") == Cyrillic(64));
    REQUIRE(TitleVerdictOf(Cyrillic(65)) == Verdict::TooLong);
}

TEST_CASE("Note title that is not UTF-8 is refused", "[GameObjectSettings][note]")
{
    REQUIRE(TitleVerdictOf("abc\xFF") == Verdict::Invalid);

    std::string title = "untouched";
    REQUIRE(GameObjectNoteText::NormalizeTitle("abc\xD1", title) == Verdict::Invalid);
    REQUIRE(title == "untouched");
}
