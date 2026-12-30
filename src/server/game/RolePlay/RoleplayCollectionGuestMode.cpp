#include "RoleplayCollectionGuestMode.h"
#include "Account.h"
#include "Housing.h"
#include "HousingDefines.h"
#include "HousingPackets.h"
#include "HousingPlayerHouseEntity.h"
#include "Map.h"
#include "Player.h"
#include "RoleplayCollectionMode.h"
#include "Spell.h"
#include "SpellAuraDefines.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellMgr.h"
#include "SpellPackets.h"
#include "Timer.h"
#include "UpdateData.h"
#include "WorldSession.h"
#include <unordered_map>

namespace RpsCollection::GuestMode
{
    namespace
    {
        struct Effects
        {
            ObjectGuid House;
            uint32 Login;
            ObjectGuid Cast;
            uint16 ManualSlot = MAX_AURAS;
        };

        // The player weak pointer expires on a map transfer. Keep only the
        // character's login stamp and the effects that need to be unwound.
        std::unordered_map<ObjectGuid, Effects> Editors;

        bool CanSend(Player& player)
        {
            WorldSession* session = player.GetSession();
            return player.IsInWorld() && player.FindMap() && session && session->GetPlayer() == &player && !session->PlayerLogout();
        }

        void Respond(Player& player, ObjectGuid house, bool active)
        {
            WorldPackets::Housing::HousingDecorSetEditModeResponse response;
            response.HouseGuid = house;
            response.BNetAccountGuid = player.GetSession()->GetBattlenetAccountGUID();
            response.Result = HOUSING_RESULT_SUCCESS;
            if (active)
                response.AllowedEditor.push_back(player.GetGUID());
            player.SendDirectMessage(response.Write());
        }

        void UpdatePlayer(Player& player)
        {
            player.BuildUpdateChangesMask();
            UpdateData update(player.GetMapId());
            WorldPacket packet;
            player.BuildValuesUpdateBlockForPlayer(&update, &player);
            update.BuildPacket(&packet);
            player.SendDirectMessage(&packet);
            player.ClearUpdateMask(true);
        }

        bool FreeSlot(Player const& player, uint16 slot)
        {
            for (AuraApplication const* aura : player.GetVisibleAuras())
                if (aura->GetSlot() == slot)
                    return false;
            return true;
        }

        void ManualAura(Player& player, uint16 slot, ObjectGuid cast)
        {
            WorldPackets::Spells::AuraUpdate update;
            update.UpdateAll = false;
            update.UnitGUID = player.GetGUID();
            auto& info = update.Auras.emplace_back();
            info.Slot = slot;
            if (!cast.IsEmpty())
            {
                info.AuraData.emplace();
                info.AuraData->CastID = cast;
                info.AuraData->SpellID = SPELL_HOUSING_EDIT_MODE_AURA;
                info.AuraData->Flags = AFLAG_SELF_CAST;
                info.AuraData->ActiveFlags = 15;
                info.AuraData->CastLevel = 36;
                info.AuraData->Applications = 0;
            }
            player.SendDirectMessage(update.Write());
        }

