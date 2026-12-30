#include "GameObjectSettingsAdapter.h"
#include "ChatPackets.h"
#include "DB2Stores.h"
#include "HousingDefines.h"
#include "HousingMgr.h"
#include "RoleplayWorldModels.h"
#include "RoleplayWorldDecorRender.h"
#include "RoleplayWorldDecor.h"
#include "Chat.h"
#include "GameObject.h"
#include "GameObjectCollectionAdapter.h"
#include "GameObjectCollectionMgr.h"
#include "RoleplayCollectionGoLock.h"
#include "RoleplayCollectionModelPolicy.h"
#include "RoleplayCollectionPairs.h"
#include "RoleplayCollectionSpawnRegistry.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayWorldDecorStore.h"
#include "GameObjectData.h"
#include "GameObjectNoteText.h"
#include "GameObjectSettingsMgr.h"
#include "Log.h"
#include "Map.h"
#include "MapManager.h"
#include "ObjectMgr.h"
#include "PhasingHandler.h"
#include "Player.h"
#include "RBAC.h"
#include "RoleplayPhaseMgr.h"
#include "RoleplayPropertyMarket.h"
#include "SpellMgr.h"
#include "UpdateData.h"
#include "WorldSession.h"

#include <atomic>

namespace
{
    // Visible aura "Режим настройки мира": sql/custom/hotfixes/2026_11_12_00_worldsettings_mode_spell.sql.
    constexpr uint32 SPELL_WORLD_SETTINGS_MODE = 1500020;
    // Title of the note window when the author left the title empty.
    constexpr std::string_view DEFAULT_NOTE_TITLE = "Записка";

    GameObjectSettings::ActorFacts GatherActorFacts(Player const* player)
    {
        GameObjectSettings::ActorFacts actor;
        actor.PlayerGuid = player->GetGUID().GetCounter();
        actor.BnetAccountId = player->GetSession()->GetBattlenetAccountId();
        actor.AccountId = player->GetSession()->GetAccountId();
        actor.ModeActive = GameObjectSettingsAdapter::IsModeActive(player);
        return actor;
    }

    // A spawn named by its id, not by a click: it may be gone by now.
    GameObjectSettings::SpawnFacts GatherSpawnFacts(ObjectGuid::LowType spawnId)
    {
        GameObjectSettings::SpawnFacts spawn;
        spawn.SpawnId = spawnId;

        GameObjectData const* data = sObjectMgr->GetGameObjectData(spawnId);
        GameObjectTemplate const* info = data ? sObjectMgr->GetGameObjectTemplate(data->id) : nullptr;
        spawn.Exists = info != nullptr;
        if (info)
        {
            spawn.Entry = info->entry;
            spawn.Type = info->type;
        }
        return spawn;
    }

    GameObjectSettings::SpawnFacts GatherSelectedSpawnFacts(GameObjectSettings::ActorFacts const& actor)
    {
        return GatherSpawnFacts(sGameObjectSettingsMgr.GetSelectedSpawn(actor));
    }

    // Same name the player sees in the tooltip of the gameobject.
    std::string GetLocalizedName(Player const* player, GameObjectTemplate const& info)
    {
        std::string name = info.name;
        if (GameObjectLocale const* localized = sObjectMgr->GetGameObjectLocale(info.entry))
            ObjectMgr::GetLocaleString(localized->Name, player->GetSession()->GetSessionDbLocaleIndex(), name);
        return name;
    }

    GameObjectSettings::PlaceFacts GatherPlaceFacts(Player const* player)
    {
        GameObjectSettings::PlaceFacts place;
        place.MapId = player->GetMapId();
        place.Instanced = player->GetInstanceId() != 0;
        place.RpPhaseId = sRoleplayPhaseMgr.GetPlayerPhaseId(player->GetGUID().GetCounter(), place.MapId);
        place.X = player->GetPositionX();
        place.Y = player->GetPositionY();
        place.Z = player->GetPositionZ();
        place.Orientation = player->GetOrientation();
        return place;
    }

