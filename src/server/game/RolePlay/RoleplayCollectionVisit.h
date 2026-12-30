#ifndef RPS_ROLEPLAY_COLLECTION_VISIT_H
#define RPS_ROLEPLAY_COLLECTION_VISIT_H

#include <cstdint>

namespace RpsCollection::Visit
{
    enum class Kind : std::uint8_t { Unavailable, Test, Public, Lease, Perpetual, Starter };
    enum class Mode : std::uint8_t { Inspect, Decorate };
    enum class Action : std::uint8_t { Inspect, Decorate, Storage, Withdraw, Remove, Transfer, Resume };

    // WORLD supplies fresh permission facts. Session is unique per login, not an account ID.
    // Advance RightsRevision on permission and GM mode changes, even between two requests.
    struct Actor
    {
        std::uint64_t Character = 0;
        std::uint64_t Session = 0;
        std::uint64_t RightsRevision = 0;
        std::uint8_t Security = 0;
        bool GmOn = false;
        bool List = false;
        bool Enter = false;
        bool Configure = false;
        bool Decorate = false;
        bool LoginResume = false;
    };

    struct Scene
    {
        std::uint64_t PropertyId = 0;
        std::uint64_t UnitId = 0;
        std::uint64_t Owner = 0; // Record owner, including the author of a public template
        std::uint32_t Generation = 0;
        std::uint32_t MapId = 0;
        Kind Type = Kind::Unavailable;
        bool operator==(Scene const&) const = default;
    };

    struct Home
    {
        Scene Key;
        std::uint64_t UnitOwner = 0;
        std::uint64_t PaidUntil = 0;
        bool Active = false; // resolved, enabled and neither closing nor in transfer
    };

    constexpr bool Staff(Actor const& actor)
    {
        return actor.Character && actor.Session && actor.RightsRevision && actor.Security >= 2 && actor.GmOn;
    }

    constexpr bool CanList(Actor const& actor)
    {
        return Staff(actor) && actor.List;
    }

    // Directory settings only. Existing route and finance checks remain independent.
    constexpr bool CanConfigure(Actor const& actor)
    {
        return CanList(actor) && actor.Configure;
    }

    constexpr bool Available(Home const& home, std::uint64_t now)
    {
        Scene const& key = home.Key;
        if (!home.Active || !key.PropertyId || !key.Owner || (key.MapId != 2783 && key.MapId != 5001))
            return false;
        // Only a standalone test house may lack a market address. A closed
        // address, a sale preview and a parked contract are all Unavailable.
        if (key.Type == Kind::Test)
            return !key.UnitId && !key.Generation && !home.UnitOwner && !home.PaidUntil;
        if (!key.UnitId || !key.Generation)
            return false;
        if (key.Type == Kind::Public)
            return !home.UnitOwner && !home.PaidUntil;
        if (home.UnitOwner != key.Owner)
            return false;
        if (key.Type == Kind::Lease)
            return home.PaidUntil > now;
        return (key.Type == Kind::Perpetual || key.Type == Kind::Starter) && !home.PaidUntil;
    }

    constexpr bool CanEnter(Actor const& actor, Home const& home, Mode mode, std::uint64_t now)
    {
        return CanList(actor) && actor.Enter && !actor.LoginResume && Available(home, now)
            && (mode == Mode::Inspect || (mode == Mode::Decorate && actor.Decorate));
    }

    // Keep one live grant in WORLD. Callbacks carry the visit ID, never a copy
    // of the grant. Use a fresh ID for every admission. All times are in seconds.
    class Grant
    {
    public:
        constexpr Grant() = default;
        constexpr Grant(Grant&& other) noexcept : Grant(other) { other.Close(); }
        constexpr Grant& operator=(Grant&& other) noexcept
        {
            if (this != &other)
            {
                *this = other;
                other.Close();
            }
            return *this;
        }

        static constexpr Grant Issue(Actor const& actor, Home const& home, Mode mode,
            std::uint64_t visitId, std::uint64_t now, std::uint64_t ttl)
        {
            Grant grant;
            if (visitId && ttl && CanEnter(actor, home, mode, now))
            {
                grant._character = actor.Character;
                grant._session = actor.Session;
                grant._rightsRevision = actor.RightsRevision;
                grant._scene = home.Key;
                grant._mode = mode;
                grant._visitId = visitId;
                grant._issued = now;
                grant._lastPaidUntil = home.PaidUntil;
                // Renewal never extends an existing admission beyond its original lease.
                grant._ttl = home.PaidUntil && home.PaidUntil - now < ttl ? home.PaidUntil - now : ttl;
            }
            return grant;
        }

        constexpr void Close() { _visitId = 0; }

        // Validate the live session on every use. A delayed request from a previous
        // visit cannot revoke the current one. Zero means the player has left.
        constexpr bool Allows(Action action, Actor const& actor, Home const& home,
            std::uint64_t visitId, std::uint64_t now)
        {
            if (!_visitId || (visitId && _visitId != visitId))
                return false;
            if (!visitId || _character != actor.Character || _session != actor.Session
                || _rightsRevision != actor.RightsRevision || _scene != home.Key || now < _issued || now - _issued >= _ttl
                || home.PaidUntil < _lastPaidUntil || !CanEnter(actor, home, _mode, now))
            {
                Close();
                return false;
            }
            _lastPaidUntil = home.PaidUntil;
            // A denied operation grants no owner privileges and does not end a valid visit.
            return action == Action::Inspect || (action == Action::Decorate && _mode == Mode::Decorate);
        }

    private:
        constexpr Grant(Grant const&) = default;
        constexpr Grant& operator=(Grant const&) = default;

        std::uint64_t _character = 0;
        std::uint64_t _session = 0;
        std::uint64_t _rightsRevision = 0;
        Scene _scene;
        Mode _mode = Mode::Inspect;
        std::uint64_t _visitId = 0;
        std::uint64_t _issued = 0;
        std::uint64_t _ttl = 0;
        std::uint64_t _lastPaidUntil = 0;
    };
}

#endif