        bool Apply(Player& player, Effects& effects)
        {
            if (sSpellMgr->GetSpellInfo(SPELL_HOUSING_EDIT_MODE_AURA, DIFFICULTY_NONE))
            {
                if (player.CastSpell(&player, SPELL_HOUSING_EDIT_MODE_AURA, true) != SPELL_CAST_OK)
                    return false;
                if (Aura const* aura = player.GetAura(SPELL_HOUSING_EDIT_MODE_AURA, player.GetGUID()))
                    effects.Cast = aura->GetCastId();
                return true;
            }

            // Same DB2 fallback as HousingHandler, but never overwrite an
            // existing visible aura or clear a slot reclaimed by another cast.
            uint16 slot = 51;
            if (!FreeSlot(player, slot))
            {
                slot = MAX_AURAS - 1;
                while (slot && !FreeSlot(player, slot))
                    --slot;
                if (!slot && !FreeSlot(player, slot))
                    return false;
            }
            effects.ManualSlot = slot;
            effects.Cast = ObjectGuid::Create<HighGuid::Cast>(SPELL_CAST_SOURCE_NORMAL, player.GetMapId(),
                SPELL_HOUSING_EDIT_MODE_AURA, player.GetMap()->GenerateLowGuid<HighGuid::Cast>());
            ManualAura(player, slot, effects.Cast);

            WorldPackets::Spells::SpellStart start;
            start.Cast.CasterGUID = player.GetGUID();
            start.Cast.CasterUnit = player.GetGUID();
            start.Cast.CastID = effects.Cast;
            start.Cast.SpellID = SPELL_HOUSING_EDIT_MODE_AURA;
            start.Cast.CastFlags = CAST_FLAG_PENDING | CAST_FLAG_HAS_TRAJECTORY | CAST_FLAG_UNKNOWN_3 | CAST_FLAG_UNKNOWN_4;
            player.SendDirectMessage(start.Write());

            WorldPackets::Spells::SpellGo go;
            go.Cast.CasterGUID = player.GetGUID();
            go.Cast.CasterUnit = player.GetGUID();
            go.Cast.CastID = effects.Cast;
            go.Cast.SpellID = SPELL_HOUSING_EDIT_MODE_AURA;
            go.Cast.CastFlags = CAST_FLAG_PENDING | CAST_FLAG_UNKNOWN_3 | CAST_FLAG_UNKNOWN_4 | CAST_FLAG_UNKNOWN_9 | CAST_FLAG_UNKNOWN_10;
            go.Cast.CastFlagsEx = 16;
            go.Cast.CastFlagsEx2 = 4;
            go.Cast.CastTime = getMSTime();
            go.Cast.Target.Flags = TARGET_FLAG_UNIT;
            go.Cast.HitTargets.push_back(player.GetGUID());
            go.Cast.HitStatus.emplace_back(uint8(0));
            go.LogData.Initialize(&player);
            player.SendDirectMessage(go.Write());
            return true;
        }

        bool Close(Player& player, ObjectGuid house, bool forced)
        {
            auto it = Editors.find(player.GetGUID());
            if (it == Editors.end() || it->second.House != house || it->second.Login != player.GetInGameTime())
                return false;
            Effects const effects = it->second;
            Editors.erase(it);

            if (effects.ManualSlot != MAX_AURAS)
            {
                if (CanSend(player) && FreeSlot(player, effects.ManualSlot))
                    ManualAura(player, effects.ManualSlot, ObjectGuid::Empty);
            }
            else if (!effects.Cast.IsEmpty())
                if (Aura* aura = player.GetAura(SPELL_HOUSING_EDIT_MODE_AURA,
                    [&](Aura const* current) { return current->GetCastId() == effects.Cast; }))
                    player.RemoveAura(aura);

            if (player.m_playerHouseInfoComponentData.has_value()
                && *player.m_playerHouseInfoComponentData->EditorMode != HOUSE_EDITING_CONTEXT_DECOR)
                return true;

            bool const pacified = player.HasAuraType(SPELL_AURA_MOD_PACIFY) || player.HasAuraType(SPELL_AURA_MOD_PACIFY_SILENCE);
            bool const noActions = player.HasAuraType(SPELL_AURA_MOD_NO_ACTIONS);
            int32 silence = 0;
            for (AuraType type : { SPELL_AURA_MOD_SILENCE, SPELL_AURA_MOD_PACIFY_SILENCE })
                for (AuraEffect const* effect : player.GetAuraEffectsByType(type))
                    silence |= effect->GetMiscValue();

            // The native helper also clears both account update masks and all
            // housing auras. Preserve unrelated changes queued during the visit.
            if (forced && CanSend(player) && player.m_playerHouseInfoComponentData.has_value()
                && player.GetSession()->HasHousingPlayerHouseEntity() && !pacified && !noActions && !silence
                && !player.HasAura(SPELL_HOUSING_EDIT_MODE_AURA) && !player.HasAura(SPELL_HOUSING_ROOM_EDIT_MODE_AURA)
                && !player.GetSession()->GetBattlenetAccount().m_housingStorageData->GetChangesMask().IsAnySet()
                && !player.GetSession()->GetHousingPlayerHouseEntity().m_housingPlayerHouseData->GetChangesMask().IsAnySet())
            {
                player.GetSession()->ForceExitHousingEditorModes(house);
                return true;
            }

            if (!pacified)
                player.RemoveUnitFlag(UNIT_FLAG_PACIFIED);
            if (!noActions)
                player.RemoveUnitFlag2(UNIT_FLAG2_NO_ACTIONS);
            player.ReplaceAllSilencedSchoolMask(SpellSchoolMask(silence));
            player.SetHousingEditorModeUpdateField(HOUSE_EDITING_CONTEXT_NONE);
            if (CanSend(player))
            {
                Respond(player, house, false);
                UpdatePlayer(player);
            }
            return true;
        }
    }