    // Returns true when the player is on the way: the default action of the gameobject must not run.
    bool RunTeleport(Player* player, ObjectGuid::LowType spawnId)
    {
        // The teleport may have been removed since the click was decided.
        Optional<GameObjectTeleport> const teleport = sGameObjectSettingsMgr.GetTeleport(spawnId);
        if (!teleport)
            return false;

        if (teleport->MapId == GameObjectSettingsPolicy::HousingMapId)
        {
            ChatHandler(player->GetSession()).SendSysMessage(
                "Общий GobTele не обслуживает Housing Map 2783: нужен PrivateHome record.");
            return false;
        }

        // Validate ACL and persist the logical context before moving the player.
        // A failed transition deliberately leaves the player at the source location.
        if (teleport->RpPhaseId && !sRoleplayPhaseMgr.TransitionPlayer(player, *teleport->RpPhaseId, teleport->MapId))
        {
            ChatHandler(player->GetSession()).SendSysMessage(
                "Телепорт отклонён: logical RP phase destination недоступна для персонажа.");
            return false;
        }

        player->TeleportTo(teleport->MapId, teleport->X, teleport->Y, teleport->Z, teleport->Orientation);
        if (teleport->LegacyPhase)
            PhasingHandler::AddPhase(player, teleport->LegacyPhase, true);

        return true;
    }

    bool IsPropertyEntrance(ObjectGuid::LowType spawnId)
    {
        return spawnId && RpsProperty::Market::IsEntrance(1, spawnId);
    }

    // Phaseable map objects never use the Generic/Goober packed flags. For
    // these templates the same atomic slot stores only the eligible character
    // counter, keeping model, script and author lookups off the viewer path.
    void SelectionMessage(Player& player, std::string const& body)
    {
        WorldPackets::Chat::Chat packet;
        packet.Initialize(CHAT_MSG_WHISPER, LANG_ADDON, &player, &player, body, 0, "", DEFAULT_LOCALE, "NN_WPLOT");
        player.SendDirectMessage(packet.Write());
    }

    uint8 GoModel(GameObjectTemplate const& info)
    {
        if (info.IsWorldSettingsWmo || info.type == GAMEOBJECT_TYPE_PHASEABLE_MO)
            return 2;
        auto const* display = sGameObjectDisplayInfoStore.LookupEntry(info.displayId);
        if (display && display->FileDataID > 0 && display->FileDataID < RpsWorldDecor::Models::FileBase)
            if (auto model = RpsWorldDecor::Models::Lookup(RpsWorldDecor::Models::FileBase + display->FileDataID))
                return model->ModelType == HOUSING_DECOR_MODEL_TYPE_WMO ? 2 : 1;
        return 1;
    }

    bool OwnMenu(Player const& player, uint64 spawn, GameObjectAuthor const& author)
    {
        if (!author.BnetAccountId || author.BnetAccountId != player.GetSession()->GetBattlenetAccountId())
            return false;
        if (!RpsCollection::Enabled())
            return true;
        return author.PlayerGuid == player.GetGUID().GetCounter()
            && (RpsCollection::Spawn::IsPersonal(spawn) || sGameObjectCollectionMgr.IsFromCollection(spawn)
                || (player.IsGameMaster() && player.CanInspectWorldObjects()));
    }

    // A read-only click never populates the selection used by Eluna mutations.
    bool InspectOnly(Player& player, GameObject const& go)
    {
        uint64 const spawn = go.GetSpawnId();
        if (OwnMenu(player, spawn, sGameObjectSettingsMgr.GetAuthor(spawn)))
            return false;
        sGameObjectSettingsMgr.ClearSelection(player.GetGUID().GetCounter());
        if (player.CanInspectWorldObjects())
            SelectionMessage(player, Trinity::StringFormat("INSPECT|{}|{}|{}", spawn, go.GetEntry(),
                GoModel(*go.GetGOInfo()) == 2 ? "WMO" : "M2"));
        return true;
    }
}

