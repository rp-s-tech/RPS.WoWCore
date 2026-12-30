#ifndef RPS_ROLEPLAY_COLLECTION_TRADE_REQUEST_H
#define RPS_ROLEPLAY_COLLECTION_TRADE_REQUEST_H

#include "RoleplayCollectionTradeStore.h"
#include <charconv>
#include <limits>
#include <optional>
#include <string_view>

namespace RpsCollection::Trade
{
    enum class Verb { List, ItemPage, Shop, Give, Buy, Sell, Accept, Cancel };

    struct Request
    {
        Verb Action = Verb::List;
        uint64 Key = 0, Revision = 0, Peer = 0;
        uint32 Page = 1, Price = 0, Vendor = 0, Decor = 0, Version = 0, Check = 0;
    };

    // Nothing provided by the sender can substitute a name, entry or current
    // target for a specific copy or recipient. Tokens and IDs never use floats.
    inline std::optional<Request> Parse(std::string_view raw)
    {
        auto word = [&raw]()
        {
            auto token = raw.substr(0, raw.find(' '));
            raw.remove_prefix(token.size());
            while (!raw.empty() && raw.front() == ' ')
                raw.remove_prefix(1);
            return token;
        };
        auto number = [&word](auto& value, bool zero = false)
        {
            auto s = word();
            if (s.empty() || (s.front() == '0' && (!zero || s.size() != 1)))
                return false;
            auto [ptr, error] = std::from_chars(s.data(), s.data() + s.size(), value);
            return error == std::errc{} && ptr == s.data() + s.size();
        };

        Request r;
        auto const verb = word();
        if (verb == "list" || verb == "shop")
        {
            r.Action = verb == "list" ? Verb::List : Verb::Shop;
            if (!raw.empty() && !number(r.Page))
                return {};
            if (!raw.empty() && (r.Action != Verb::List || r.Page != 1 || !number(r.Check)))
                return {};
        }
        else if (verb == "item" || verb == "accept" || verb == "cancel")
        {
            r.Action = verb == "item" ? Verb::ItemPage : verb == "accept" ? Verb::Accept : Verb::Cancel;
            if (!number(r.Key))
                return {};
        }
        else if (verb == "give" || verb == "sell")
        {
            r.Action = verb == "give" ? Verb::Give : Verb::Sell;
            if (!number(r.Key) || !number(r.Revision) || r.Revision == std::numeric_limits<uint64>::max())
                return {};
            if (r.Action == Verb::Give ? !number(r.Peer) || !number(r.Price, true) : !number(r.Vendor))
                return {};
        }
        else if (verb == "buy")
        {
            r.Action = Verb::Buy;
            if (!number(r.Decor) || !number(r.Version) || !number(r.Vendor))
                return {};
        }
        else
            return {};
        if (!raw.empty())
            return {};
        return r;
    }

    inline bool CanOffer(Item const& item, uint32 account, uint64 revision)
    {
        // BeginTrade needs a personal key and a valid post-commit revision.
        return item.Key && item.Key < (Id(1) << 63) && account && item.Account == account && item.Source == Origin::Personal &&
            item.Kind == Form::Decor && item.Status == State::Stored && item.Decor && !item.Placed &&
            item.Revision == revision && revision && revision < std::numeric_limits<uint64>::max() - 2;
    }

    inline uint64 Commission(uint32 price) { return (uint64(price) + 19) / 20; }
}

#endif