    bool Set(Player& player, Housing const& scene, bool active)
    {
        if (!IsWorldThread())
            return false;
        ObjectGuid const house = scene.GetHouseGuid();
        if (!active)
            return Close(player, house, false);
        if (!GuestEditorEnabled() || !CanSend(player) || player.IsBeingTeleported() || house.IsEmpty()
            || !scene.GetPropertyId() || scene.GetOwner() || !scene.GetPropertySnapshotAccount()
            || player.GetGuestPropertyScene(scene.GetPropertyId()) != &scene || !player.m_playerHouseInfoComponentData.has_value())
            return false;

        uint8 const context = *player.m_playerHouseInfoComponentData->EditorMode;
        if (auto it = Editors.find(player.GetGUID()); it != Editors.end())
        {
            if (it->second.Login == player.GetInGameTime())
            {
                if (it->second.House != house || context != HOUSE_EDITING_CONTEXT_DECOR)
                    return false;
                Respond(player, house, true);
                return true;
            }
            Editors.erase(it);
        }
        if (context != HOUSE_EDITING_CONTEXT_NONE || player.HasUnitFlag(UNIT_FLAG_PACIFIED)
            || player.HasUnitFlag2(UNIT_FLAG2_NO_ACTIONS) || player.IsSilenced(SPELL_SCHOOL_MASK_ALL)
            || player.HasAura(SPELL_HOUSING_EDIT_MODE_AURA) || player.HasAura(SPELL_HOUSING_ROOM_EDIT_MODE_AURA))
            return false;

        // Basic and Expert share the same DECOR context on the player.
        // No changes to the visitor snapshot, house ownership or account storage.
        Effects effects{ house, player.GetInGameTime(), ObjectGuid::Empty };
        player.SetHousingEditorModeUpdateField(HOUSE_EDITING_CONTEXT_DECOR);
        if (!Apply(player, effects))
        {
            player.SetHousingEditorModeUpdateField(HOUSE_EDITING_CONTEXT_NONE);
            return false;
        }
        Editors.emplace(player.GetGUID(), effects);
        Respond(player, house, true);
        player.SetUnitFlag(UNIT_FLAG_PACIFIED);
        player.SetUnitFlag2(UNIT_FLAG2_NO_ACTIONS);
        player.ReplaceAllSilencedSchoolMask(SPELL_SCHOOL_MASK_ALL);
        UpdatePlayer(player);
        return true;
    }

    void Stop(Player& player, ObjectGuid house)
    {
        if (IsWorldThread())
            Close(player, house, true);
    }

    void Forget(ObjectGuid guest)
    {
        if (IsWorldThread())
            Editors.erase(guest);
    }
}
