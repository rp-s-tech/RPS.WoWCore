#include "RoleplayWorldDecorActions.h"
#include "RoleplayHousingResult.h"
#include "Chat.h"
#include "GameObject.h"
#include "GameObjectSettingsAdapter.h"
#include "HousingDefines.h"
#include "HousingMgr.h"
#include "HousingPackets.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionGoEdit.h"
#include "RoleplayPhaseMgr.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldDecorRender.h"
#include "RoleplayWorldDecorStore.h"
#include "RoleplayWorldModels.h"
#include "WorldSession.h"
#include <algorithm>
#include <cmath>
#include <optional>
#include <type_traits>
#include <unordered_map>

namespace RpsWorldDecor::Actions
{
    // Sharing a layer only grants visibility. Even staff must own the
    // placement in this exact context. GM transfers are a separate command.
    static Store::Record const* OwnedPlacement(Player const& player, uint64 id, ObjectGuid decor)
    {
        if (!id || !Editing(player) || !SessionId(player))
            return nullptr;
        Store::Record const* row = Store::Lookup(id);
        uint64 const owner = player.GetGUID().GetCounter();
        // A projected GO retains its old decor GUID. Reject stale selections
        // before LOCK can issue a support ticket or start a group preview.
        if (!row || row->GameObjectEntry || row->Id != id || row->Owner != owner || row->Map != player.GetMapId()
            || Render::DecorGuid(id, row->Entry) != decor || !Store::CanUsePlacement(player, *row))
            return nullptr;
        auto const context = sRoleplayPhaseMgr.GetPlayerContext(owner, row->Map);
        // CanEdit checks both the player's position and the original placement.
        if (!context.LayerMask || row->Phase != context.PhaseId || row->Layers != context.LayerMask
            || !CanEdit(player, Position(row->X, row->Y, row->Z)))
            return nullptr;
        return row;
    }

    Store::Record const* EditablePlacement(Player const& player, uint64 id, ObjectGuid decor)
    {
        // The filter applies to the direct target only. A filtered model can
        // still be a support or a follower in a server-resolved move.
        auto const* row = OwnedPlacement(player, id, decor);
        return row && GameObjectSettingsAdapter::AcceptDecor(player, row->Entry) ? row : nullptr;
    }

    namespace
    {
        namespace Packets = WorldPackets::Housing;

        // WORLD only. The store accepts at most one write per placement. Keep
        // one release per accepted MOVE, never a queue of client packets.
        struct PendingMove
        {
            ObjectGuid Actor;
            uint64 Session;
            uint64 Epoch;
            std::optional<bool> UnlockBit;
        };
        std::unordered_map<ObjectGuid, PendingMove> PendingMoves;

        void ReplyLock(Player& player, ObjectGuid decor, HousingResult result, bool locked, bool bit)
        {
            Packets::HousingDecorLockResponse response;
            response.DecorGuid = decor;
            response.PlayerGuid = player.GetGUID();
            response.Result = RpsHousing::WireResult(result);
            response.Locked = result == HOUSING_RESULT_SUCCESS && locked;
            response.Field_17 = bit;
            player.GetSession()->SendPacket(response.Write());
        }

        template<class Response>
        void Reply(Player& player, ObjectGuid decor, HousingResult result, bool moveBit = false)
        {
            Response response;
            if constexpr (!std::is_same_v<Response, Packets::HousingDecorRemoveResponse>)
                response.PlayerGuid = player.GetGUID();
            if constexpr (std::is_same_v<Response, Packets::HousingDecorMoveResponse>)
                response.Field_26 = result == HOUSING_RESULT_SUCCESS && moveBit;
            response.DecorGuid = decor;
            response.Result = RpsHousing::WireResult(result);
            player.GetSession()->SendPacket(response.Write());
        }

