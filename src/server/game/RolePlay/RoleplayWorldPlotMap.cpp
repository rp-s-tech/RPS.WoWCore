#include "RoleplayWorldPlotMap.h"
#include "Config.h"
#include "DB2Stores.h"
#include "HousingDefines.h"
#include "HousingMgr.h"
#include "Log.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayDecorAliasKeys.h"
#include "RoleplayRoomHotfix.h"
#include "RoleplayWorldModels.h"
#include "RoleplayWorldPlot.h"
#include <algorithm>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

namespace RpsWorldDecor::Plot
{
    namespace
    {
        // Housing/3 has a six-bit profile. Keep the IDs stable even when
        // maps are added, skipped or removed. Never reuse a client Map ID
        // for a different WDT (retired aliases 6051, 6033 and 6008).
        struct WorldProfile
        {
            uint32 Map;
            uint32 Profile;
            uint32 Alias = 6000 + Profile;
        };
        constexpr WorldProfile Worlds[] =
        {
            {0, 63}, {1, 62}, {530, 61}, {571, 60}, {870, 59}, {1116, 58}, {1220, 57}, {1642, 56},
            {1643, 55}, {2222, 54}, {2444, 53}, {2552, 52}, {2666, 50}, {369, 49}, {609, 48},
            {646, 47}, {648, 46}, {654, 45}, {730, 44}, {732, 43}, {860, 42}, {861, 41}, {974, 40},
            {1064, 39}, {1265, 38}, {1464, 37}, {1468, 36}, {1481, 35}, {1514, 34}, {1669, 32},
            {1718, 31}, {1779, 30}, {1815, 29}, {1918, 28}, {2131, 27}, {2147, 26}, {2175, 25}, {2195, 24},
            {2241, 23}, {2297, 22}, {2374, 21}, {2454, 20}, {2456, 19}, {2482, 18}, {2512, 17}, {2548, 16},
            {2570, 15}, {2601, 14}, {2637, 13}, {2694, 12}, {2738, 11}, {2771, 10}, {2801, 9},
            {2127, 51, 6151}, {2706, 33, 6133}, {3047, 8, 6108}, {3075, 6}, {2794, 5}, {2916, 3}
        };
        static_assert([]
        {
            for (auto const& world : Worlds)
            {
                if (!world.Profile || world.Profile > 63 || world.Profile == 1 || world.Profile == 2
                    || world.Profile == 4 || world.Profile == 7)
                    return false;
                for (auto const& other : Worlds)
                    if (&world != &other && (world.Map == other.Map || world.Profile == other.Profile || world.Alias == other.Alias))
                        return false;
            }
            return true;
        }());

        // Keep the original load information for WriteRecord (including
        // localization), but never register these rows in world DB2 storage.
        template<class T>
        class ClientTable final : public DB2Storage<T>
        {
        public:
            explicit ClientTable(DB2Storage<T> const& source)
                : DB2Storage<T>(source.GetFileName().c_str(), source.GetLoadInfo())
            {
                this->_tableHash = source.GetTableHash();
                this->_layoutHash = source.GetLayoutHash();
                this->_fieldCount = source.GetFieldCount();
            }
        };

        struct Tables
        {
            ClientTable<MapEntry> Maps{ sMapStore };
            ClientTable<NeighborhoodMapEntry> Neighborhoods{ sNeighborhoodMapStore };
            ClientTable<HouseDecorEntry> Decor{ sHouseDecorStore };
            ClientTable<DecorDyeSlotEntry> DyeSlots{ sDecorDyeSlotStore };
            std::vector<uint32> Catalog;
            std::map<int32, std::vector<uint32>> Models;
            std::map<uint32, uint32> ClientIds;
            std::map<uint32, uint32> OriginalIds;
            std::set<uint32> HomeAliases;
            std::map<uint32, WorldProfile> Profiles;
        };

        // HouseDecor.db2 flags, not the editor's placement restriction mask.
        constexpr int32 Exterior = 0x01, Interior = 0x02, Proxy = 0x20, Deprecated = 0x40, Hidden = 0x80;
        constexpr uint32 DecorAliasBase = DecorAliasKeys::Offset;
        constexpr int32 DecorOrderOffset = 8192;
        DecorAliasKeys Preloaded;

