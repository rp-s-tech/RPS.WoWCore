#include "RoleplayCollectionSpawn.h"
#include "RoleplayCollectionSpawnGroup.h"
#include "RoleplayCollectionGroupMeta.h"
#include "Chat.h"
#include "Config.h"
#include "GameObject.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "RBAC.h"
#include "RoleplayCollectionGoEdit.h"
#include "RoleplayCollectionGoLock.h"
#include "RoleplayCollectionGoSource.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionSpawnRegistry.h"
#include "RoleplayCollectionSpawnRuntime.h"
#include "RoleplayCollectionSpawnWrite.h"
#include "RoleplayCollectionStaffPair.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayPhaseMgr.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldDecorRender.h"
#include "RoleplayWorldModels.h"
#include "WorldSession.h"
#include <cmath>

namespace RpsCollection::Spawn
{
    namespace
    {
        namespace Decor = RpsWorldDecor;
        namespace Store = Decor::Store;
        using Row = Store::Record;

        bool Refuse(std::string& error, char const* message)
        {
            error = message;
            return false;
        }

        bool BridgeEnabled()
        {
            return IsWorldThread() && Enabled() && PermanentGoEnabled()
                && sConfigMgr->GetBoolDefault("Roleplay.WorldDecor.Commands.Enable", true, true)
                && Decor::EnabledForWorld() && Store::Writable();
        }

        ConversionAccess SpawnPermissions(Player const& player)
        {
            WorldSession const* session = player.GetSession();
            auto const* permissions = session ? session->GetRBACData() : nullptr;
            if (!permissions || session->GetSecurity() < SEC_GAMEMASTER || permissions->GetSecurityLevel() < SEC_GAMEMASTER
                || !CanConvert(player))
                return {};
            return { ConversionEnabled() && permissions->HasPermission(rbac::RBAC_PERM_COMMAND_GOBJECT_ADD),
                permissions->HasPermission(rbac::RBAC_PERM_COMMAND_GOBJECT_DELETE) };
        }

        bool LibraryAllowed(Player const& player)
        {
            return ResolveWorldMode(player) != WorldMode::Service || CanEditPermanentGo(player);
        }

        bool Check(Player& player, bool toGo, std::string& error)
        {
            error.clear();
            if (!BridgeEnabled())
                return Refuse(error, "Обмен постоянных GO отключён. Проверьте SpawnBridge и журнал housing.");
            if (toGo && !ConversionEnabled())
                return Refuse(error, "Создание постоянных GO из декора отключено.");
            ConversionAccess const access = SpawnPermissions(player);
            if (!(toGo ? access.ToGo : access.FromGo))
                return Refuse(error, toGo
                    ? "Нужны уровень ГМ от 2, право 3115 и доступ к .gobject add."
                    : "Нужны уровень ГМ от 2, право 3115 и доступ к .gobject delete.");
            if (!LibraryAllowed(player))
                return Refuse(error, "Для служебной библиотеки нужны .gm on и права 3114 и 3116.");
            if (!player.IsInWorld() || player.IsBeingTeleported() || player.GetInstanceId() || player.GetActivePropertyId()
                || !player.GetMap()->IsWorldMap() || player.GetMap()->GetDifficultyID() != DIFFICULTY_NONE
                || !Decor::Active(player) || !Decor::CanEdit(player, player.GetPosition()))
                return Refuse(error, "Включите .worldsettings на своём участке открытого мира рядом с объектом.");
            if (Decor::Editing(player) || GoEdit::View(player))
                return Refuse(error, "Закройте редактор через /nnplot off и завершите правку GO через .gdecor endgo.");
            return player.GetSession()->CheckHousingDecorThrottle() || Refuse(error, "Повторите через секунду.");
        }

        // All early exits release the reservation. A queued write transfers
        // responsibility to the verification callback, even across logout.
        struct Reservation
        {
            uint64 Guid;
            bool Queued = false;
            ~Reservation() { if (!Queued) GoLock::Release(Guid); }
        };

