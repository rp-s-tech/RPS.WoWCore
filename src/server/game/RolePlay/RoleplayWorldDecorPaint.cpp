#include "RoleplayWorldDecorActions.h"
#include "RoleplayHousingResult.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayDecorDyePayment.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldDecorRender.h"
#include "RoleplayWorldDecorStore.h"
#include "HousingDefines.h"
#include "HousingPackets.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "WorldSession.h"
#include <memory>
#include <utility>

namespace RpsWorldDecor::Actions
{
    namespace
    {
        bool DyeReply(Player& player, ObjectGuid decor, HousingResult result)
        {
            WorldPackets::Housing::HousingDecorSystemSetDyeSlotsResponse reply;
            reply.DecorGuid = decor;
            reply.Result = RpsHousing::WireResult(result);
            TC_LOG_DEBUG("housing", "RPS world decor: dye owner={} id={} result={} wire={}",
                player.GetGUID().GetCounter(), Render::Id(decor), uint32(result), uint32(reply.Result));
            player.GetSession()->SendPacket(reply.Write());
            return true;
        }
    }

    bool Dye(Player& player, WorldPackets::Housing::HousingDecorSetDyeSlots const& packet)
    {
        ObjectGuid const decor = packet.DecorGuid;
        uint64 const id = Render::Id(decor);
        if (!Active(player) && !id)
            return false;
        auto const* row = EditablePlacement(player, id, decor);
        // GO projections are visible too. A stale decor GUID cannot spend dyes.
        if (!row || row->GameObjectEntry || !Render::VisibleTo(player, *row))
            return DyeReply(player, decor, HOUSING_RESULT_NOT_ON_OWNED_PLOT);
        auto const mode = RpsCollection::ResolveWorldMode(player);
        // A GM flag alone never grants free dyes to an account copy. Only a
        // live library session can paint a verified service placement.
        bool const freePaint = row->Service && mode == RpsCollection::WorldMode::Service && player.IsGameMaster();
        if (row->Service != freePaint || (!freePaint && mode != RpsCollection::WorldMode::Personal
            && mode != RpsCollection::WorldMode::Legacy))
            return DyeReply(player, decor, HOUSING_RESULT_INVALID_INTERACTION);
        if (!Store::DyesEnabled())
            return DyeReply(player, decor, HOUSING_RESULT_DB_ERROR);
        if (Store::Pending(id))
            return DyeReply(player, decor, HOUSING_RESULT_TOO_MANY_REQUESTS);

        auto payment = std::make_shared<Dyes::Payment>();
        auto const result = payment->Prepare(player, row->Entry, row->Dyes, packet.DyeColorID, freePaint);
        auto const& colors = payment->Colors();
        if (result != HOUSING_RESULT_SUCCESS || colors == row->Dyes)
            return DyeReply(player, decor, result);

        auto const actor = player.GetGUID();
        auto const serial = SessionId(player);
        auto const epoch = EditorEpoch(player);
        TC_LOG_DEBUG("housing", "RPS world decor: dye request owner={} id={} entry={} slots={}/{}/{} stacks={} free={}",
            actor.GetCounter(), id, row->Entry, colors[0], colors[1], colors[2], payment->Stacks(), freePaint);
        auto submit = [actor, serial, epoch, mode, decor, id, revision = row->Revision, payment](Player& owner)
        {
            auto done = [actor, serial, epoch, mode, decor, payment](bool applied, Store::Record const& record)
            {
                Player* current = ObjectAccessor::FindConnectedPlayer(actor);
                payment->Finish(current, record.Id, applied, Store::Writable() && Store::Lookup(record.Id) != nullptr);
                if (applied)
                    Render::Refresh(record.Id);
                // Only the editor response is transient. Rendering and any
                // refund above still belong to the completed transaction.
                if (!current || !current->GetSession() || current->GetSession()->PlayerLogout() || !current->IsInWorld()
                    || current->IsBeingTeleportedFar() || current->GetActivePropertyId() || !Active(*current))
                    return;
                if (applied)
                    RefreshStorage(*current);
                if (current->GetMapId() == record.Map && SessionId(*current) == serial && EditorEpoch(*current) == epoch
                    && Editing(*current) && RpsCollection::ResolveWorldMode(*current) == mode)
                    DyeReply(*current, decor, applied ? HOUSING_RESULT_SUCCESS : HOUSING_RESULT_DB_ERROR);
            };
            return Store::Dye(actor.GetCounter(), id, revision, payment->Colors(),
                [&](CharacterDatabaseTransaction const& tx, uint64 nonce) { payment->Charge(owner, tx, nonce); },
                std::move(done)) || DyeReply(owner, decor, HOUSING_RESULT_DB_ERROR);
        };
        auto resume = [actor, ref = player.GetWeakPtr(), serial, epoch, mode, decor, id, revision = row->Revision,
            before = row->Dyes, entry = row->Entry, payment, submit](bool saved)
        {
            auto* current = ObjectAccessor::FindConnectedPlayer(actor);
            if (!current || ref.lock().get() != current || !current->GetSession() || current->GetSession()->PlayerLogout()
                || !current->IsInWorld() || current->IsBeingTeleported() || current->GetActivePropertyId()
                || SessionId(*current) != serial || EditorEpoch(*current) != epoch || !Active(*current)
                || !Editing(*current) || RpsCollection::ResolveWorldMode(*current) != mode)
                return;
            auto const* placement = EditablePlacement(*current, id, decor);
            if (!saved || !placement || placement->Service || placement->GameObjectEntry || placement->Entry != entry
                || placement->Revision != revision || placement->Dyes != before || !Render::VisibleTo(*current, *placement)
                || !payment->Recheck(*current))
            {
                DyeReply(*current, decor, HOUSING_RESULT_DB_ERROR);
                return;
            }
            submit(*current);
        };
        return payment->FlushDirty(player, std::move(resume)) || submit(player);
    }
}