        template<class Response>
        Store::Callback Completion(Player const& player, ObjectGuid decor, bool moveBit = false, bool foreignSupport = false,
            uint64 scaleGesture = 0)
        {
            return [actor = player.GetGUID(), session = SessionId(player), epoch = EditorEpoch(player), input = EditorInput(player),
                mode = RpsCollection::ResolveWorldMode(player), decor, moveBit, foreignSupport, scaleGesture](bool committed, Store::Record const& record)
            {
                Player* current = ObjectAccessor::FindConnectedPlayer(actor);
                // Store callbacks run before the plot cleanup sweep. During a
                // worldport its serial may still exist after the editor is gone.
                bool const active = current && current->GetSession() && !current->GetSession()->PlayerLogout()
                    && current->IsInWorld() && !current->IsBeingTeleportedFar() && !current->GetActivePropertyId() && Active(*current);
                bool const sameEditor = active && current->GetMapId() == record.Map && Editing(*current)
                    && SessionId(*current) == session && EditorEpoch(*current) == epoch
                    && RpsCollection::ResolveWorldMode(*current) == mode;
                TC_LOG_DEBUG("housing", "RPS world decor: {} object {} entry {} map {} committed={} currentSession={} parent={} revision={}",
                    actor.ToString(), record.Id, record.Entry, record.Map, committed, sameEditor, record.ParentId, record.Revision);
                constexpr bool removing = std::is_same_v<Response, Packets::HousingDecorRemoveResponse>;
                constexpr bool placing = std::is_same_v<Response, Packets::HousingDecorPlaceResponse>;
                // PLACE must precede CREATE.
                if (!removing && sameEditor)
                    Reply<Response>(*current, decor, committed ? HOUSING_RESULT_SUCCESS : HOUSING_RESULT_DB_ERROR, moveBit);
                if constexpr (std::is_same_v<Response, Packets::HousingDecorMoveResponse>)
                {
                    // The client may have selected a child or started another
                    // drag meanwhile. Only the UNLOCK reply waits for the write.
                    auto move = PendingMoves.find(decor);
                    if (move != PendingMoves.end() && move->second.Actor == actor
                        && move->second.Session == session && move->second.Epoch == epoch)
                    {
                        auto const unlock = move->second.UnlockBit;
                        PendingMoves.erase(move);
                        if (sameEditor && unlock.has_value())
                        {
                            ReplyLock(*current, decor, HOUSING_RESULT_SUCCESS, false, *unlock);
                            TC_LOG_DEBUG("housing", "RPS world decor: unselect ACK after MOVE object {} session {}", record.Id, session);
                        }
                    }
                }
                if (committed && !Store::GroupingEnabled())
                    Render::Refresh(record.Id);
                if ((removing && committed) || (placing && !committed))
                    ReturnToStorage(actor.GetCounter(), decor, record.Entry, session);
                bool const syncRemoval = removing && sameEditor && committed
                    && ((mode == RpsCollection::WorldMode::Service && record.Service)
                        || (mode == RpsCollection::WorldMode::Personal && !record.Service))
                    && SyncRemoval(*current);
                if (syncRemoval)
                {
                    Reply<Response>(*current, decor, HOUSING_RESULT_SUCCESS);
                    RetireAfterAck(*current, decor);
                }
                // A new plot can open before the previous write completes. It
                // needs the committed inventory, never the old session's ACK.
                if (active && (placing || (removing && committed) || (!sameEditor && committed)))
                    RefreshStorage(*current);
                if (removing && sameEditor && !syncRemoval)
                    Reply<Response>(*current, decor, committed ? HOUSING_RESULT_SUCCESS : HOUSING_RESULT_DB_ERROR);
                if (!placing && sameEditor && !committed)
                    CorrectAfterReject(*current, decor, input, scaleGesture);
                if (sameEditor && committed && foreignSupport)
                    ChatHandler(current->GetSession()).SendSysMessage("Предмет установлен без привязки. При переносе опоры он останется на месте.");
            };
        }

