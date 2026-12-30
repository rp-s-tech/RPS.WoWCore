#include "RoleplayCollectionPairs.h"
#include "DatabaseEnv.h"
#include "DB2Stores.h"
#include "GameObjectData.h"
#include "GameObjectSettingsPolicy.h"
#include "HousingDefines.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionModelPolicy.h"
#ifdef ELUNA
#include "LuaEngine.h"
#include "BindingMap.h"
#include "World.h"
#endif
#include <algorithm>
#include <map>
#include <utility>

namespace RpsCollection::World
{
    namespace
    {
        using Key = std::pair<uint32, uint32>; // version, entry

        struct Catalog
        {
            std::map<Key, Pair> ByDecor;
            std::map<Key, uint32> ByGo;

            bool Add(Pair const& row)
            {
                if (!ByDecor.emplace(Key{row.Version, row.Decor}, row).second
                    || !ByGo.emplace(Key{row.Version, row.Go}, row.Decor).second)
                    return false;
                if (!row.Enabled)
                    return true;

                // Zero is the unversioned index. Poison ambiguous keys even if
                // the conflicting row later fails a model or script check.
                auto [decor, uniqueDecor] = ByDecor.emplace(Key{0, row.Decor}, row);
                if (!uniqueDecor)
                    decor->second = {};
                auto [go, uniqueGo] = ByGo.emplace(Key{0, row.Go}, row.Decor);
                if (!uniqueGo)
                    go->second = 0;
                return true;
            }
        };

        Catalog Pairs;

#ifdef ELUNA
        template<class Event>
        bool HasHooks(Eluna& engine, Hooks::RegisterTypes type, Event count, uint32 entry)
        {
            auto* bindings = engine.GetBinding<EntryKey<Event>>(type);
            if (!bindings)
                return true;
            for (uint32 event = 1; event < uint32(count); ++event)
                if (bindings->HasBindingsFor(EntryKey<Event>(Event(event), entry)))
                    return true;
            return false;
        }
#endif

        bool Inert(GameObjectTemplate const& go)
        {
            // GameObjectCollectionAdapter sends a different display per aim.
            constexpr uint32 ReticleProxy = 1500021;
            // A Goober without a persistent spawn author keeps its core click,
            // even when the world settings policy considers its template empty.
            bool const generic = go.type == GAMEOBJECT_TYPE_GENERIC && go.IsEmptyForWorldSettings
                && go.StringId.empty() && GameObjectSettingsPolicy::IsEmptyTemplate(go.type, go.raw.data, go.ScriptId || !go.AIName.empty());
            if (go.entry == ReticleProxy || (!generic && !IsPassiveWmo(go)))
                return false;
            if (auto const* addon = sObjectMgr->GetGameObjectTemplateAddon(go.entry))
                if (addon->Faction || addon->Flags || addon->Mingold || addon->Maxgold || addon->WorldEffectID
                    || addon->AIAnimKitID || std::ranges::any_of(addon->ArtKits, [](uint32 id) { return id != 0; }))
                    return false;

            auto const starts = sObjectMgr->GetGOQuestRelations(go.entry);
            auto const ends = sObjectMgr->GetGOQuestInvolvedRelations(go.entry);
            if (starts.begin() != starts.end() || ends.begin() != ends.end() || sObjectMgr->IsGameObjectForQuests(go.entry)
                || !sObjectMgr->GetGameObjectQuestItemList(go.entry).empty())
                return false;
#ifdef ELUNA
            // WORLD scripts start after the initial collection load and may
            // reload. Never cache their verdict or access a map's Lua state.
            if (Eluna* engine = ::sWorld->GetEluna())
                if (HasHooks(*engine, Hooks::REGTYPE_GAMEOBJECT, Hooks::GAMEOBJECT_EVENT_COUNT, go.entry)
                    || HasHooks(*engine, Hooks::REGTYPE_GAMEOBJECT_GOSSIP, Hooks::GOSSIP_EVENT_COUNT, go.entry))
                    return false;
#endif
            return true;
        }
    }

