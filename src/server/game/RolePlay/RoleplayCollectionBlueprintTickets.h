#ifndef RPS_COLLECTION_BLUEPRINT_TICKETS_H
#define RPS_COLLECTION_BLUEPRINT_TICKETS_H

#include "Define.h"
#include <list>
#include <optional>
#include <unordered_map>
#include <utility>

namespace RpsCollection::Blueprint
{
    // WORLD only. The caller supplies a fresh token and monotonic milliseconds.
    // A replacement discards the old payload immediately, even before its TTL.
    template<class T>
    class Tickets
    {
        struct Pending
        {
            uint64 Actor;
            uint64 Token;
            uint64 Issued;
            T Data;

            bool Expired(uint64 now) const { return now < Issued || now - Issued >= 60'000; }
        };

        using Queue = std::list<Pending>;
        Queue _pending;
        std::unordered_map<uint64, typename Queue::iterator> _byActor;

    public:
        Tickets() = default;
        Tickets(Tickets const&) = delete;
        Tickets& operator=(Tickets const&) = delete;

        void Put(uint64 actor, uint64 token, uint64 now, T data)
        {
            Expire(now);
            Drop(actor);
            if (!actor || !token)
                return;

            auto ticket = _pending.emplace(_pending.end(), actor, token, now, std::move(data));
            _byActor.emplace(actor, ticket);
        }

        std::optional<T> Take(uint64 actor, uint64 token, uint64 now)
        {
            auto const found = _byActor.find(actor);
            if (found == _byActor.end())
                return std::nullopt;

            auto const ticket = found->second;
            if (ticket->Expired(now))
            {
                Drop(actor);
                return std::nullopt;
            }
            if (ticket->Token != token)
                return std::nullopt;

            _byActor.erase(found);
            std::optional<T> data(std::in_place, std::move(ticket->Data));
            _pending.erase(ticket);
            return data;
        }

        void Drop(uint64 actor)
        {
            auto const found = _byActor.find(actor);
            if (found != _byActor.end())
            {
                _pending.erase(found->second);
                _byActor.erase(found);
            }
        }

        void Expire(uint64 now)
        {
            // Equal TTLs keep expiry in insertion order. No full scan per tick.
            while (!_pending.empty() && _pending.front().Expired(now))
            {
                _byActor.erase(_pending.front().Actor);
                _pending.pop_front();
            }
        }
    };
}

#endif