namespace GameObjectSettingsAdapter
{
    bool AcceptDecor(Player const& player, uint32 entry)
    {
        uint8 const mask = player.GetWorldSelectionMask();
        if (mask == 3)
            return true;
        auto const* model = RpsWorldDecor::Models::Lookup(entry);
        return model && ((mask == 1 && model->ModelType == HOUSING_DECOR_MODEL_TYPE_M2)
            || (mask == 2 && model->ModelType == HOUSING_DECOR_MODEL_TYPE_WMO));
    }

    bool CanSelectGo(Player const& player, GameObject const& go)
    {
        if (!go.GetSpawnId() || !IsModeActive(&player) || !(player.GetWorldSelectionMask() & GoModel(*go.GetGOInfo())))
            return false;
        auto const author = sGameObjectSettingsMgr.GetAuthor(go.GetSpawnId());
        return author.BnetAccountId && (player.CanInspectWorldObjects() || OwnMenu(player, go.GetSpawnId(), author));
    }

    void SendSelection(Player* player)
    {
        RpsWorldDecor::ResetPickList(*player);
        SelectionMessage(*player, Trinity::StringFormat("SELECT|{}|{}", uint32(player->GetWorldSelectionMask()),
            player->CanInspectWorldObjects() ? 1 : 0));
    }

    void RefreshSelection(Player* player)
    {
        sGameObjectSettingsMgr.ClearSelection(player->GetGUID().GetCounter());
        if (!player->IsInWorld() || !IsModeActive(player))
            return;
        SendOwnClickStates(player);
        if (RpsWorldDecor::SessionId(*player))
        {
            RpsWorldDecor::ReleaseSupport(*player);
            RpsWorldDecor::Render::RefreshOwner(player->GetGUID().GetCounter());
        }
        SendSelection(player);
    }

    // The author or the behaviour of a spawn changed: its live gameobjects get the new facts and the
    // players around see the new click state. Settings change on the world thread only (commands and
    // menu actions), while no map is updating, so the maps can be walked from here.
    void RefreshSpawn(ObjectGuid::LowType spawnId)
    {
        GameObjectData const* data = sObjectMgr->GetGameObjectData(spawnId);
        if (!data)
            return;

        sMapMgr->DoForAllMapsWithMapId(data->mapId, [spawnId](Map* map)
        {
            auto const spawns = map->GetGameObjectBySpawnIdStore().equal_range(spawnId);
            for (auto itr = spawns.first; itr != spawns.second; ++itr)
            {
                GameObject* go = itr->second;
                if (!go->GetGOInfo()->IsEmptyForWorldSettings && go->GetGOInfo()->type != GAMEOBJECT_TYPE_PHASEABLE_MO)
                    continue;

                OnAddToWorld(go);
                go->UpdateDynamicFlagsForNearbyPlayers();
            }
        });
    }

    void Load()
    {
        sGameObjectSettingsMgr.SetSpawnChangedHandler(&RefreshSpawn);
        sGameObjectSettingsMgr.Load([](ObjectGuid::LowType spawnId) { return sObjectMgr->GetGameObjectData(spawnId) != nullptr; });
    }

    void ValidateModeSpell()
    {
        if (!sSpellMgr->GetSpellInfo(SPELL_WORLD_SETTINGS_MODE, DIFFICULTY_NONE))
        {
            TC_LOG_ERROR("server.loading", "World settings mode is unavailable: spell {} is missing, "
                "apply sql/custom/hotfixes/2026_11_12_00_worldsettings_mode_spell.sql", SPELL_WORLD_SETTINGS_MODE);
            return;
        }

        SpellScriptsBounds const scripts = sObjectMgr->GetSpellScriptsBounds(SPELL_WORLD_SETTINGS_MODE);
        if (scripts.first == scripts.second)
            TC_LOG_ERROR("server.loading", "World settings mode will not highlight the gameobjects of a player: spell {} has no script, "
                "apply sql/custom/world/2026_11_18_00_worldsettings_mode_spell_script.sql", SPELL_WORLD_SETTINGS_MODE);
    }