        HousingResult ResolveParent(Player const& player, ObjectGuid requested, Position const& target, Store::Record& row)
        {
            bool const frame = requested.IsEmpty() || requested == Render::RoomGuid(row.Owner)
                || requested == Render::HouseGuid(row.Owner);
            bool const grouping = Store::GroupingEnabled();
            if (!grouping && frame)
                return HOUSING_RESULT_SUCCESS;

            // Precision edits give a world pose, often without a new contact.
            // Keep the existing edge only for a confirmed Expert operation.
            // Explicit surfaces (including the room) always take precedence.
            constexpr float PositionTolerance = 0.002f;
            bool const keep = requested.IsEmpty() && row.ParentId
                && (ExpertEditing(player) || target.IsInDist(row.X, row.Y, row.Z, PositionTolerance));
            if (frame && !keep)
            {
                row.ParentId = 0;
                return HOUSING_RESULT_SUCCESS;
            }

            uint64 const id = keep ? row.ParentId : Render::Id(requested);
            if (!id || id == row.Id)
                return HOUSING_RESULT_INVALID_INTERACTION;
            auto const* parent = Store::Lookup(id);
            if (!parent || parent->Id != id || (!grouping && (!parent->GameObjectEntry || row.ParentId))
                || (!keep && Render::DecorGuid(id, parent->Entry) != requested)
                || parent->Map != row.Map || parent->Phase != row.Phase || !(parent->Layers & row.Layers)
                || !CanEdit(player, Position(parent->X, parent->Y, parent->Z)) || !Render::VisibleTo(player, *parent))
                return HOUSING_RESULT_INVALID_INTERACTION;
            if (Store::Pending(id))
                return HOUSING_RESULT_TOO_MANY_REQUESTS;
            if (parent->GameObjectEntry || parent->Owner != row.Owner || !Store::CanUsePlacement(player, *parent))
            {
                // A GO, even our own, is only a surface. Never create or
                // preserve an attachment to it through a legacy decor GUID.
                if (keep)
                    return HOUSING_RESULT_INVALID_INTERACTION;
                row.ParentId = 0;
                return HOUSING_RESULT_SUCCESS;
            }
            if (parent->Layers != row.Layers)
                return HOUSING_RESULT_INVALID_INTERACTION;
            row.ParentId = id;
            return HOUSING_RESULT_SUCCESS;
        }

        template<class Packet>
        HousingResult SetTransform(Player const& player, Packet const& packet, Store::Record& row)
        {
            if (!packet.RoomGuid.IsEmpty() && packet.RoomGuid != Render::RoomGuid(row.Owner))
                return HOUSING_RESULT_ROOM_NOT_FOUND;
            Position const& target = packet.Position.Pos;
            if (!target.IsPositionValid() || !CanEdit(player, target))
                return HOUSING_RESULT_BOUNDS_FAILURE_PLOT;
            Position const& rotation = packet.Rotation.Pos;
            if (!std::isfinite(rotation.GetPositionX()) || !std::isfinite(rotation.GetPositionY())
                || !std::isfinite(rotation.GetPositionZ()) || !std::isfinite(packet.Scale) || packet.Scale < 0.0f)
                return HOUSING_RESULT_INVALID_DECOR_ITEM;

            if (HousingResult result = ResolveParent(player, packet.AttachParentGuid, target, row); result != HOUSING_RESULT_SUCCESS)
                return result;

            // Match HousingHandler's yaw, pitch, roll wire order. The packet's
            // second quaternion is not used by the retail placement path either.
            QuaternionData const q = QuaternionData::fromEulerAnglesZYX(rotation.GetPositionX(),
                rotation.GetPositionY(), rotation.GetPositionZ());
            row.X = target.GetPositionX();
            row.Y = target.GetPositionY();
            row.Z = target.GetPositionZ();
            row.RotX = q.x;
            row.RotY = q.y;
            row.RotZ = q.z;
            row.RotW = q.w;
            if (packet.Scale >= 0.01f)
                row.Scale = std::min(packet.Scale, 5.0f);
            return HOUSING_RESULT_SUCCESS;
        }

