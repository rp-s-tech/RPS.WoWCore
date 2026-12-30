#ifndef RPS_ROLEPLAY_PROPERTY_MARKET_H
#define RPS_ROLEPLAY_PROPERTY_MARKET_H

#include "Define.h"
#include "ObjectGuid.h"
#include <functional>
#include <map>
#include <string>
#include <vector>

class Player;

namespace RpsProperty::Market
{
    // Park and Resume are transaction codes. Both require an Enter route and
    // must never be persisted as route flags.
    enum RouteFlag : uint32 { Enter = 1, Preview = 2, Buy = 4, Renew = 8, Sell = 16, Park = 32, Resume = 64 };
    enum State : uint8 { Closed = 0, Public = 1, Listed = 2, Owned = 3, Parked = 4 };
    struct Endpoint
    {
        uint8 Kind = 0; // 1 gameobject, 2 creature
        uint64 Spawn = 0;
        uint32 Entry = 0, Map = 0;
        bool operator==(Endpoint const&) const = default;
    };
    struct Route
    {
        Endpoint Source;
        uint32 Flags = 0, Sort = 0;
    };
    struct Unit
    {
        uint64 Id = 0, TemplateId = 0, PropertyId = 0, Owner = 0;
        uint32 MapId = 0, Generation = 1, Revision = 0;
        uint8 Status = Closed;
        uint8 Contract = 0; // 0 periodic, 1 perpetual, 2 starter
        std::string Name;
        uint32 Price = 0, Rent = 0, Refund = 0, Days = 14, MaxDays = 28, GraceDays = 7;
        uint64 PaidUntil = 0;
        uint32 Access = 0; // everyone, group, guild
        std::map<uint64, uint64> Keys; // character -> expiry, zero is permanent
        std::vector<Route> Routes;
    };
    using Fields = std::map<std::string, std::string>;
    struct Request
    {
        std::string Op, Id;
        uint64 Session = 0, UnitId = 0;
        Fields Args;
    };
    struct Response
    {
        Fields Data;
        std::vector<Fields> Rows;
    };
    TC_GAME_API bool Enabled();
    TC_GAME_API bool TradeEnabled();
    TC_GAME_API bool HandoverEnabled();
    TC_GAME_API bool InteriorsEnabled();
    TC_GAME_API bool ExpiryEnabled();
    TC_GAME_API bool GrantsEnabled();
    bool ServiceAvailable(Unit const& unit);
    bool AtService(Player const& player, uint64 session, Endpoint const& source);
    bool ExtendService(Player const& player, uint64 session, Endpoint const& source);
    bool HasService(Player const& player, Unit const& unit, Endpoint const& source, RouteFlag required);
    void Initialize();
    void Update();
    TC_GAME_API bool IsEntrance(uint8 kind, uint64 spawnId);
    TC_GAME_API void QueueOpen(ObjectGuid player, ObjectGuid source);
    TC_GAME_API void OnDeleted(uint8 kind, uint64 spawnId);
    bool Resolve(Player const& player, ObjectGuid source, Endpoint& out);
    bool CanBind(Endpoint const& ep);
    bool ResolveForBinding(Player const& player, uint8 kind, uint64 spawnId, Endpoint& out);
    bool Locate(Player const& player, Endpoint const& ep, float& x, float& y, float& z);
    void RefreshNpc(uint64 spawnId);
    void Gossip(Player&, ObjectGuid source, uint64 session, std::vector<std::pair<std::string, std::string>> const& options);
    void Select(Player&, uint64 session, std::string const& action);
    TC_GAME_API void Handle(Player&, Request const&);
    void NativePrice(Player&, Request const&);
    TC_GAME_API void Send(Player&, Request const&, Response const&);
    TC_GAME_API void Reply(Player&, Request const&, Response result = {}, std::string const& error = {});
    TC_GAME_API void Refresh();
    TC_GAME_API bool CanEdit(Player const&, uint64 propertyId);
    TC_GAME_API bool IsTemplate(uint64 propertyId);
    bool CanEnter(Player const&, Unit const&, bool allowStaff = true);
    std::string AccessReason(Player const&, Unit const&);
    void AccessRequest(Player&, Request const&, Unit const&);
    TC_GAME_API void Admin(Player&, Request const&);
    void Trade(Player&, Request const&, Unit const*, Endpoint const*);
    void UpdateTrade();
    bool InitializeTrade();
}

#endif
