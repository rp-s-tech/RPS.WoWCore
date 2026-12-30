#ifndef RPS_ROLEPLAY_COLLECTION_SESSION_H
#define RPS_ROLEPLAY_COLLECTION_SESSION_H

#include <cstdint>

namespace RpsCollection
{
    // WORLD only. Rebuild Context from server state before issuing or spending a
    // ticket. Close on editor exit, logout or any change to the editing context.
    class Session
    {
    public:
        enum class Scope : std::uint8_t { World, Home };
        enum class Mode : std::uint8_t { Denied, Personal, Service };

        struct Context
        {
            std::uint64_t Login = 0;
            std::uint64_t Character = 0;
            std::uint64_t Address = 0; // Visit::Scene::PropertyId
            std::uint64_t Phase = 0;
            std::uint32_t BnetAccountId = 0;
            std::uint32_t Map = 0;
            std::uint32_t Layers = 0;
            std::uint8_t Security = 0;
            bool WorldSettings = false; // RBAC 3067
            bool GameMaster = false;    // Player::IsGameMaster()
            bool Library = false;       // dedicated service library permission
            Scope Location = Scope::World;
            std::uint64_t ScopeGeneration = 0; // in a home, Visit::Scene::Generation
            // WORLD must advance this on every GM switch and permission change,
            // including transitions between two requests (e.g. on/off/on).
            std::uint64_t RightsRevision = 0;
            std::uint64_t UnitId = 0; // Visit::Scene::UnitId, zero for world and test homes

            bool operator==(Context const&) const = default;
        };

        class Ticket
        {
        public:
            constexpr Ticket() = default;
            constexpr explicit operator bool() const { return _id != 0; }
            constexpr Mode Source() const { return _source; }

        private:
            friend class Session;
            constexpr Ticket(std::uint64_t id, Mode source) : _id(id), _source(source) { }
            std::uint64_t _id = 0;
            Mode _source = Mode::Denied;
        };

        Session() = default;
        Session(Session const&) = delete;
        Session& operator=(Session const&) = delete;

        static constexpr Mode Resolve(Context const& ctx)
        {
            if (!ctx.Login || !ctx.Character || !ctx.BnetAccountId || !ctx.WorldSettings || !ctx.RightsRevision)
                return Mode::Denied;
            bool const interior = ctx.Map == 2783 || ctx.Map == 5001;
            bool const world = ctx.Location == Scope::World && !interior && !ctx.Address && !ctx.UnitId && ctx.Layers;
            // WORLD resolves a live Visit first. Only test homes lack both a
            // market unit and its generation. Visit::Scene::Generation is uint32.
            bool const home = ctx.Location == Scope::Home && interior && ctx.Address && !ctx.Phase && ctx.Layers == 1
                && (ctx.UnitId ? ctx.ScopeGeneration && ctx.ScopeGeneration <= UINT32_MAX : !ctx.ScopeGeneration);
            if (!world && !home)
                return Mode::Denied;
            if (!ctx.GameMaster)
                return Mode::Personal;
            return ctx.Security >= 2 && ctx.Library ? Mode::Service : Mode::Denied;
        }

        Mode Open(Context const& ctx)
        {
            Close();
            Mode const mode = Resolve(ctx);
            if (mode != Mode::Denied)
                _context = ctx;
            return mode;
        }

        void Close()
        {
            _context = {};
            _pending = 0;
        }

        // A new selection supersedes the old one. IDs span all editor objects,
        // including a replacement editor on the same character and login.
        [[nodiscard]] Ticket Issue(Context const& current)
        {
            if (!Matches(current))
                return {};
            if (_lastId == UINT64_MAX)
            {
                Close();
                return {};
            }
            _pending = ++_lastId;
            return Ticket(_pending, Resolve(current));
        }

        [[nodiscard]] bool Valid(Ticket const& ticket, Context const& current)
        {
            // A late reply can carry the previous editor's context. Only an
            // outstanding ticket may cause Matches to invalidate this editor.
            return _pending && _pending == ticket._id && Matches(current);
        }

        [[nodiscard]] bool Consume(Ticket const& ticket, Context const& current)
        {
            if (!Valid(ticket, current))
                return false;
            _pending = 0;
            return true;
        }

    private:
        bool Matches(Context const& current)
        {
            if (_context.Login && _context == current)
                return true;
            Close();
            return false;
        }

        inline static std::uint64_t _lastId = 0;
        Context _context;
        std::uint64_t _pending = 0;
    };
}

#endif
