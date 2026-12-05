/*
 * Text of a gameobject note: what is accepted from a player and how it is prepared for
 * showing. Pure functions: no Player, no database.
 */

#pragma once

#include "Define.h"

#include <string>
#include <string_view>

namespace GameObjectNoteText
{
    // Characters (code points), not bytes.
    constexpr std::size_t MaxLength = 1000;
    constexpr std::size_t MaxTitleLength = 64;

    enum class Verdict : uint8
    {
        Ok,
        Empty,      // nothing is left after cleaning; never for a title
        TooLong,
        Invalid     // not UTF-8
    };

    // Checks a text a player typed and brings it to the form that is stored:
    // - a tab becomes a space; other control characters except the line feed and characters that
    //   switch the text direction are removed;
    // - spaces at the end of a line are cut, a run of empty lines shrinks to one, the text is trimmed;
    // - what is left must be 1..MaxLength characters.
    // `normalized` is written only for Verdict::Ok.
    TC_GAME_API Verdict Normalize(std::string_view raw, std::string& normalized);

    // Same for the title of a note, which is one line and may be empty:
    // - a tab or a line feed becomes a space, other characters are removed as in the text;
    // - the title is trimmed and must be 0..MaxTitleLength characters.
    // `normalized` is written only for Verdict::Ok.
    TC_GAME_API Verdict NormalizeTitle(std::string_view raw, std::string& normalized);

    // The client reads `|` as the start of an escape sequence (colour, link) and shows `||` as one bar.
    // Notes are stored as typed and escaped wherever a client shows them: a window, the chat, a command reply.
    TC_GAME_API std::string EscapeForDisplay(std::string_view text);

    // One line for a command reply: the first maxLength characters with line feeds as spaces, and an
    // ellipsis when the text is longer. `text` is a stored note; the result is not escaped.
    TC_GAME_API std::string Preview(std::string_view text, std::size_t maxLength);
}