    bool IsModeActive(Player const* player)
    {
        return player->HasAura(SPELL_WORLD_SETTINGS_MODE);
    }

    void SetModeActive(Player* player, bool active)
    {
        if (active)
            player->AddAura(SPELL_WORLD_SETTINGS_MODE, player);

        if (active && IsModeActive(player))
            RpsWorldDecor::Start(*player);
        else
            RpsWorldDecor::Stop(*player);

        // Aura removal immediately sends UNIT_AURA to the client. The addon
        // can leave the editor there, so release its selection and exit first.
        if (!active)
            player->RemoveAurasDueToSpell(SPELL_WORLD_SETTINGS_MODE);

        if (RpsCollection::Enabled())
            sGameObjectCollectionMgr.CancelReticle(player->GetGUID().GetCounter());
        sGameObjectSettingsMgr.ClearSelection(player->GetGUID().GetCounter());
    }

    void OnAddToWorld(GameObject* go)
    {
        GameObjectTemplate const* info = go->GetGOInfo();
        if (info->type == GAMEOBJECT_TYPE_PHASEABLE_MO)
        {
            ObjectGuid::LowType const spawn = go->GetSpawnId();
            ObjectGuid::LowType owner = 0;
            if (spawn && info->IsWorldSettingsWmo
                && !go->GetScriptId() && !IsPropertyEntrance(spawn)
                && !sGameObjectSettingsMgr.GetClickFacts(spawn, info->type).HasBehavior)
            {
                GameObjectAuthor const author = sGameObjectSettingsMgr.GetAuthor(spawn);
                if (author.BnetAccountId)
                    owner = author.PlayerGuid;
            }
            go->SetWorldSettingsClickFacts(owner);
            return;
        }
        if (!info->IsEmptyForWorldSettings || !go->GetSpawnId())
            return;

        // Keep the viewer path free of lookups. A bound door is usable even on an empty
        // Generic, and its original author cannot replace its action in settings mode.
        auto facts = sGameObjectSettingsMgr.GetClickFacts(go->GetSpawnId(), info->type);
        if (IsPropertyEntrance(go->GetSpawnId()))
        {
            facts.HasBehavior = true;
            facts.Configurable = false;
        }
        go->SetWorldSettingsClickFacts(facts.Pack());
    }

    void ApplyClickState(uint32& dynamicFlags, GameObject const* go, Player const* viewer)
    {
        GameObjectTemplate const* info = go->GetGOInfo();
        if (info->IsWorldSettingsWmo)
        {
            using GameObjectSettingsPolicy::ClickState;
            if (go->GetWorldSettingsClickFacts() && IsModeActive(viewer))
                dynamicFlags = GameObjectSettingsPolicy::ApplyClickState(dynamicFlags,
                    CanSelectGo(*viewer, *go) ? ClickState::Highlighted : ClickState::Filtered);
            return;
        }
        if (!info->IsEmptyForWorldSettings)
            return;

        // An empty template has no script, so this is a script of the spawn itself (gameobject.ScriptName).
        // Such a Goober answers clicks through its script and keeps the flags of the core.
        if (info->type == GAMEOBJECT_TYPE_GOOBER && go->GetScriptId())
            return;

        GameObjectSettings::SpawnClickFacts const spawn = GameObjectSettings::SpawnClickFacts::Unpack(go->GetWorldSettingsClickFacts());
        uint32 const viewerBnetAccountId = viewer->GetSession()->GetBattlenetAccountId();
        using namespace GameObjectSettingsPolicy;
        ClickState state = DecideClickState(info->type, spawn, viewerBnetAccountId, false);
        if (spawn.Configurable && spawn.AuthorBnetAccountId && IsModeActive(viewer))
            state = CanSelectGo(*viewer, *go) ? ClickState::Highlighted : ClickState::Filtered;
        dynamicFlags = ApplyClickState(dynamicFlags, state);
    }