        Store::Callback Completion(Player const& player, uint64 guid, uint32 entry, float yaw, bool exporting)
        {
            return [actor = player.GetGUID(), guid, entry, yaw, exporting](bool applied, Row const& row)
            {
                if (applied)
                {
                    if (exporting)
                    {
                        Bind(guid, row);
                        Decor::Render::Refresh(row.Id);
                        PublishSpawn(guid, entry, row, yaw);
                    }
                    else
                    {
                        WithdrawSpawn(guid, row.Map);
                        Unbind(guid);
                        Decor::Render::Refresh(row.Id);
                    }
                }
                GoLock::Release(guid);
                TC_LOG_INFO("housing", "RPS spawn bridge: {} owner={} placement={} revision={} spawn={} go={} committed={}",
                    exporting ? "export" : "import", actor, row.Id, row.Revision, guid, entry, applied);

                Player* current = ObjectAccessor::FindConnectedPlayer(actor);
                if (!current || !current->GetSession() || current->GetSession()->PlayerLogout() || !current->IsInWorld()
                    || current->IsBeingTeleported())
                    return;
                ChatHandler chat(current->GetSession());
                if (!applied)
                {
                    chat.SendSysMessage("Обмен не подтверждён. Дождитесь сохранения объекта и проверьте его перед повтором.");
                    return;
                }
                if (Decor::Active(*current) && current->GetMapId() == row.Map)
                    Decor::RefreshStorage(*current);
                if (exporting)
                {
                    chat.PSendSysMessage("Декор %llu стал постоянным GO. GUID спавна %llu, entry %u.", row.Id, guid, entry);
                    ShowWmoMenu(*current, guid, row);
                }
                else
                    chat.PSendSysMessage("GO %llu переведён в декор ID %llu, ревизия %llu. Проверить — .gdecor info %llu.",
                        guid, row.Id, row.Revision, row.Id);
            };
        }
    }

    ConversionAccess GetGroupAccess(Player const& player)
    {
        if (!IsWorldThread() || !GroupsEnabled())
            return {};
        ConversionAccess const spawn = SpawnPermissions(player);
        if ((!spawn.ToGo && !spawn.FromGo) || !BridgeEnabled() || !LibraryAllowed(player))
            return {};
        ConversionAccess const group = GroupPermissions(player);
        return { spawn.ToGo && group.ToGo, spawn.FromGo && group.FromGo };
    }

    bool CheckAction(Player& player, bool toGo, std::string& error)
    {
        return Check(player, toGo, error);
    }

    bool PrepareExport(Player& player, uint64 id, uint64 revision, bool grouped, GroupMember& out, std::string& error)
    {
        auto const* old = Store::Lookup(id);
        if (!old || old->SpawnGuid || old->GameObjectEntry || old->Unmanaged || !Store::CanUsePlacement(player, *old)
            || old->Map != player.GetMapId() || !Decor::Render::VisibleTo(player, *old))
            return Refuse(error, "Выберите свой видимый декор текущего режима.");
        if (!revision || old->Revision != revision || Store::Pending(id))
            return Refuse(error, "Дождитесь сохранения и проверьте ревизию через .gdecor info.");
        if (!grouped && (old->ParentId || !Store::Children(id).empty()))
            return Refuse(error, "У предмета есть связи. Для обмена всей группы добавьте group после ревизии.");
        auto const scope = sRoleplayPhaseMgr.GetPlayerContext(old->Owner, old->Map);
        if (scope.PhaseId != old->Phase || scope.LayerMask != old->Layers
            || !Decor::CanEdit(player, Position(old->X, old->Y, old->Z))
            || player.GetExactDist(old->X, old->Y, old->Z) > 100.f || !player.GetMap()->IsGridLoaded(old->X, old->Y))
            return Refuse(error, "Подойдите к предмету в его фазе и слоях.");
        Row next = *old;
        if (!World::PrepareConversion(next, true))
            return Refuse(error, "Нужна однозначная разрешённая модель GO и масштаб от 0,1 до 3.");
        float yaw = GroupMeta::Facing(next);
        if (!std::isfinite(yaw))
            return Refuse(error, "Некорректный поворот декора.");
        uint64 const guid = sObjectMgr->GenerateGameObjectSpawnId();
        if (!guid || Bound(guid) || sObjectMgr->GetGameObjectData(guid) || !GoLock::Acquire(guid))
            return Refuse(error, "Не удалось зарезервировать GUID спавна.");
        next.SpawnGuid = guid;
        out = { next, guid, next.GameObjectEntry, yaw, next.Scale };
        return true;
    }

    bool Export(Player& player, uint64 id, uint64 revision, std::string& error)
    {
        GroupMember part;
        if (!CheckAction(player, true, error) || !PrepareExport(player, id, revision, false, part, error))
            return false;
        Reservation hold{ part.Guid };
        Row const& next = part.Row;
        float const yaw = part.Yaw;
        hold.Queued = Store::ExchangeSpawn(next, [next, yaw](CharacterDatabaseTransaction const& tx)
        {
            AppendExport(tx, WorldSchema(), RoleplaySchema(), next.SpawnGuid, next.GameObjectEntry, next, yaw);
        }, Completion(player, part.Guid, next.GameObjectEntry, yaw, true));
        return hold.Queued || Refuse(error, "Установка GO отклонена. Проверьте ID, текущий участок, права и состояние предмета.");
    }

