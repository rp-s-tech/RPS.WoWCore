#include "RoleplayCollectionBlueprint.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "Map.h"
#include "Player.h"
#include "RoleplayCollectionBlueprintModels.h"
#include "RoleplayCollectionBlueprintStorage.h"
#include "RoleplayCollectionGoEdit.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayPhaseMgr.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldDecorLinks.h"
#include "WorldSession.h"
#include <utility>

namespace RpsCollection::Blueprint
{
    namespace Decor = RpsWorldDecor;
    namespace Store = Decor::Store;
    using Row = Store::Record;

    namespace
    {
        bool Fail(std::string& error, char const* message)
        {
            error = message;
            return false;
        }

        // Unique insert in the same transaction as the scene, links and owned
        // instances. A concurrent delete must not resurrect a removed layout.
        Store::Payment Receipt(Context scope, uint64 token, uint64 layout, uint32 count)
        {
            return [=](CharacterDatabaseTransaction const& tx)
            {
                if (layout)
                {
                    tx->PAppend("INSERT INTO rps_collection_blueprint_receipt(token,actor) "
                        "SELECT {},{} FROM rps_collection_blueprint WHERE blueprintId={} AND bnetAccountId={} "
                        "AND service={} AND partCount={} FOR UPDATE", token, scope.Actor, layout, scope.Bnet,
                        uint32(scope.Service), count);
                    Decor::Links::Guard(tx);
                }
                else
                    tx->PAppend("INSERT INTO rps_collection_blueprint_receipt(token,actor) VALUES ({},{})", token, scope.Actor);
            };
        }

        struct Reservations
        {
            uint64 Owner;
            std::vector<uint64> Ids;
            ~Reservations()
            {
                for (uint64 id : Ids)
                    Store::Release(Owner, id);
            }
        };
    }

    bool Enabled()
    {
        return StorageReady() && RpsCollection::Enabled() && Decor::EnabledForWorld() && Store::GroupingEnabled()
            && Store::Writable() && sConfigMgr->GetBoolDefault("Roleplay.GobBlueprint.Hierarchy.Enable",
            sConfigMgr->GetBoolDefault("Roleplay.GobBlueprint.V2.Enable", false, true), true)
            && sConfigMgr->GetBoolDefault("Roleplay.WorldDecor.Commands.Enable", true, true);
    }

    bool Resolve(Player& player, bool write, Context& out, std::string& error)
    {
        if (!Enabled())
            return Fail(error, "Шаблоны декора отключены или хранилище недоступно. Проверьте журнал housing.");
        WorldMode mode = ResolveWorldMode(player);
        auto const* session = player.GetSession();
        if (!session || !session->GetBattlenetAccountId() || (mode != WorldMode::Personal && mode != WorldMode::Service))
            return Fail(error, "Нет доступа к этой коллекции. Проверьте режим ГМ и привязку Battle.net.");
        if (!player.IsInWorld() || player.IsBeingTeleported() || player.GetInstanceId() || player.GetActivePropertyId()
            || !player.GetMap()->IsWorldMap() || player.GetMap()->GetDifficultyID() != DIFFICULTY_NONE
            || !Decor::Active(player) || !Decor::CanEdit(player, player.GetPosition()))
            return Fail(error, "Включите .worldsettings на своём участке открытого мира.");
        if (write && (Decor::Editing(player) || GoEdit::View(player)))
            return Fail(error, "Закройте редактор через /nnplot off и завершите правку GO через .gdecor endgo.");
        uint64 const actor = player.GetGUID().GetCounter();
        auto const scope = sRoleplayPhaseMgr.GetPlayerContext(actor, player.GetMapId());
        out = { actor, Decor::SessionId(player), scope.PhaseId, session->GetAccountId(), session->GetBattlenetAccountId(),
            player.GetMapId(), scope.LayerMask, mode == WorldMode::Service };
        return true;
    }

