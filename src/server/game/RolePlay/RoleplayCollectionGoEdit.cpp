#include "RoleplayCollectionGoEdit.h"
#include "GameObjectData.h"
#include "GridDefines.h"
#include "HousingDefines.h"
#include "HousingPackets.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RoleplayCollectionGoLock.h"
#include "RoleplayCollectionGoSource.h"
#include "RoleplayCollectionGoView.h"
#include "RoleplayCollectionGoWrite.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldDecorRender.h"
#include "RoleplayWorldModels.h"
#include "WorldSession.h"
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>

namespace RpsCollection::GoEdit
{
    namespace
    {
        namespace Decor = RpsWorldDecor;
        namespace Store = Decor::Store;

        struct Session
        {
            ObjectGuid Actor;
            uint64 Serial;
            uint64 Spawn;
            Row Original;
            bool Preview = true;
            uint64 PendingEpoch = 0;
            std::optional<bool> Unlock = std::nullopt;
        };

        // WORLD only. A pending session owns the spawn and ID even after logout.
        std::unordered_map<uint64, Session> Sessions;
        bool WriterReady = false;

        bool Current(Player const& player, Session const& edit)
        {
            Row const& r = edit.Original;
            return player.IsInWorld() && player.GetGUID() == edit.Actor && Decor::SessionId(player) == edit.Serial
                && (!edit.PendingEpoch || edit.PendingEpoch == Decor::EditorEpoch(player))
                && CanEditPermanentGo(player) && Store::Writable() && GoLock::Busy(edit.Spawn)
                && Decor::CanEdit(player, Position(r.X, r.Y, r.Z));
        }

        bool SameObject(Row const& a, Row const& b)
        {
            return a.Id == b.Id && a.Owner == b.Owner && a.Revision == b.Revision && a.Map == b.Map
                && a.Phase == b.Phase && a.Layers == b.Layers && a.Entry == b.Entry
                && a.GameObjectEntry == b.GameObjectEntry && a.GameObjectPairVersion == b.GameObjectPairVersion
                && a.GameAccountId == b.GameAccountId && a.BnetAccountId == b.BnetAccountId
                && a.Service == b.Service && a.Unmanaged == b.Unmanaged && a.Dyes == b.Dyes && !b.ParentId;
        }

        void Hide(Session& edit, Player* player)
        {
            if (!std::exchange(edit.Preview, false))
                return;
            Row const& row = edit.Original;
            if (!player)
                return GoView::Drop(row.Owner, row.Id);
            GoView::Hide(*player, row.Id);
            if (player->IsInWorld() && player->GetSession() && !player->GetSession()->PlayerLogout()
                && Decor::SessionId(*player) == edit.Serial)
                Decor::RefreshStorage(*player);
        }

        void Release(Session const& edit)
        {
            Store::Release(edit.Original.Owner, edit.Original.Id);
            GoLock::Release(edit.Spawn);
        }

        bool Cancel(Session& edit, Player* player)
        {
            Hide(edit, player);
            if (edit.PendingEpoch)
                return false;
            Release(edit);
            Sessions.erase(edit.Original.Owner);
            return true;
        }

        void Finish(Row const& target, bool committed, std::function<void(Player&, bool)> const& done)
        {
            auto it = Sessions.find(target.Owner);
            if (it == Sessions.end() || it->second.Original.Id != target.Id || !it->second.PendingEpoch)
                return;
            auto node = Sessions.extract(it);
            Session& edit = node.mapped();
            Row const& from = edit.Original;
            Player* player = ObjectAccessor::FindConnectedPlayer(edit.Actor);
            Hide(edit, player);
            // A confirmed transaction belongs to the world, even after logout.
            if (committed && !GoSource::ApplyCommitted(edit.Spawn, from.GameObjectEntry, from, target))
                TC_LOG_ERROR("housing", "RPS permanent GO {} committed but failed to refresh in world", edit.Spawn);
            Release(edit);

            player = ObjectAccessor::FindConnectedPlayer(edit.Actor);
            if (!player || !player->IsInWorld() || Decor::SessionId(*player) != edit.Serial || Decor::EditorEpoch(*player) != edit.PendingEpoch
                || !CanEditPermanentGo(*player) || !Decor::CanEdit(*player, Position(from.X, from.Y, from.Z)))
                return;
            done(*player, committed);
            if (edit.Unlock.has_value())
            {
                WorldPackets::Housing::HousingDecorLockResponse response;
                response.DecorGuid = Decor::Render::DecorGuid(from.Id, from.Entry);
                response.PlayerGuid = edit.Actor;
                response.Result = HOUSING_RESULT_SUCCESS;
                response.Locked = false;
                response.Field_17 = *edit.Unlock;
                player->GetSession()->SendPacket(response.Write());
            }
        }
    }

    bool Initialize()
    {
        if (!IsWorldThread() || !PermanentGoEnabled() || !LibraryEnabled())
            return false;
        if (!WriterReady)
            WriterReady = GoWrite::Initialize();
        return WriterReady;
    }