    bool PrepareImport(Player& player, uint64 guid, uint64 expectedId, uint64 expectedRevision, bool grouped,
        GroupMember& out, std::string& error)
    {
        if (sRoleplayPhaseMgr.HasPendingGameObjectLayer(guid))
            return Refuse(error, "Дождитесь сохранения слоёв объекта.");
        uint64 const id = PlacementId(guid);
        auto const* old = id ? Store::Lookup(id) : nullptr;
        if ((expectedId || expectedRevision) && (!old || expectedId != id || !expectedRevision || old->Revision != expectedRevision))
            return Refuse(error, "Привязка или ревизия изменилась. Проверьте .gobject target и .gdecor info.");
        if (id && (!old || old->SpawnGuid != guid || !old->GameObjectEntry || Store::Pending(id)
            || (!grouped && (old->ParentId || !Store::Children(id).empty())) || !Store::CanUsePlacement(player, *old)))
            return Refuse(error, "Проверьте владельца и режим исходной вещи. Личная вещь требует .gm off, служебная — .gm on.");
        if (!id && ResolveWorldMode(player) != WorldMode::Service)
            return Refuse(error, "Обычный GO можно перевести только в служебный декор. Включите .gm on.");
        Row next;
        GameObject* source = GoSource::ResolveImport(player, guid, next, error, old ? old->Entry : 0, grouped);
        if (!source)
            return false;
        auto const* data = source->GetGameObjectData();
        if (!data || player.GetExactDist(next.X, next.Y, next.Z) > 100.f || !Decor::Render::Supports(next.Entry))
            return Refuse(error, "Подойдите к объекту. Для обмена нужна доступная модель декора.");
        uint32 const entry = next.GameObjectEntry;
        if (old)
        {
            if (old->GameObjectEntry != entry || old->Entry != next.Entry || old->Owner != next.Owner
                || old->Map != next.Map || old->Phase != next.Phase || old->Layers != next.Layers || old->Service != next.Service)
                return Refuse(error, "Спавн не соответствует исходному декору. Проверьте владельца, фазу и слои.");
            next.Id = id;
            next.Revision = old->Revision;
            next.ParentId = old->ParentId;
        }
        else
        {
            if (!next.Service || !Store::HasCapacity(next.BnetAccountId, next.GameAccountId, next.Map, true))
                return Refuse(error, "Проверьте служебный режим и лимит на этой карте.");
            // A standalone import removes the original spawn. Verify the same
            // template can be exported before reserving a new placement.
            if (!Decor::Models::Enabled() || !World::FindStaffPair(next.Entry, entry, 0).Enabled)
                return Refuse(error, "Нет однозначной обратной пары для этого шаблона. GO сохранён. Для правки используйте .gdecor editgo.");
            next.Id = Store::Offer(player, next.Entry, 0);
            if (!next.Id)
                return Refuse(error, "Модель недоступна на этом участке. GO сохранён.");
        }
        next.SpawnGuid = 0;
        if (!id)
            next.GameObjectEntry = next.GameObjectPairVersion = 0;
        out = { next, guid, entry, data->spawnPoint.GetOrientation(), data->size };
        return true;
    }

    bool Import(Player& player, uint64 guid, std::string& error, uint64 expectedId, uint64 expectedRevision)
    {
        if (!CheckAction(player, false, error))
            return false;
        if (!guid || !GoLock::Acquire(guid))
            return Refuse(error, "Укажите свободный GUID спавна из .gobject target.");
        Reservation hold{ guid };
        GroupMember part;
        if (!PrepareImport(player, guid, expectedId, expectedRevision, false, part, error))
            return false;
        Row const& next = part.Row;
        if (Decor::Models::IsReserved(next.Entry))
            Decor::Models::Send(*player.GetSession(), std::span<uint32 const>(&next.Entry, 1));
        hold.Queued = Store::ExchangeSpawn(next,
            [part](CharacterDatabaseTransaction const& tx)
            {
                AppendImport(tx, WorldSchema(), RoleplaySchema(), part.Guid, part.Entry, part.Row, part.Yaw, part.RawSize, part.Row.Revision != 0);
            }, Completion(player, guid, part.Entry, 0.f, false));
        if (!hold.Queued && !next.Revision)
            Store::Release(next.Owner, next.Id);
        return hold.Queued || Refuse(error, "Перевод в декор отклонён. Проверьте права, модель и доступность участка.");
    }
}