        // HouseDecor has two additional unique keys. Zero excludes the copy
        // from the item lookup. Keep order keys stable across catalog filters.
        constexpr std::optional<HouseDecorEntry> ExteriorCopy(HouseDecorEntry visual)
        {
            if (!visual.ID || visual.ID >= DecorAliasBase || visual.OrderIndex <= 0
                || visual.OrderIndex > std::numeric_limits<int32>::max() - DecorOrderOffset)
                return std::nullopt;

            visual.ID += DecorAliasBase;
            visual.OrderIndex += DecorOrderOffset;
            visual.Flags = Exterior | HOUSE_DECOR_FLAG_LICENSED; // hidden unless owned
            visual.GameObjectID = 0;
            visual.ItemID = 0;
            visual.FirstAcquisitionBonus = 0;
            visual.StartingQuantity = 0;
            return visual;
        }

        static_assert([]
        {
            HouseDecorEntry original{};
            original.ID = 519;
            original.OrderIndex = 49;
            original.ItemID = 245430;
            auto copy = ExteriorCopy(original);
            return copy && copy->ID == 33287 && copy->OrderIndex == 8241 && !copy->ItemID;
        }());

        void BuildCatalog(Tables& tables, std::set<std::pair<uint32, uint32>>& reserved)
        {
            auto keys = std::move(Preloaded);
            // Read only final, live slots as sources. Preloaded rows reserve
            // keys even if an override, locale or removal hid them at startup.
            std::map<uint32, std::vector<DecorDyeSlotEntry>> slots;
            for (DecorDyeSlotEntry const* slot : sDecorDyeSlotStore)
            {
                keys.Reserve(*slot);
                if (slot->HouseDecorID > 0)
                    slots[uint32(slot->HouseDecorID)].push_back(*slot);
            }
            for (HouseDecorEntry const* native : sHouseDecorStore)
                keys.Reserve(*native);
            for (uint32 id : keys.DecorIds)
                reserved.emplace(sHouseDecorStore.GetTableHash(), id);

            std::vector<DecorDyeSlotEntry> planned;
            bool const homes = RpsCollection::HousingCatalogEnabled();

            for (HouseDecorEntry const* entry : sHouseDecorStore)
            {
                if (!entry->ID || !(entry->Flags & (Exterior | Interior)) || (entry->Flags & Deprecated)
                    || entry->Type < HOUSING_DECOR_TYPE_FLOOR || entry->Type > HOUSING_DECOR_TYPE_FLOORING
                    || (entry->ModelType != HOUSING_DECOR_MODEL_TYPE_M2 && entry->ModelType != HOUSING_DECOR_MODEL_TYPE_WMO)
                    || entry->ModelFileDataID <= 0)
                    continue;

                HouseDecorData const* data = sHousingMgr.GetHouseDecorData(entry->ID);
                if (!data || data->Name.empty() || data->Name.find("DNT") != std::string::npos
                    || data->Name.find("DO NOT USE") != std::string::npos || data->Name.find("DEPRECATED") != std::string::npos
                    || data->Name.find("UNUSED") != std::string::npos || data->Name.find("AUTOGEN") != std::string::npos
                    || data->Name == "Test Decor")
                    continue;

                // A private copy is visual only, including doors. Never enable
                // a GO script, award a real item or change retail placeability.
                if (!(entry->Flags & Exterior) || (entry->Flags & (Hidden | Proxy)))
                {
                    auto visual = ExteriorCopy(*entry);
                    if (!visual || sHouseDecorStore.HasRecord(visual->ID)
                        || reserved.contains({ sHouseDecorStore.GetTableHash(), visual->ID })
                        || !keys.Orders.insert(int32(visual->OrderIndex)).second)
                    {
                        TC_LOG_WARN("housing", "RPS world decor: skipping copy of {} (source OrderIndex {}), invalid or occupied client ID or OrderIndex",
                            entry->ID, entry->OrderIndex);
                        continue;
                    }
                    // A collection offer may expose a hidden indoor visual.
                    // Never expand eligibility for exterior-only, functional
                    // or proxy decor. Native house stock keeps its own IDs.
                    if (homes && (entry->Flags & (Interior | Hidden | Proxy)) == (Interior | Hidden)
                        && !entry->GameObjectID && !IsStarterDoorDecor(entry->ID))
                    {
                        visual->Flags |= Interior;
                        tables.HomeAliases.insert(uint32(visual->ID));
                    }
                    if (auto group = slots.find(entry->ID); group != slots.end()
                        && !keys.PlanSlots(entry->ID, visual->ID, group->second, planned))
                        TC_LOG_WARN("housing", "RPS world decor: omitting unsafe dye slots for {} (alias {})", entry->ID, visual->ID);
                    RpsProperty::RoomHotfix::PublishRoomRecord(tables.Decor, *visual);
                    tables.ClientIds.emplace(entry->ID, visual->ID);
                    tables.OriginalIds.emplace(visual->ID, entry->ID);
                }
                tables.Catalog.push_back(entry->ID);
                tables.Models[entry->ModelFileDataID].push_back(entry->ID);
            }
            TC_LOG_INFO("housing", "RPS world decor: {} models, {} exterior copies", tables.Catalog.size(), tables.ClientIds.size());
            Models::Initialize(reserved, keys.Orders);
            // Advertise children only after all parent keys are final. Even
            // read-only scenes need the slots to display previously paid dyes.
            for (auto const& slot : planned)
                RpsProperty::RoomHotfix::PublishRoomRecord(tables.DyeSlots, slot);
            TC_LOG_INFO("housing", "RPS decor: {} client dye slots, {} indoor aliases", planned.size(), tables.HomeAliases.size());
        }