        template<class Response, class Packet>
        bool Handle(Player& player, Packet const& packet)
        {
            ObjectGuid const decor = packet.DecorGuid;
            uint64 const id = Render::Id(decor);
            if (!Active(player) && !id)
                return false;
            // End the drag even if validation fails. Keep the selection for
            // subsequent gestures and restore selectable children immediately.
            uint64 scaleGesture = 0;
            if constexpr (std::is_same_v<Packet, Packets::HousingDecorMove>)
            {
                scaleGesture = TakeScaleGesture(player, id, packet.IsBasicMove ? 0.0f : packet.Scale);
                FinishGesture(player, id);
            }
            constexpr char const* action = std::is_same_v<Packet, Packets::HousingDecorPlace> ? "place" :
                (std::is_same_v<Packet, Packets::HousingDecorMove> ? "move" : "remove");
            if constexpr (!std::is_same_v<Packet, Packets::HousingDecorRemove>)
            {
                TC_LOG_DEBUG("housing", "RPS world decor: {} {} map {} player {} target ({}, {}, {}) decor {} room {} parent {}",
                    player.GetGUID().ToString(), action, player.GetMapId(), player.GetPosition().ToString(),
                    packet.Position.Pos.GetPositionX(), packet.Position.Pos.GetPositionY(), packet.Position.Pos.GetPositionZ(),
                    decor.ToString(), packet.RoomGuid.ToString(), packet.AttachParentGuid.ToString());
                if constexpr (std::is_same_v<Packet, Packets::HousingDecorMove>)
                    TC_LOG_DEBUG("housing", "RPS world decor: move object {} field70={} field80={} flags={}/{} bit={}",
                        id, packet.Field_70.ToString(), packet.Field_80, uint32(packet.Field_85), uint32(packet.Field_86), packet.IsBasicMove);
                else
                    TC_LOG_DEBUG("housing", "RPS world decor: place object {} anchor={} attachPoint={}",
                        id, packet.AnchorMeshObjectGuid.ToString(), packet.AttachPoint);
            }
            else
                TC_LOG_DEBUG("housing", "RPS world decor: {} remove map {} object {} decor {}",
                    player.GetGUID().ToString(), player.GetMapId(), id, decor.ToString());
            auto reject = [&](HousingResult result)
            {
                TC_LOG_DEBUG("housing", "RPS world decor: {} {} rejected decor {} result {}",
                    player.GetGUID().ToString(), action, decor.ToString(), uint32(result));
                Reply<Response>(player, decor, result);
                if constexpr (!std::is_same_v<Packet, Packets::HousingDecorPlace>)
                    CorrectAfterReject(player, decor, EditorInput(player), scaleGesture);
                return true;
            };
            uint64 const owner = player.GetGUID().GetCounter();
            // This ID is a private editor view of a permanent spawn, never inventory.
            if (auto const* source = RpsCollection::GoEdit::View(player); source && source->Id == id)
            {
                if constexpr (std::is_same_v<Packet, Packets::HousingDecorMove>)
                {
                    if (!GameObjectSettingsAdapter::AcceptDecor(player, source->Entry)
                        || !RpsCollection::GoEdit::Select(player, id, decor)
                        || (!packet.AttachParentGuid.IsEmpty() && packet.AttachParentGuid != Render::RoomGuid(owner)
                            && packet.AttachParentGuid != Render::HouseGuid(owner)))
                        return reject(HOUSING_RESULT_INVALID_INTERACTION);
                    if (!player.GetSession()->CheckHousingDecorThrottle())
                        return reject(HOUSING_RESULT_TOO_MANY_REQUESTS);
                    Store::Record target = *source;
                    if (HousingResult result = SetTransform(player, packet, target); result != HOUSING_RESULT_SUCCESS)
                        return reject(result);
                    if (!RpsCollection::GoEdit::Move(player, target, [decor, bit = packet.IsBasicMove](Player& current, bool ok)
                    {
                        Reply<Response>(current, decor, ok ? HOUSING_RESULT_SUCCESS : HOUSING_RESULT_TRANSACTION_FAILURE, bit);
                    }))
                        return reject(HOUSING_RESULT_INVALID_INTERACTION);
                    return true;
                }
                return reject(HOUSING_RESULT_INVALID_DECOR_ITEM);
            }
            if constexpr (std::is_same_v<Packet, Packets::HousingDecorPlace>)
            {
                if (!id || !Editing(player) || !SessionId(player) || !CanEdit(player, player.GetPosition()))
                    return reject(HOUSING_RESULT_NOT_ON_OWNED_PLOT);
                if (auto const* placed = Store::Lookup(id); placed && placed->GameObjectEntry)
                    return reject(HOUSING_RESULT_INVALID_DECOR_ITEM);
                if (!player.GetSession()->CheckHousingDecorThrottle() || Store::Pending(id))
                    return reject(HOUSING_RESULT_TOO_MANY_REQUESTS);
                auto const context = sRoleplayPhaseMgr.GetPlayerContext(owner, player.GetMapId());
                if (!context.LayerMask)
                    return reject(HOUSING_RESULT_NOT_ON_OWNED_PLOT);

                Store::Record row;
                row.Id = id;
                row.Owner = owner;
                row.Map = player.GetMapId();
                row.GameAccountId = player.GetSession()->GetAccountId();
                row.BnetAccountId = player.GetSession()->GetBattlenetAccountId();
                row.Phase = context.PhaseId;
                row.Layers = context.LayerMask;
                if (HousingResult result = SetTransform(player, packet, row); result != HOUSING_RESULT_SUCCESS)
                    return reject(result);
                // Give a precise error before consuming the preview. Create
                // rechecks the quota against the server-side reservation.
                bool const service = RpsCollection::ResolveWorldMode(player) == RpsCollection::WorldMode::Service;
                if (!Store::HasCapacity(row.BnetAccountId, row.GameAccountId, row.Map, service))
                    return reject(HOUSING_RESULT_MAX_PLACED_DECOR_REACHED);
                // Consume only a preview issued by this editor session. No fallback
                // from client GUID bits to the player's real storage or DB2 catalog.
                if (!TakePending(player, decor, row.Entry))
                    return reject(HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE);
                auto const* entry = Models::Lookup(row.Entry);
                if (!entry || (!service && Models::IsReserved(row.Entry))
                    || Render::DecorGuid(id, row.Entry) != decor || !Render::Supports(row.Entry))
                {
                    if (RpsCollection::Enabled())
                        CancelCommandOffer(player, decor, row.Entry);
                    else
                        Store::Release(owner, id);
                    return reject(HOUSING_RESULT_INVALID_DECOR_ITEM);
                }
                if (packet.Scale < 0.01f && std::isfinite(entry->InitialScale) && entry->InitialScale >= 0.01f)
                    row.Scale = std::min(entry->InitialScale, 5.0f);
                bool const foreign = !row.ParentId && Render::Id(packet.AttachParentGuid);
                if (!Store::Create(row, Completion<Response>(player, decor, false, foreign)))
                {
                    CancelCommandOffer(player, decor, row.Entry);
                    return reject(HOUSING_RESULT_TRANSACTION_FAILURE);
                }
            }
            else
            {
                Store::Record const* original = EditablePlacement(player, id, decor);
                if (!original)
                    return reject(HOUSING_RESULT_NOT_ON_OWNED_PLOT);
                // A gesture can temporarily replace the editor mesh. Resolve
                // the live anchor, including that preview, before accepting it.
                if (RpsCollection::Enabled() && !Render::EditorModel(player, *original))
                    return reject(HOUSING_RESULT_INVALID_INTERACTION);
                if constexpr (std::is_same_v<Packet, Packets::HousingDecorRemove>)
                    ReleaseSupport(player, id);
                if (!player.GetSession()->CheckHousingDecorThrottle() || Store::Pending(id))
                    return reject(HOUSING_RESULT_TOO_MANY_REQUESTS);
                auto allowed = [&](Store::Record const& item)
                {
                    return !item.GameObjectEntry && item.Owner == owner && item.Map == original->Map && item.Phase == original->Phase
                        && item.Layers == original->Layers && Store::CanUsePlacement(player, item)
                        && CanEdit(player, Position(item.X, item.Y, item.Z));
                };
                if constexpr (std::is_same_v<Packet, Packets::HousingDecorMove>)
                {
                    Store::Record row = *original;
                    if (HousingResult result = SetTransform(player, packet, row); result != HOUSING_RESULT_SUCCESS)
                        return reject(result);
                    if (Store::GroupingEnabled() && !Store::CheckMove(row, allowed))
                        return reject(HOUSING_RESULT_INVALID_INTERACTION);
                    // Echo the request bit only on success. The server resolves
                    // the affected subtree independently of the client's flags.
                    bool const moveBit = Store::GroupingEnabled() && packet.IsBasicMove;
                    bool const foreign = !row.ParentId && Render::Id(packet.AttachParentGuid);
                    if (!Store::Move(owner, row, Completion<Response>(player, decor, moveBit, foreign, scaleGesture), EditorEpoch(player)))
                        return reject(HOUSING_RESULT_TRANSACTION_FAILURE);
                    if (Store::GroupingEnabled())
                        PendingMoves.emplace(decor, PendingMove{ player.GetGUID(), SessionId(player), EditorEpoch(player), std::nullopt });
                }
                else
                {
                    if (RpsCollection::Enabled() && (original->ParentId || !Store::Children(id).empty())
                        && !Store::CanDetach(*original))
                    {
                        ChatHandler(player.GetSession()).PSendSysMessage("Проверьте связи через .gdecor group %llu. "
                            "Отделите предмет от опоры и прикреплённые к нему предметы командой .gdecor detach <ID предмета>.", id);
                        return reject(HOUSING_RESULT_INVALID_INTERACTION);
                    }
                    if (Store::GroupingEnabled() && !Store::CheckRemove(id, allowed))
                        return reject(HOUSING_RESULT_INVALID_INTERACTION);
                    if (!Store::Remove(owner, id, original->Revision, Completion<Response>(player, decor)))
                        return reject(HOUSING_RESULT_TRANSACTION_FAILURE);
                }
            }
            return true;
        }
    }