    BlueprintStock::Plan InventoryPlan(Player& player, std::vector<Part> const& parts, bool service)
    {
        std::vector<BlueprintStock::Need> needs;
        needs.reserve(parts.size());
        for (auto const& part : parts)
            needs.push_back({ part.Entry, part.Dyes });
        if (service)
            return BlueprintStock::Select(needs, {}, true);
        return BlueprintStock::Select(needs, Store::AccountStock(player), false);
    }

    bool Prepare(Player& player, Context const& scope, std::vector<Part> const& parts,
        std::vector<Row>& rows, std::string& error)
    {
        uint32 const used = scope.Service ? Store::ServiceCount(scope.Bnet, scope.Map)
            : Store::Count(scope.Bnet, scope.Account, scope.Map);
        if (used + parts.size() > Store::Limit())
            return Fail(error, "Установка всей группы превысит лимит предметов на этой карте.");
        if (!Materialize(parts, player.GetPositionX(), player.GetPositionY(), player.GetPositionZ(), player.GetOrientation(), rows))
            return Fail(error, "Проверьте геометрию шаблона и границы карты.");
        for (Row& row : rows)
        {
            Position const target(row.X, row.Y, row.Z);
            if (!target.IsPositionValid() || !Decor::CanEdit(player, target) || !player.GetMap()->IsGridLoaded(row.X, row.Y)
                || player.GetExactDist(row.X, row.Y, row.Z) > 100.f)
                return Fail(error, "Все предметы должны оказаться в загруженной части участка не дальше 100 м.");
            row.Owner = scope.Actor;
            row.GameAccountId = scope.Account;
            row.BnetAccountId = scope.Bnet;
            row.Phase = scope.Phase;
            row.Layers = scope.Layers;
            row.Map = scope.Map;
            row.Service = scope.Service;
        }
        return true;
    }

    bool Place(Player& player, Context const& scope, uint64 token, uint64 layout, std::vector<Part> const& parts,
        std::vector<uint64> const& keys, Store::Callback done, std::string& error)
    {
        Context now{};
        if (!Resolve(player, true, now, error) || now != scope || !token)
            return Fail(error, "Участок изменился. Повторите проверку.");
        std::vector<Row> rows;
        if (!CheckModels(parts, scope.Service, error) || !Prepare(player, scope, parts, rows, error))
            return false;
        auto const plan = InventoryPlan(player, parts, scope.Service);
        if (!plan || plan.Keys != keys || keys.size() != rows.size())
            return Fail(error, "Запас или цвета на складе изменились. Проверьте шаблон ещё раз.");

        Reservations reserved{ scope.Actor, {} };
        reserved.Ids.reserve(rows.size());
        for (size_t i = 0; i < rows.size(); ++i)
        {
            Row& row = rows[i];
            // Staff colors travel with the reservation. Personal colors must
            // always come from the selected, independently checked stock key.
            row.Id = Store::Offer(player, row.Entry, keys[i], scope.Service ? row.Dyes : Decor::Dyes::Slots{});
            if (!row.Id)
                return Fail(error, "Не удалось зарезервировать все экземпляры. Группа не установлена.");
            if (row.ParentId)
                row.ParentId = reserved.Ids[row.ParentId - 1];
            reserved.Ids.push_back(row.Id);
        }
        if (!Store::CreateGroup(std::move(rows), Receipt(scope, token, layout, uint32(parts.size())), std::move(done)))
            return Fail(error, "Установка отклонена. Проверьте лимит, склад и незавершённые правки.");
        reserved.Ids.clear(); // The store consumed all offers on enqueue.
        SendModels(player, parts);
        return true;
    }

    bool ReturnGroup(Player& player, Context const& scope, uint64 token, std::vector<Row> const& rows,
        Store::Callback done, std::string& error)
    {
        Context now{};
        if (!Resolve(player, true, now, error) || now != scope || !token || rows.empty()
            || rows.front().Owner != scope.Actor || rows.front().Service != scope.Service)
            return Fail(error, "Участок или владелец изменились. Повторите проверку.");
        return Store::RemoveGroup(rows, Receipt(scope, token, 0, uint32(rows.size())), std::move(done))
            || Fail(error, "Состав группы изменился или идёт сохранение. Уточните дерево и повторите.");
    }
}
