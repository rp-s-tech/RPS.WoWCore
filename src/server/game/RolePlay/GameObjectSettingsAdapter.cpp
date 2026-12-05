#include "GameObjectSettingsAdapter.h"
#include "Chat.h"
#include "GameObject.h"
#include "GameObjectCollectionAdapter.h"
#include "GameObjectData.h"
#include "GameObjectNoteText.h"
#include "GameObjectSettingsMgr.h"
#include "Log.h"
#include "Map.h"
#include "MapManager.h"
#include "ObjectMgr.h"
#include "PhasingHandler.h"
#include "Player.h"
#include "RoleplayPhaseMgr.h"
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
                if (!go->GetGOInfo()->IsEmptyForWorldSettings)
                    continue;

                go->SetWorldSettingsClickFacts(sGameObjectSettingsMgr.GetClickFacts(spawnId, go->GetGoType()).Pack());
                go->UpdateDynamicFlagsForNearbyPlayers();
            }
        });
    }
}

namespace GameObjectSettingsAdapter
{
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
        else
            player->RemoveAurasDueToSpell(SPELL_WORLD_SETTINGS_MODE);

        sGameObjectSettingsMgr.ClearSelection(player->GetGUID().GetCounter());
    }

    void OnAddToWorld(GameObject* go)
    {
        GameObjectTemplate const* info = go->GetGOInfo();
        if (!info->IsEmptyForWorldSettings || !go->GetSpawnId())
            return;

        go->SetWorldSettingsClickFacts(sGameObjectSettingsMgr.GetClickFacts(go->GetSpawnId(), info->type).Pack());
    }

    void ApplyClickState(uint32& dynamicFlags, GameObject const* go, Player const* viewer)
    {
        GameObjectTemplate const* info = go->GetGOInfo();
        if (!info->IsEmptyForWorldSettings)
            return;

        // An empty template has no script, so this is a script of the spawn itself (gameobject.ScriptName).
        // Such a Goober answers clicks through its script and keeps the flags of the core.
        if (info->type == GAMEOBJECT_TYPE_GOOBER && go->GetScriptId())
            return;

        GameObjectSettings::SpawnClickFacts const spawn = GameObjectSettings::SpawnClickFacts::Unpack(go->GetWorldSettingsClickFacts());
        uint32 const viewerBnetAccountId = viewer->GetSession()->GetBattlenetAccountId();
        // The aura is looked up only for gameobjects the viewer may configure.
        bool const viewerModeActive = GameObjectSettingsPolicy::IsConfigurableBy(spawn, viewerBnetAccountId) && IsModeActive(viewer);

        dynamicFlags = GameObjectSettingsPolicy::ApplyClickState(dynamicFlags,
            GameObjectSettingsPolicy::DecideClickState(info->type, spawn, viewerBnetAccountId, viewerModeActive));
    }

    void SendOwnClickStates(Player* player)
    {
        if (!player->IsInWorld())
            return;

        uint32 const bnetAccountId = player->GetSession()->GetBattlenetAccountId();

        UF::ObjectData::Base objectMask;
        UF::GameObjectData::Base gameObjectMask;
        objectMask.MarkChanged(&UF::ObjectData::DynamicFlags);

        UpdateData update(player->GetMapId());
        for (ObjectGuid const& guid : player->m_clientGUIDs)
        {
            if (!guid.IsGameObject())
                continue;

            GameObject const* go = player->GetMap()->GetGameObject(guid);
            if (!go || !go->GetGOInfo()->IsEmptyForWorldSettings)
                continue;

            if (!GameObjectSettingsPolicy::IsConfigurableBy(GameObjectSettings::SpawnClickFacts::Unpack(go->GetWorldSettingsClickFacts()), bnetAccountId))
                continue;

            go->BuildValuesUpdateForPlayerWithMask(&update, objectMask.GetChangesMask(), gameObjectMask.GetChangesMask(), player, false);
        }

        if (!update.HasData())
            return;

        WorldPacket packet;
        update.BuildPacket(&packet);
        player->SendDirectMessage(&packet);
    }

    bool HandleUse(Player* player, GameObject const* go)
    {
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

    Optional<SelectedSpawn> GetSelectedSpawn(Player const* player)
    {
        ObjectGuid::LowType const spawnId = sGameObjectSettingsMgr.GetSelectedSpawn(GatherActorFacts(player));
        if (!spawnId)
            return {};

        GameObjectData const* data = sObjectMgr->GetGameObjectData(spawnId);
        if (!data)
            return {};

        GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(data->id);
        if (!info)
            return {};

        SelectedSpawn selected;
        selected.SpawnId = spawnId;
        selected.Entry = data->id;
        selected.Name = GetLocalizedName(player, *info);
        selected.Teleport = sGameObjectSettingsMgr.GetTeleport(spawnId);
        selected.Note = sGameObjectSettingsMgr.GetNote(spawnId);
        selected.CanSetBehavior = sGameObjectSettingsMgr.CanSetBehavior(info->type);
        selected.CanPickUp = GameObjectCollectionAdapter::CanPickUp(info->type);
        return selected;
    }

    GameObjectSettingsPolicy::ActionResult SetTeleportHere(Player const* player)
    {
        GameObjectSettings::ActorFacts const actor = GatherActorFacts(player);
        return sGameObjectSettingsMgr.SetTeleport(actor, GatherSelectedSpawnFacts(actor), GatherPlaceFacts(player));
    }

    GameObjectSettingsPolicy::ActionResult SetNote(Player const* player, std::string_view title, std::string_view text)
    {
        GameObjectSettings::ActorFacts const actor = GatherActorFacts(player);
        return sGameObjectSettingsMgr.SetNote(actor, GatherSelectedSpawnFacts(actor), title, text);
    }

    GameObjectSettingsPolicy::ActionResult ClearBehavior(Player const* player)
    {
        GameObjectSettings::ActorFacts const actor = GatherActorFacts(player);
        return sGameObjectSettingsMgr.Clear(actor, GatherSelectedSpawnFacts(actor));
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
            case GameObjectSettingsPolicy::ActionResult::DbError:
                return "DB_ERROR";
        }

        return nullptr;
    }
}