    void SendOwnClickStates(Player* player)
    {
        if (!player->IsInWorld())
            return;

        UF::ObjectData::Base objectMask;
        UF::GameObjectData::Base gameObjectMask;
        objectMask.MarkChanged(&UF::ObjectData::DynamicFlags);

        UpdateData update(player->GetMapId());
        for (ObjectGuid const& guid : player->m_clientGUIDs)
        {
            if (!guid.IsGameObject())
                continue;

            GameObject const* go = player->GetMap()->GetGameObject(guid);
            if (!go)
                continue;

            if (!go->GetWorldSettingsClickFacts() || (!go->GetGOInfo()->IsWorldSettingsWmo && !go->GetGOInfo()->IsEmptyForWorldSettings))
                continue;

            go->BuildValuesUpdateForPlayerWithMask(&update, objectMask.GetChangesMask(), gameObjectMask.GetChangesMask(), player, false);
        }

        if (!update.HasData())
            return;

        WorldPacket packet;
        update.BuildPacket(&packet);
        player->SendDirectMessage(&packet);
    }

    bool HandlePassiveWmoUse(Player* player, GameObject const* go)
    {
        return go->GetGOInfo()->IsWorldSettingsWmo && go->GetWorldSettingsClickFacts()
            && CanSelectGo(*player, *go) && RpsCollection::PermanentGoEnabled()
            && !go->GetScriptId() && RpsCollection::IsPassiveWmo(*go->GetGOInfo()) && !IsPropertyEntrance(go->GetSpawnId())
            && (InspectOnly(*player, *go) || sGameObjectSettingsMgr.OpenPassiveWmoMenu(GatherActorFacts(player), go->GetSpawnId()));
    }

    // An out-of-reach USE can only select a visible authored spawn. Never call
    // GameObject::Use, scripts, criteria or the spawn's teleport from here.
    void TryRemoteMenu(Player* player, ObjectGuid const& guid)
    {
        if (!guid.IsGameObject() || !player->IsInWorld() || player->IsBeingTeleported() || player->IsInFlight()
            || player->IsCharmed() || player->IsPropertyPreview() || !IsModeActive(player))
            return;
        GameObject* go = player->GetMap()->GetGameObject(guid);
        if (!go || !go->IsInWorld() || !go->isSpawned() || !go->GetSpawnId() || go->GetScriptId()
            || !go->GetGOInfo()->IsEmptyForWorldSettings || go->GetGOInfo()->IconName == "Point"
            || IsPropertyEntrance(go->GetSpawnId()) || !player->HaveAtClient(go)
            || !player->CanSeeOrDetect(go, { .DistanceCheck = true }) || !go->CanSeeInPhaseContexts(player)
            || !go->IsAtInteractDistance(*player, float(MenuRange)))
            return;

        auto const actor = GatherActorFacts(player);
        auto const facts = GameObjectSettings::SpawnClickFacts::Unpack(go->GetWorldSettingsClickFacts());
        if (!facts.Configurable || !CanSelectGo(*player, *go) || InspectOnly(*player, *go))
            return;
        GameObjectSettings::SpawnFacts spawn;
        spawn.SpawnId = go->GetSpawnId();
        spawn.Entry = go->GetEntry();
        spawn.Type = go->GetGoType();
        sGameObjectSettingsMgr.DecideUse(actor, spawn);
    }

