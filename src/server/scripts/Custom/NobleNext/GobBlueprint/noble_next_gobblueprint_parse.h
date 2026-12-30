#pragma once

#include "Define.h"
#include <charconv>
#include <optional>
#include <string>
#include <string_view>

namespace RoleplayCore::NobleNext::DecorBlueprint
{
    enum class Verb { Save, List, Tree, Check, Copy, Store, Spawn, Erase, Confirm };
    enum class Source { Decor, Go, Plan };

    struct Request
    {
        Verb Action;
        Source Kind;
        uint64 Id;
        std::string Name;
    };

    // Arguments after "gdecor bp". Keep all IDs, including confirmations,
    // decimal and exact. Only save consumes a free-form final argument.
    inline std::optional<Request> Parse(std::string_view args)
    {
        for (size_t i = 0; i < args.size(); ++i)
        {
            unsigned char const c = args[i];
            if (c < 0x20 || c == 0x7f || c == '|'
                || (c == 0xc2 && i + 1 < args.size() && static_cast<unsigned char>(args[i + 1]) < 0xa0))
                return std::nullopt;
        }

        while (!args.empty() && args.front() == ' ')
            args.remove_prefix(1);
        while (!args.empty() && args.back() == ' ')
            args.remove_suffix(1);
        auto take = [&args]()
        {
            std::string_view const word = args.substr(0, args.find(' '));
            args.remove_prefix(word.size());
            while (!args.empty() && args.front() == ' ')
                args.remove_prefix(1);
            return word;
        };

        Request req{};
        std::string_view const action = take();
        if (action == "list")
        {
            req.Action = Verb::List;
            req.Kind = Source::Plan;
            if (args.empty())
                return Request{ Verb::List, Source::Plan, 1, {} };
        }
        else if (action == "spawn" || action == "erase")
        {
            req.Action = action == "spawn" ? Verb::Spawn : Verb::Erase;
            req.Kind = Source::Plan;
        }
        else if (action == "store" || action == "confirm")
        {
            req.Action = action == "store" ? Verb::Store : Verb::Confirm;
            req.Kind = Source::Decor;
        }
        else
        {
            if (action == "save")
                req.Action = Verb::Save;
            else if (action == "copy")
                req.Action = Verb::Copy;
            else if (action == "tree")
                req.Action = Verb::Tree;
            else if (action == "check")
                req.Action = Verb::Check;
            else
                return std::nullopt;

            std::string_view const source = take();
            if (source == "decor")
                req.Kind = Source::Decor;
            else if (source == "go")
                req.Kind = Source::Go;
            else if (source == "plan" && (req.Action == Verb::Tree || req.Action == Verb::Check))
                req.Kind = Source::Plan;
            else
                return std::nullopt;
        }

        std::string_view number = take();
        if (req.Kind == Source::Plan && req.Action != Verb::List)
        {
            if (!number.starts_with('D'))
                return std::nullopt;
            number.remove_prefix(1);
        }
        if (number.empty() || number.front() == '0')
            return std::nullopt;
        char const* end = number.data() + number.size();
        auto const [ptr, ec] = std::from_chars(number.data(), end, req.Id);
        if (ec != std::errc{} || ptr != end || (req.Action == Verb::List && req.Id > 10000))
            return std::nullopt;
        if (req.Action == Verb::Save)
        {
            if (args.empty())
                return std::nullopt;
            req.Name = args;
        }
        else if (!args.empty())
            return std::nullopt;
        return req;
    }
}