        // Initialized on WORLD before sessions are accepted. Immutable thereafter.
        std::unique_ptr<Tables const> Aliases;
    }

    void ReserveDecorKeys(DB2StorageBase const& store)
    {
        if (!store.GetTableHash() || !sConfigMgr->GetBoolDefault("Roleplay.WorldDecor.Enable", false, true))
            return;
        if (&store == &sHouseDecorStore)
            for (HouseDecorEntry const* row : sHouseDecorStore)
                Preloaded.Reserve(*row);
        if (&store == &sDecorDyeSlotStore)
            for (DecorDyeSlotEntry const* row : sDecorDyeSlotStore)
                Preloaded.Reserve(*row);
    }

    bool InitializeMaps()
    {
        if (Aliases)
            return true;
        if (!sMapStore.GetTableHash() || !sNeighborhoodMapStore.GetTableHash() || !sNeighborhoodPlotStore.GetTableHash()
            || !sHouseDecorStore.GetTableHash() || !sDecorDyeSlotStore.GetTableHash())
        {
            TC_LOG_ERROR("housing", "RPS world plot: Map, NeighborhoodMap, NeighborhoodPlot, HouseDecor and DecorDyeSlot must be loaded");
            return false;
        }

        // Reserve even hotfix deletions and locale-specific rows that are
        // absent from the current locale's live snapshot.
        std::set<std::pair<uint32, uint32>> reserved;
        for (auto const& [pushId, push] : sDB2Manager.GetHotfixData())
            for (auto const& row : push.Records)
                if (row.TableHash == sDecorDyeSlotStore.GetTableHash())
                {
                    Preloaded.SlotIds.insert(uint32(row.RecordID));
                    if (row.HotfixStatus != DB2Manager::HotfixRecord::Status::Valid || !row.AvailableLocalesMask)
                        Preloaded.BlockedSlots.insert(uint32(row.RecordID));
                }
                else if (row.TableHash == sMapStore.GetTableHash() || row.TableHash == sNeighborhoodMapStore.GetTableHash()
                    || row.TableHash == sHouseDecorStore.GetTableHash())
                    reserved.emplace(row.TableHash, uint32(row.RecordID));

        auto occupied = [&reserved](DB2StorageBase const& store, uint32 id)
        {
            return store.HasRecord(id) || reserved.contains({ store.GetTableHash(), id });
        };

        // A fixed NeighborhoodPlot makes the exterior editor measure distance
        // from GameObjects[PlotGameObjectID].Pos (the world origin for ID 0).
        // With no fixed record the client measures from its camera and uses
        // the private room's transform and box for the actual plot boundary.
        std::set<uint32> fixedProfiles;
        for (NeighborhoodPlotEntry const* plot : sNeighborhoodPlotStore)
            if (plot->PlotIndex == MovingIndex)
                fixedProfiles.insert(plot->NeighborhoodMapID);

        auto tables = std::make_unique<Tables>();
        for (WorldProfile const& world : Worlds)
        {
            MapEntry const* original = sMapStore.LookupEntry(world.Map);
            if (!original || !original->IsWorldMap() || original->IsGarrison() || original->WdtFileDataID <= 0
                || !original->Directory || !*original->Directory)
                continue;

            uint32 const profile = world.Profile;
            uint32 const alias = world.Alias;
            if (occupied(sMapStore, alias) || occupied(sNeighborhoodMapStore, profile)
                || fixedProfiles.contains(profile) || !tables->Profiles.emplace(original->ID, world).second)
            {
                TC_LOG_ERROR("housing", "RPS world plot: skipping map {} due to a conflicting alias {} or profile {}",
                    original->ID, alias, profile);
                continue;
            }

            MapEntry view = *original;
            view.ID = alias;
            view.InstanceType = MAP_HOUSE_NEIGHBORHOOD;
            // Same client flag as both retail neighborhoods and the 5001
            // interior. Keep the terrain and rendering flags of this world.
            view.Flags[2] |= 0x200;

            NeighborhoodMapEntry district{};
            district.ID = profile;
            district.MapID = int32(alias);

            using RpsProperty::RoomHotfix::PublishRoomRecord;
            PublishRoomRecord(tables->Maps, view);
            PublishRoomRecord(tables->Neighborhoods, district);
        }

        if (tables->Profiles.empty())
        {
            TC_LOG_ERROR("housing", "RPS world plot: no client map aliases could be published");
            return false;
        }
        BuildCatalog(*tables, reserved);
        TC_LOG_INFO("housing", "RPS world plot: published {} client world map profiles", tables->Profiles.size());
        Aliases = std::move(tables);
        return true;
    }

