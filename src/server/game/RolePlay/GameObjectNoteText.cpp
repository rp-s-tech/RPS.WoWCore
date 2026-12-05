#include "GameObjectNoteText.h"

#include <utf8.h>

#include <algorithm>
#include <iterator>
#include <vector>

namespace
{
    // Characters a note never keeps: they are invisible and can only break or disguise the text.
    bool IsRemoved(char32_t character)
    {
        if (character == U'\n')
            return false;

        // C0 controls (tab and carriage return among them), DEL and C1 controls.
        if (character < 0x20 || (character >= 0x7F && character <= 0x9F))
            return true;

        // Direction marks, embeddings and overrides (U+202E turns the rest of the line around), isolates.
        return character == 0x061C || character == 0x200E || character == 0x200F
            || (character >= 0x202A && character <= 0x202E)
            || (character >= 0x2066 && character <= 0x2069);
    }

    // Spaces of every kind: a line made of them looks empty.
    bool IsBlank(char32_t character)
    {
        return character == U' ' || character == 0x00A0 || (character >= 0x2000 && character <= 0x200B)
            || character == 0x202F || character == 0x205F || character == 0x2060 || character == 0x2800
            || character == 0x3000 || character == 0x3164 || character == 0xFEFF;
    }

    std::u32string_view TrimRight(std::u32string_view line)
    {
        while (!line.empty() && IsBlank(line.back()))
            line.remove_suffix(1);
        return line;
    }

    std::u32string_view TrimLeft(std::u32string_view line)
    {
        while (!line.empty() && IsBlank(line.front()))
            line.remove_prefix(1);
        return line;
    }
}

namespace GameObjectNoteText
{
    Verdict Normalize(std::string_view raw, std::string& normalized)
    {
        if (!utf8::is_valid(raw.begin(), raw.end()))
            return Verdict::Invalid;

        std::u32string characters;
        utf8::utf8to32(raw.begin(), raw.end(), std::back_inserter(characters));
        // A tab separates words: it becomes a space instead of going away with the other controls.
        std::ranges::replace(characters, U'\t', U' ');
        std::erase_if(characters, IsRemoved);

        // Lines without their trailing spaces; a line of spaces becomes an empty one.
        std::vector<std::u32string_view> lines;
        for (std::u32string_view rest = characters;;)
        {
            std::size_t const lineEnd = rest.find(U'\n');
            lines.push_back(TrimRight(rest.substr(0, lineEnd)));
            if (lineEnd == std::u32string_view::npos)
                break;

            rest.remove_prefix(lineEnd + 1);
        }

        std::u32string text;
        bool emptyLinePending = false;
        for (std::u32string_view line : lines)
        {
            if (line.empty())
            {
                // Empty lines before the text are dropped, a run inside it counts as one.
                emptyLinePending = !text.empty();
                continue;
            }

            if (text.empty())
                line = TrimLeft(line);
            else
                text += emptyLinePending ? U"\n\n" : U"\n";

            text += line;
            emptyLinePending = false;
        }

        if (text.empty())
            return Verdict::Empty;

        if (text.size() > MaxLength)
            return Verdict::TooLong;

        normalized.clear();
        utf8::utf32to8(text.begin(), text.end(), std::back_inserter(normalized));
        return Verdict::Ok;
    }

    Verdict NormalizeTitle(std::string_view raw, std::string& normalized)
    {
        if (!utf8::is_valid(raw.begin(), raw.end()))
            return Verdict::Invalid;

        std::u32string characters;
        utf8::utf8to32(raw.begin(), raw.end(), std::back_inserter(characters));
        std::ranges::replace_if(characters, [](char32_t character) { return character == U'\t' || character == U'\n'; }, U' ');
        std::erase_if(characters, IsRemoved);

        std::u32string_view const title = TrimLeft(TrimRight(characters));
        if (title.size() > MaxTitleLength)
            return Verdict::TooLong;

        normalized.clear();
        utf8::utf32to8(title.begin(), title.end(), std::back_inserter(normalized));
        return Verdict::Ok;
    }

    std::string EscapeForDisplay(std::string_view text)
    {
        std::string escaped;
        escaped.reserve(text.size());
        for (char character : text)
        {
            escaped += character;
            if (character == '|')
                escaped += '|';
        }
        return escaped;
    }

    std::string Preview(std::string_view text, std::size_t maxLength)
    {
        std::string preview;
        std::size_t length = 0;
        for (auto itr = text.begin(); itr != text.end(); ++length)
        {
            if (length == maxLength)
            {
                preview += "...";
                break;
            }

            // A note in memory is valid UTF-8: typed or loaded, it went through Normalize.
            char32_t const character = utf8::unchecked::next(itr);
            utf8::unchecked::append(character == U'\n' ? U' ' : character, std::back_inserter(preview));
        }
        return preview;
    }
}