    bool HandleUse(Player* player, GameObject const* go)
    {
        if (IsPropertyEntrance(go->GetSpawnId()))
        {
            RpsProperty::Market::QueueOpen(player->GetGUID(), go->GetGUID());
            return true;
        }

        if (HandlePassiveWmoUse(player, go))
            return true;

        if (IsModeActive(player) && go->GetSpawnId())
        {
            auto const facts = sGameObjectSettingsMgr.GetClickFacts(go->GetSpawnId(), go->GetGoType());
            if (facts.AuthorBnetAccountId && (facts.Configurable || go->GetGOInfo()->IsWorldSettingsWmo))
            {
                if (go->GetGOInfo()->IsWorldSettingsWmo)
                    return false; // Passive menu was already attempted, never bypass its constraints.
                if ((!go->GetGOInfo()->IsEmptyForWorldSettings || go->GetScriptId())
                    && !OwnMenu(*player, go->GetSpawnId(), sGameObjectSettingsMgr.GetAuthor(go->GetSpawnId())))
                    return false; // Preserve native interactions with chairs, mailboxes and scripts.
                if (!CanSelectGo(*player, *go))
                    return true;
                if (InspectOnly(*player, *go))
                    return true;
            }
        }

        GameObjectSettings::SpawnFacts spawn;
        spawn.SpawnId = go->GetSpawnId();
        spawn.Entry = go->GetEntry();
        spawn.Type = go->GetGoType();

        switch (sGameObjectSettingsMgr.DecideUse(GatherActorFacts(player), spawn))
        {
            case GameObjectSettingsPolicy::UseDecision::OpenMenu:
                // The manager queued the menu; the window opens from the world thread.
                return true;
            case GameObjectSettingsPolicy::UseDecision::DenyNotAuthor:
                ChatHandler(player->GetSession()).SendSysMessage("Этот объект может настраивать только его автор.");
                return true;
            case GameObjectSettingsPolicy::UseDecision::DenyTemporary:
                ChatHandler(player->GetSession()).SendSysMessage("Временный объект настроить нельзя.");
                return true;
            case GameObjectSettingsPolicy::UseDecision::Teleport:
                return RunTeleport(player, spawn.SpawnId);
            case GameObjectSettingsPolicy::UseDecision::ShowNote:
                // The manager queued the note; the window opens from the world thread.
                return true;
            case GameObjectSettingsPolicy::UseDecision::DefaultAction:
                break;
        }

        return false;
    }

    void HandleMailboxClick(Player* player, GameObject const* mailbox, MailboxSignal signal)
    {
        // Set by the first reported use: from then on a late mail list request would open the menu a
        // second time, seconds after the click.
        static std::atomic<bool> useReported = false;
        if (signal == MailboxSignal::ReportedUse)
            useReported = true;
        else if (useReported)
            return;

        if (IsModeActive(player))
            HandleUse(player, mailbox);
    }

    // Eligibility for the shortcuts, never a reservation. The importer rechecks
    // the live object, all members and limits before accepting any change.
    static void FillDecorActions(Player const& player, GameObjectData const& data, GameObjectTemplate const& info,
        SelectedSpawn& selected)
    {
        namespace Store = RpsWorldDecor::Store;
        using RpsCollection::WorldMode;
        uint64 const spawn = selected.SpawnId;
        if (!RpsCollection::IsWorldThread() || !RpsCollection::PermanentGoEnabled() || !Store::Writable()
            || !player.IsInWorld() || player.IsBeingTeleported() || player.GetInstanceId() || player.GetActivePropertyId()
            || data.mapId != player.GetMapId() || data.scriptId || !data.StringId.empty() || !data.dbData
            || selected.Note || selected.Teleport || RpsCollection::GoLock::Busy(spawn)
            || sGameObjectCollectionMgr.IsProtectedSpawn(spawn))
            return;

        // GetRBACData returns the session cache. HasPermission on WorldSession
        // could synchronously reload it when the cache was invalidated.
        WorldSession const* session = player.GetSession();
        auto const* permissions = session ? session->GetRBACData() : nullptr;
        if (!permissions || session->GetSecurity() < SEC_GAMEMASTER || permissions->GetSecurityLevel() < SEC_GAMEMASTER)
            return;
        GameObjectAuthor const author = sGameObjectSettingsMgr.GetAuthor(spawn);
        if (!author.PlayerGuid || author.PlayerGuid != player.GetGUID().GetCounter()
            || !author.BnetAccountId || author.BnetAccountId != session->GetBattlenetAccountId())
            return;

        WorldMode const mode = RpsCollection::ResolveWorldMode(player);
        bool const service = mode == WorldMode::Service && RpsCollection::CanEditPermanentGo(player);
        uint64 const id = RpsCollection::Spawn::PlacementId(spawn);
        if (!service && (mode != WorldMode::Personal || !id))
            return;
        if (id)
        {
            auto const* row = Store::Lookup(id);
            if (!row || row->SpawnGuid != spawn || row->GameObjectEntry != info.entry || row->Owner != author.PlayerGuid
                || row->Service != service || Store::Pending(id) || !Store::CanUsePlacement(player, *row))
                return;
        }
        if (!RpsCollection::World::InertModelFile(info))
            return;

        selected.Grouped = RpsCollection::GoLock::Grouped(spawn);
        if (!selected.Grouped.has_value())
            return;
        selected.CanEditGo = service && !*selected.Grouped;
        selected.CanConvertDecor = RpsCollection::Spawn::Enabled()
            && RpsCollection::CanConvert(player) && permissions->HasPermission(rbac::RBAC_PERM_COMMAND_GOBJECT_DELETE)
            && (!*selected.Grouped || (RpsCollection::Spawn::GroupsEnabled()
                && permissions->HasPermission(rbac::RBAC_PERM_COMMAND_GOBJECT_GROUP_DELETE)));
    }