    bool Place(Player& player, Packets::HousingDecorPlace const& packet)
    {
        return Handle<Packets::HousingDecorPlaceResponse>(player, packet);
    }

    bool Move(Player& player, Packets::HousingDecorMove const& packet)
    {
        return Handle<Packets::HousingDecorMoveResponse>(player, packet);
    }

    bool Remove(Player& player, Packets::HousingDecorRemove const& packet)
    {
        return Handle<Packets::HousingDecorRemoveResponse>(player, packet);
    }

    bool Lock(Player& player, Packets::HousingDecorLock const& packet)
    {
        uint64 const id = Render::Id(packet.DecorGuid);
        if (!Active(player) && !id)
            return false;

        if (auto const* source = RpsCollection::GoEdit::View(player); source && source->Id == id)
        {
            bool const valid = (!packet.Locked || GameObjectSettingsAdapter::AcceptDecor(player, source->Entry))
                && RpsCollection::GoEdit::Select(player, id, packet.DecorGuid);
            if (valid && packet.Locked)
                TrackSelection(player, {}, false, false); // The private GO now owns selection.
            if (valid && !packet.Locked && RpsCollection::GoEdit::WaitForMove(player, id, packet.Field_49))
                return true;
            ReplyLock(player, packet.DecorGuid, valid ? HOUSING_RESULT_SUCCESS : HOUSING_RESULT_INVALID_INTERACTION,
                packet.Locked, packet.Field_49);
            return true;
        }

        // Only one character may edit this placement. Selection needs an ACK,
        // not a persistent lock. A release can arrive before MOVE commits.
        HousingResult result = HOUSING_RESULT_SUCCESS;
        // A mask change must not strand an outstanding MOVE/UNLOCK pair.
        Store::Record const* row = packet.Locked ? EditablePlacement(player, id, packet.DecorGuid)
            : OwnedPlacement(player, id, packet.DecorGuid);
        if (!row)
            result = HOUSING_RESULT_NOT_ON_OWNED_PLOT;
        else if (packet.Locked && Store::Pending(id)
            && !(Store::CanSelectMovingChild(row->Owner, id, EditorEpoch(player)) && Render::VisibleTo(player, *row)))
            result = HOUSING_RESULT_TOO_MANY_REQUESTS;

        // Selection only issues a ticket. The actual drag starts the preview.
        bool const accepted = result == HOUSING_RESULT_SUCCESS && Store::GroupingEnabled();
        bool const ticket = accepted && packet.Locked && SelectSupport(player, id, packet.Field_49);
        bool const replyBit = !Store::GroupingEnabled() || packet.Field_49;
        if (result == HOUSING_RESULT_SUCCESS)
            TrackSelection(player, packet.DecorGuid, packet.Locked, replyBit);
        TC_LOG_DEBUG("housing", "RPS world decor: {} {} map {} object {} decor {} result {} bit={} replyBit={} gestureTicket={}",
            player.GetGUID().ToString(), packet.Locked ? "select" : "unselect", player.GetMapId(), id,
            packet.DecorGuid.ToString(), uint32(result), packet.Field_49, replyBit, ticket);
        if (accepted && !packet.Locked)
            ReleaseSupport(player, id);
        // Basic mode sends MOVE and UNLOCK back-to-back. Retail acknowledges
        // MOVE first, so don't let an immediate release overtake the DB result.
        if (!packet.Locked && result == HOUSING_RESULT_SUCCESS)
        {
            auto move = PendingMoves.find(packet.DecorGuid);
            if (move != PendingMoves.end() && move->second.Actor == player.GetGUID()
                && move->second.Session == SessionId(player) && move->second.Epoch == EditorEpoch(player))
            {
                if (!move->second.UnlockBit.has_value())
                    move->second.UnlockBit = packet.Field_49;
                return true;
            }
        }
        ReplyLock(player, packet.DecorGuid, result, packet.Locked, replyBit);
        return true;
    }
}
