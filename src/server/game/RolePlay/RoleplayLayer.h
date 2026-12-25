#pragma once

#include "Define.h"

#include <charconv>
#include <optional>
#include <string>
#include <string_view>

namespace RoleplayLayer
{
// Persisted in rp_phase_layer. Character guids and spawn ids are separate namespaces.
enum class Kind : uint8 { Player = 0, Creature = 1, GameObject = 2 };
enum class Result { Queued, Busy, Unchanged, Unavailable };

struct Context
{
    uint64 PhaseId = 0;
    uint32 LayerMask = 1;

    constexpr bool Shares(Context other) const
    {
        return PhaseId == other.PhaseId && (LayerMask & other.LayerMask) != 0;
    }
};

// Commands take one-based layer numbers, never a decimal bit field.
inline std::optional<uint32> Parse(std::string_view layers)
{
    uint32 mask = 0;
    for (;;)
    {
        auto const end = layers.find('+');
        std::string_view part = layers.substr(0, end);
        if (part.empty())
            return {};
        uint32 number = 0;
        auto const [ptr, error] = std::from_chars(part.data(), part.data() + part.size(), number);
        if (error != std::errc{} || ptr != part.data() + part.size() || !number || number > 32)
            return {};
        mask |= uint32(1) << (number - 1);
        if (end == std::string_view::npos)
            return mask;
        layers.remove_prefix(end + 1);
    }
}

inline std::string Format(uint32 mask)
{
    std::string result;
    for (uint32 i = 0; i < 32; ++i)
        if (mask & (uint32(1) << i))
        {
            if (!result.empty())
                result += '+';
            result += std::to_string(i + 1);
        }
    return result;
}

inline std::optional<uint32> Change(uint32 current, std::string_view action, std::string_view layers)
{
    if (action == "reset" && layers.empty())
        return 1;
    auto bits = Parse(layers);
    if (!bits)
        return {};
    if (action == "set")
        return *bits;
    if (action == "add")
        return current | *bits;
    if (action == "remove" && (current & ~*bits))
        return current & ~*bits;
    return {};
}
}