    Optional<SelectedSpawn> GetSelectedSpawn(Player const* player)
    {
        ObjectGuid::LowType const spawnId = sGameObjectSettingsMgr.GetSelectedSpawn(GatherActorFacts(player));
        if (!spawnId || IsPropertyEntrance(spawnId))
            return {};

        GameObjectData const* data = sObjectMgr->GetGameObjectData(spawnId);
        if (!data)
            return {};

        GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(data->id);
        if (!info || !(player->GetWorldSelectionMask() & GoModel(*info))
            || !OwnMenu(*player, spawnId, sGameObjectSettingsMgr.GetAuthor(spawnId)))
            return {};

        SelectedSpawn selected;
        selected.SpawnId = spawnId;
        selected.Entry = data->id;
        selected.Name = GetLocalizedName(player, *info);
        selected.Teleport = sGameObjectSettingsMgr.GetTeleport(spawnId);
        selected.Note = sGameObjectSettingsMgr.GetNote(spawnId);
        bool const locked = RpsCollection::GoLock::Busy(spawnId) || RpsCollection::Spawn::Bound(spawnId);
        selected.CanSetBehavior = !locked && sGameObjectSettingsMgr.CanSetBehavior(info->type);
        selected.CanPickUp = !locked && GameObjectCollectionAdapter::CanPickUp(info->type);
        FillDecorActions(*player, *data, *info, selected);
        return selected;
    }

    GameObjectSettingsPolicy::ActionResult SetTeleportHere(Player const* player)
    {
        GameObjectSettings::ActorFacts const actor = GatherActorFacts(player);
        auto const spawn = GatherSelectedSpawnFacts(actor);
        if (RpsCollection::GoLock::Busy(spawn.SpawnId) || RpsCollection::Spawn::Bound(spawn.SpawnId))
            return GameObjectSettingsPolicy::ActionResult::Busy;
        if (IsPropertyEntrance(spawn.SpawnId))
            return GameObjectSettingsPolicy::ActionResult::PropertyEntrance;
        return sGameObjectSettingsMgr.SetTeleport(actor, spawn, GatherPlaceFacts(player));
    }