    uint32 Profile(uint32 real)
    {
        if (Aliases)
            if (auto it = Aliases->Profiles.find(real); it != Aliases->Profiles.end())
                return it->second.Profile;
        return 0;
    }

    uint32 ClientMap(uint32 real)
    {
        if (Aliases)
            if (auto it = Aliases->Profiles.find(real); it != Aliases->Profiles.end())
                return it->second.Alias;
        return 0;
    }

    bool IsClientMap(uint32 alias)
    {
        return Aliases && Aliases->Maps.HasRecord(alias);
    }

    bool IsWorldProfile(uint32 profile)
    {
        return Aliases && Aliases->Neighborhoods.HasRecord(profile);
    }

    std::span<uint32 const> Catalog()
    {
        return Aliases ? std::span<uint32 const>(Aliases->Catalog) : std::span<uint32 const>();
    }

    std::span<uint32 const> ModelsForFile(int32 fileDataId)
    {
        if (Aliases)
            if (auto it = Aliases->Models.find(fileDataId); it != Aliases->Models.end())
                return it->second;
        return {};
    }

    bool InCatalog(uint32 entry)
    {
        auto const* model = sHouseDecorStore.LookupEntry(entry);
        if (!model)
            return false;
        auto ids = ModelsForFile(model->ModelFileDataID);
        return std::find(ids.begin(), ids.end(), entry) != ids.end();
    }

    uint32 ClientDecor(uint32 entry)
    {
        if (Models::IsReserved(entry))
            return Models::ClientId(entry);
        if (Aliases)
            if (auto it = Aliases->ClientIds.find(entry); it != Aliases->ClientIds.end())
                return it->second;
        return entry;
    }

    uint32 OriginalDecor(uint32 clientEntry)
    {
        if (uint32 model = Models::OriginalId(clientEntry))
            return model;
        if (Aliases)
            if (auto it = Aliases->OriginalIds.find(clientEntry); it != Aliases->OriginalIds.end())
                return it->second;
        return clientEntry;
    }

    bool IsHomeAlias(uint32 clientEntry)
    {
        return Aliases && Aliases->HomeAliases.contains(clientEntry);
    }

    uint32 HomeDecor(uint32 entry)
    {
        if (Aliases)
            if (auto it = Aliases->ClientIds.find(entry); it != Aliases->ClientIds.end() && IsHomeAlias(it->second))
                return it->second;
        return entry;
    }

    DB2StorageBase const* ClientStorage(uint32 tableHash, uint32 recordId)
    {
        if (!Aliases)
            return nullptr;
        DB2StorageBase const* const stores[] = { &Aliases->Maps, &Aliases->Neighborhoods, &Aliases->Decor, &Aliases->DyeSlots };
        for (DB2StorageBase const* store : stores)
            if (store->GetTableHash() == tableHash && store->HasRecord(recordId))
                return store;
        return Models::Storage(tableHash, recordId);
    }
}
