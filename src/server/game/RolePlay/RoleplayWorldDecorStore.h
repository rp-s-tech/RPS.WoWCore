#ifndef RPS_WORLD_DECOR_STORE_H
#define RPS_WORLD_DECOR_STORE_H

#include "Define.h"
#include "DatabaseEnvFwd.h"
#include "RoleplayWorldDecorDyes.h"
#include <functional>
#include <vector>

class Player;
namespace RpsWorldDecor::Graph { struct Link; }

namespace RpsWorldDecor::Store
{
    struct Record
    {
        uint64 Id = 0;
        uint64 Owner = 0; // character GUID counter, not account id
        uint32 Map = 0;
        uint64 Phase = 0;
        uint32 Layers = 1;
        uint32 Entry = 0;
        float X = 0, Y = 0, Z = 0;
        float RotX = 0, RotY = 0, RotZ = 0, RotW = 1;
        float Scale = 1;
        uint64 Revision = 0;
        // Quota only. Resolved on load, supplied by the session on placement.
        // Author and editing rights always remain character-based.
        uint32 GameAccountId = 0;
        uint32 BnetAccountId = 0;
        // Persistent placement id. Zero means no supporting world decor.
        uint64 ParentId = 0;
        RpsWorldDecor::Dyes::Slots Dyes{};
        bool Service = false;
        bool Unmanaged = false; // Prior scene row with no collection copy.
        // A linked spawn owns the live pose. The scene keeps the pre-export
        // snapshot for CAS, ownership, dye channels and quota until import.
        uint32 GameObjectEntry = 0;
        uint32 GameObjectPairVersion = 0;
        uint64 SpawnGuid = 0;
    };

    // World thread only. Lookup references are invalidated by a subsequent Update().
    TC_GAME_API bool Load();
    TC_GAME_API void Update();
    TC_GAME_API bool Ready();
    TC_GAME_API bool Writable();
    TC_GAME_API bool GroupingEnabled();
    // Confirmed local pose. Same WORLD-only lifetime as Lookup().
    Graph::Link const* Attachment(uint64 id);
    TC_GAME_API std::vector<uint64> Children(uint64 id);
    TC_GAME_API bool AutoDetachEnabled();
    TC_GAME_API bool DissolveRootEnabled();
    // Eligibility for a linked removal only. Queue revalidates the full plan before writing.
    inline bool CanDetach(Record const& row)
    {
        return !row.GameObjectEntry && !row.SpawnGuid && !row.Unmanaged && AutoDetachEnabled()
            && (row.ParentId || (DissolveRootEnabled() && !Children(row.Id).empty()));
    }
    TC_GAME_API bool CheckMove(Record const& next, std::function<bool(Record const&)> const& allowed);
    TC_GAME_API bool CheckRemove(uint64 id, std::function<bool(Record const&)> const& allowed);
    TC_GAME_API uint32 Limit();
    // Count confirmed placements across all phases/layers of the real map.
    // HasCapacity also reserves incoming, unconfirmed writes on that map.
    TC_GAME_API uint32 Count(uint32 bnetId, uint32 gameAccountId, uint32 mapId);
    TC_GAME_API bool HasCapacity(uint32 bnetId, uint32 gameAccountId, uint32 mapId, bool service = false);
    uint32 ServiceCount(uint32 bnetId, uint32 mapId);
    TC_GAME_API Record const* Lookup(uint64 id);
    TC_GAME_API bool Pending(uint64 id);
    bool CanSelectMovingChild(uint64 owner, uint64 id, uint64 editorEpoch);
    bool DyesEnabled();
    Dyes::Slots ReturnedDyes(uint64 owner, uint64 id);
    TC_GAME_API std::vector<uint64> Nearby(uint32 map, float x, float y, float radius);

    // false = refused before enqueue, no callback. A queued write completes on the
    // world thread. Remove reports the old record. On failure the cache wins.
    using Callback = std::function<void(bool, Record const&)>;
    // The catalog's unlimited blank preview is not an owned, dyed instance.
    struct StoredItem
    {
        uint64 Id;
        uint32 Entry;
        Dyes::Slots Colors;
        bool CanTrade = false;
    };
    TC_GAME_API std::vector<StoredItem> Stored(uint64 owner);
    TC_GAME_API std::vector<StoredItem> AccountStock(Player const& player);
    TC_GAME_API bool CanUsePlacement(Player const& player, Record const& row);
    // Staff blueprint colors are pinned at preview time. Personal offers
    // always use the selected copy's own colors from the account ledger.
    uint64 Offer(Player const& player, uint32 entry, uint64 itemKey, Dyes::Slots staffColors = {});
    bool MatchesOffer(uint64 owner, uint64 id, uint64 itemKey);
    TC_GAME_API bool IsStored(uint64 owner, uint64 id, uint32 entry);
    using Payment = std::function<void(CharacterDatabaseTransaction const&)>;
    // The spawn coordinator owns the GUID lock and supplies the other half
    // of the same transaction. Only verified commits may update the grid.
    bool ExchangeSpawn(Record data, Payment append, Callback done);
    // One complete tree in parent-first order. The callback receives the root
    // after all scene and collection records have been published on WORLD.
    TC_GAME_API bool ExchangeSpawnGroup(std::vector<Record> rows, Payment append, Callback done);
    // Complete decor tree, parent first. Create requires a separate Offer per
    // row and its exact colors. A rejected enqueue leaves offers to the caller.
    // Remove accepts only current placements, all in the same inventory mode.
    // append adds the request receipt to the same guarded transaction.
    TC_GAME_API bool CreateGroup(std::vector<Record> rows, Payment append, Callback done);
    TC_GAME_API bool RemoveGroup(std::vector<Record> rows, Payment append, Callback done);
    using DyePayment = std::function<void(CharacterDatabaseTransaction const&, uint64)>;
    bool Dye(uint64 owner, uint64 id, uint64 revision, Dyes::Slots const& colors, DyePayment charge, Callback done);
    // Reserve a preview ID. A successful enqueue consumes it. Use Release on
    // cancellation or logout. Create also accepts Id=0 for an automatic ID.
    TC_GAME_API uint64 Reserve(uint64 owner);
    TC_GAME_API void Release(uint64 owner, uint64 id);
    // Only a confirmed removal or a verified restore rollback issues this reservation.
    bool HasReturn(uint64 owner, uint64 id, uint32 entry);
    TC_GAME_API bool Create(Record data, Callback cb);
    TC_GAME_API bool Move(uint64 owner, Record data, Callback cb, uint64 editorEpoch = 0);
    TC_GAME_API bool Remove(uint64 owner, uint64 id, uint64 revision, Callback cb);
    TC_GAME_API bool Convert(uint64 owner, uint64 id, uint64 revision, bool toGo, Callback cb);
    // The calling command must authorize the GM before requesting reassignment.
    TC_GAME_API bool Transfer(uint64 currentOwner, uint64 newOwner, uint64 id, uint64 revision, Callback cb);
}

#endif