    GameObjectSettingsPolicy::ActionResult SetNote(Player const* player, std::string_view title, std::string_view text)
    {
        GameObjectSettings::ActorFacts const actor = GatherActorFacts(player);
        auto const spawn = GatherSelectedSpawnFacts(actor);
        if (RpsCollection::GoLock::Busy(spawn.SpawnId) || RpsCollection::Spawn::Bound(spawn.SpawnId))
            return GameObjectSettingsPolicy::ActionResult::Busy;
        if (IsPropertyEntrance(spawn.SpawnId))
            return GameObjectSettingsPolicy::ActionResult::PropertyEntrance;
        return sGameObjectSettingsMgr.SetNote(actor, spawn, title, text);
    }

    GameObjectSettingsPolicy::ActionResult ClearBehavior(Player const* player)
    {
        GameObjectSettings::ActorFacts const actor = GatherActorFacts(player);
        auto const spawn = GatherSelectedSpawnFacts(actor);
        if (RpsCollection::GoLock::Busy(spawn.SpawnId) || RpsCollection::Spawn::Bound(spawn.SpawnId))
            return GameObjectSettingsPolicy::ActionResult::Busy;
        if (IsPropertyEntrance(spawn.SpawnId))
            return GameObjectSettingsPolicy::ActionResult::PropertyEntrance;
        return sGameObjectSettingsMgr.Clear(actor, spawn);
    }

    Optional<NoteView> GetNoteView(ObjectGuid::LowType spawnId)
    {
        Optional<GameObjectNote> const note = sGameObjectSettingsMgr.GetNote(spawnId);
        if (!note)
            return {};

        return NoteView{ GameObjectNoteText::EscapeForDisplay(note->Title.empty() ? DEFAULT_NOTE_TITLE : note->Title),
            GameObjectNoteText::EscapeForDisplay(note->Text) };
    }

    GameObjectSettingsPolicy::ActionResult SetTeleportAsStaff(Player const* staff, ObjectGuid::LowType spawnId)
    {
        if (RpsCollection::GoLock::Busy(spawnId) || RpsCollection::Spawn::Bound(spawnId))
            return GameObjectSettingsPolicy::ActionResult::Busy;
        if (IsPropertyEntrance(spawnId))
            return GameObjectSettingsPolicy::ActionResult::PropertyEntrance;
        return sGameObjectSettingsMgr.SetTeleportAsStaff(GatherActorFacts(staff), GatherSpawnFacts(spawnId), GatherPlaceFacts(staff));
    }

    char const* GetErrorCode(GameObjectSettingsPolicy::ActionResult result)
    {
        switch (result)
        {
            case GameObjectSettingsPolicy::ActionResult::Ok:
                break;
            case GameObjectSettingsPolicy::ActionResult::NoMode:
                return "NO_MODE";
            case GameObjectSettingsPolicy::ActionResult::NoTarget:
                return "NO_TARGET";
            case GameObjectSettingsPolicy::ActionResult::NotAuthor:
                return "NOT_AUTHOR";
            case GameObjectSettingsPolicy::ActionResult::TypeNotAllowed:
                return "TYPE_NOT_ALLOWED";
            case GameObjectSettingsPolicy::ActionResult::BadPlace:
                return "BAD_PLACE";
            case GameObjectSettingsPolicy::ActionResult::TextEmpty:
                return "TEXT_EMPTY";
            case GameObjectSettingsPolicy::ActionResult::TextTooLong:
                return "TEXT_TOO_LONG";
            case GameObjectSettingsPolicy::ActionResult::TextInvalid:
                return "TEXT_INVALID";
            case GameObjectSettingsPolicy::ActionResult::TitleTooLong:
                return "TITLE_TOO_LONG";
            case GameObjectSettingsPolicy::ActionResult::TitleInvalid:
                return "TITLE_INVALID";
            case GameObjectSettingsPolicy::ActionResult::HasNote:
                return "HAS_NOTE";
            case GameObjectSettingsPolicy::ActionResult::PropertyEntrance:
                return "PROPERTY_ENTRANCE";
            case GameObjectSettingsPolicy::ActionResult::DbError:
                return "DB_ERROR";
            case GameObjectSettingsPolicy::ActionResult::Busy:
                return "BUSY";
        }

        return nullptr;
    }
}