    bool LoadPairs()
    {
        Pairs = {};
        // A missing table/column in a regular query is fatal in this core.
        QueryResult schema = CharacterDatabase.Query(
            "SELECT COUNT(*) FROM information_schema.columns c JOIN information_schema.tables t "
            "ON c.table_schema=t.table_schema AND c.table_name=t.table_name "
            "WHERE c.table_schema=DATABASE() AND c.table_name='rps_collection_pair' AND t.engine='InnoDB' "
            "AND c.is_nullable='NO' AND c.column_type LIKE '%unsigned' AND "
            "((c.data_type='int' AND c.column_name IN ('version','goEntry','decorEntry','fileDataId')) "
            "OR (c.data_type='tinyint' AND c.column_name='enabled'))");
        if (!schema || schema->Fetch()[0].GetUInt64() != 5)
        {
            TC_LOG_ERROR("housing", "RPS collection missing or incompatible rps_collection_pair schema");
            return false;
        }
        QueryResult rows = CharacterDatabase.Query(
            "SELECT p.version,p.goEntry,p.decorEntry,p.fileDataId,p.enabled "
            "FROM (SELECT 1) s LEFT JOIN rps_collection_pair p ON 1=1");
        if (!rows)
        {
            TC_LOG_ERROR("housing", "RPS collection failed to read rps_collection_pair");
            return false;
        }

        Catalog loaded;
        do
        {
            Field const* f = rows->Fetch();
            if (f[0].IsNull())
                continue;
            Pair row;
            row.Version = f[0].GetUInt32();
            row.Go = f[1].GetUInt32();
            row.Decor = f[2].GetUInt32();
            row.File = f[3].GetUInt32();
            row.Enabled = f[4].GetUInt8() == 1;
            if (!row.Version || !row.Go || !row.Decor || !row.File || f[4].GetUInt8() > 1 || !loaded.Add(row))
            {
                TC_LOG_ERROR("housing", "RPS collection invalid or duplicate pair version={} go={} decor={}",
                    row.Version, row.Go, row.Decor);
                return false;
            }
        } while (rows->NextRow());
        Pairs = std::move(loaded);
        return true;
    }

    uint32 InertModelFile(GameObjectTemplate const& object)
    {
        if (!IsWorldThread() || !object.displayId || object.size != 1 || !Inert(object))
            return 0;
        auto const* display = sGameObjectDisplayInfoStore.LookupEntry(object.displayId);
        if (!display || display->FileDataID <= 0 || display->AlternateDisplayType
            || display->ClientCreatureDisplayInfoID || display->ClientItemID || display->ObjectEffectPackageID)
            return 0;
        return uint32(display->FileDataID);
    }

    static Pair Resolve(uint32 decor, uint32 go, uint32 version, bool requireEnabled)
    {
        if (!IsWorldThread() || (version && (!decor || !go)) || (!decor && !go))
            return {};
        if (!decor)
        {
            auto const reverse = Pairs.ByGo.find({version, go});
            if (reverse == Pairs.ByGo.end() || !reverse->second)
                return {};
            decor = reverse->second;
        }
        auto const match = Pairs.ByDecor.find({version, decor});
        if (match == Pairs.ByDecor.end() || (requireEnabled && !match->second.Enabled) || (go && go != match->second.Go))
            return {};
        Pair result = match->second;
        auto const reverse = Pairs.ByGo.find({version, result.Go});
        if (reverse == Pairs.ByGo.end() || reverse->second != result.Decor)
            return {};

        auto const* model = sHouseDecorStore.LookupEntry(result.Decor);
        auto const* object = sObjectMgr->GetGameObjectTemplate(result.Go);
        if (!model || model->ModelType != HOUSING_DECOR_MODEL_TYPE_M2 || model->ModelFileDataID <= 0
            || uint32(model->ModelFileDataID) != result.File || !object || object->type != GAMEOBJECT_TYPE_GENERIC)
            return {};
        uint32 const file = InertModelFile(*object);
        if (!file || file != result.File)
            return {};

        // Enabling a row confirms manual collision and pivot review. Only an
        // identity transform is supported. Housing uses 1 for an unset scale.
        auto const& rotation = model->InitialRotation;
        if (rotation.X != 0 || rotation.Y != 0 || rotation.Z != 0
            || (model->InitialScale != 0 && model->InitialScale != 1))
            return {};
        result.DecorFile = uint32(model->ModelFileDataID);
        result.GoFile = file;
        result.Inert = result.StaticModel = result.CompatiblePivot = result.Unambiguous = true;
        return result;
    }

    Pair FindPair(uint32 decor, uint32 go, uint32 version)
    {
        return Resolve(decor, go, version, true);
    }

    bool CanProject(uint32 decor, uint32 go, uint32 version)
    {
        return version && Resolve(decor, go, version, false).Version == version;
    }
}