    bool Open(Player& player, uint64 spawn, std::string& error)
    {
        error.clear();
        if (!PermanentGoEnabled() || !LibraryEnabled())
        {
            error = "На сервере отключена служебная библиотека или правка постоянных GO.";
            return false;
        }
        if (!IsWorldThread() || !player.IsInWorld() || !CanEditPermanentGo(player))
        {
            error = "Для правки постоянных GO нужны режим ГМ и право на .gdecor editgo.";
            return false;
        }
        if (!WriterReady || !Store::Writable())
        {
            error = "Сохранение постоянных GO недоступно. Администратору нужно проверить журнал housing.";
            return false;
        }
        if (!Decor::SessionId(player) || Decor::Editing(player) || !Decor::CanEdit(player, player.GetPosition()))
        {
            error = "Откройте доступный служебный участок и закройте редактор перед выбором GO.";
            return false;
        }
        uint64 const owner = player.GetGUID().GetCounter();
        if (Sessions.contains(owner) || !GoLock::Acquire(spawn))
        {
            error = "Завершите текущую правку GO или дождитесь сохранения объекта.";
            return false;
        }

        Row row;
        // Resolve validates either a catalog pair or the staff-only model.
        GameObject* source = GoSource::Resolve(player, spawn, row, error);
        if (!source || !(row.Id = Store::Reserve(owner)))
        {
            GoLock::Release(spawn);
            if (error.empty())
                error = "Не удалось зарезервировать модель GO для редактора.";
            return false;
        }
        row.Revision = 1;
        Session& edit = Sessions.emplace(owner, Session{ player.GetGUID(), Decor::SessionId(player), spawn, row }).first->second;
        // The model need not be part of the current search. Send its private
        // client record before publishing either the placed GUID or the mesh.
        if (Decor::Models::IsReserved(row.Entry))
            Decor::Models::Send(*player.GetSession(), std::span<uint32 const>(&row.Entry, 1));
        // Publish the placed item before creating its private mesh.
        Decor::RefreshStorage(player);
        if (GoView::Show(player, *source, row))
            return true;
        Cancel(edit, &player);
        error = "Не удалось показать GO как декор. Проверьте видимость объекта и границы участка.";
        return false;
    }

    bool Close(Player& player)
    {
        if (!IsWorldThread())
            return false;
        auto it = Sessions.find(player.GetGUID().GetCounter());
        return it != Sessions.end() && it->second.Serial == Decor::SessionId(player) && Cancel(it->second, &player);
    }

    Row const* View(Player const& player)
    {
        if (!IsWorldThread())
            return nullptr;
        auto it = Sessions.find(player.GetGUID().GetCounter());
        return it != Sessions.end() && it->second.Preview && Current(player, it->second) ? &it->second.Original : nullptr;
    }

    bool Select(Player const& player, uint64 id, ObjectGuid const& guid)
    {
        Row const* row = View(player);
        return row && row->Id == id && Decor::Editing(player) && Decor::Render::DecorGuid(id, row->Entry) == guid
            && GoView::Visible(player, id);
    }

    bool Move(Player& player, Row const& target, std::function<void(Player&, bool)> done)
    {
        Row const* from = View(player);
        if (!from || !done || !SameObject(*from, target) || !Decor::Editing(player) || !Decor::EditorEpoch(player)
            || !GoView::Visible(player, target.Id) || !Trinity::IsValidMapCoord(target.X, target.Y, target.Z)
            || !QuaternionData(target.RotX, target.RotY, target.RotZ, target.RotW).isUnit()
            || !(target.Scale >= 0.1f && target.Scale <= 3.f) || !player.GetMap()->IsGridLoaded(target.X, target.Y)
            || !Decor::CanEdit(player, Position(target.X, target.Y, target.Z)))
            return false;

        Session& edit = Sessions.at(from->Owner);
        if (edit.PendingEpoch)
            return false;
        Row current = *from;
        std::string error;
        if (!GoSource::Resolve(player, edit.Spawn, current, error, true) || !SameObject(*from, current)
            || from->X != current.X || from->Y != current.Y || from->Z != current.Z || from->Scale != current.Scale
            || from->RotX != current.RotX || from->RotY != current.RotY || from->RotZ != current.RotZ || from->RotW != current.RotW)
            return false;

        edit.PendingEpoch = Decor::EditorEpoch(player);
        if (GoWrite::Start(edit.Spawn, from->GameObjectEntry, *from, target,
            [target, done = std::move(done)](bool committed) { Finish(target, committed, done); }))
            return true;
        edit.PendingEpoch = 0;
        return false;
    }

    bool WaitForMove(Player const& player, uint64 id, bool bit)
    {
        if (!IsWorldThread())
            return false;
        auto it = Sessions.find(player.GetGUID().GetCounter());
        if (it == Sessions.end() || it->second.Original.Id != id || !it->second.PendingEpoch
            || it->second.PendingEpoch != Decor::EditorEpoch(player) || it->second.Serial != Decor::SessionId(player))
            return false;
        if (!it->second.Unlock.has_value())
            it->second.Unlock = bit;
        return true;
    }

    void Update()
    {
        if (!IsWorldThread())
            return;
        GoWrite::Update();
        for (auto it = Sessions.begin(); it != Sessions.end();)
        {
            Session& edit = (it++)->second;
            if (!edit.Preview)
                continue;
            Player* player = ObjectAccessor::FindConnectedPlayer(edit.Actor);
            if (!player || !Current(*player, edit) || !GoView::Visible(*player, edit.Original.Id))
                Cancel(edit, player);
        }
    }
}
