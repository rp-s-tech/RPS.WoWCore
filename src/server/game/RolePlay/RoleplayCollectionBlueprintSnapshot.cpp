#include "RoleplayCollectionBlueprintSnapshot.h"
#include "Map.h"
#include "Player.h"
#include "RoleplayCollectionGoEdit.h"
#include "RoleplayCollectionGoLock.h"
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionSpawnRegistry.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayPhaseMgr.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldDecorGraph.h"
#include "RoleplayWorldDecorRender.h"
#include "WorldSession.h"
#include <algorithm>
#include <unordered_set>
#include <utility>

namespace RpsCollection::Blueprint
{
    namespace
    {
        namespace Decor = RpsWorldDecor;
        namespace Store = Decor::Store;
        using Row = Store::Record;
        constexpr size_t MaxParts = 128; // Physical root included in GobBlueprint.

        bool Reject(std::string& error, char const* message)
        {
            error = message;
            return false;
        }

        bool CheckPart(Player& player, Row const& row, bool linkedGo, std::string& error)
        {
            WorldSession const* session = player.GetSession();
            if (!row.Id || !row.Revision || row.Unmanaged || row.Owner != player.GetGUID().GetCounter()
                || row.Map != player.GetMapId() || row.GameAccountId != session->GetAccountId()
                || row.BnetAccountId != session->GetBattlenetAccountId() || !Store::CanUsePlacement(player, row))
                return Reject(error, "Все предметы должны принадлежать этому персонажу и текущей коллекции.");

            auto const& inventory = World::Inventory();
            auto const* item = inventory.AtObject(row.Id);
            if (!item || item->Status != State::Placed || !item->Placed || item->Placed->Object != row.Id
                || item->Colors != row.Dyes
                || item->Kind != (linkedGo ? Form::GameObject : Form::Decor)
                || bool(row.SpawnGuid) != linkedGo || bool(row.GameObjectEntry) != linkedGo
                || bool(row.GameObjectPairVersion) != linkedGo)
                return Reject(error, "Состав группы не совпадает с записями коллекции.");
            if (Store::Pending(row.Id) || inventory.Pending(item->Key))
                return Reject(error, "Дождитесь сохранения всех предметов группы.");

            // A linked GobGroup may have moved away from its original plot.
            // Its visibility and range must be checked at the current GO poses.
            if (linkedGo)
            {
                if (Spawn::PlacementId(row.SpawnGuid) != row.Id || GoLock::Busy(row.SpawnGuid)
                    || sRoleplayPhaseMgr.HasPendingGameObjectLayer(row.SpawnGuid))
                    return Reject(error, "Проверьте привязки GO и дождитесь завершения правок группы.");
            }
            else if (!Decor::CanEdit(player, Position(row.X, row.Y, row.Z))
                || player.GetExactDist(row.X, row.Y, row.Z) > 100.f || !player.GetMap()->IsGridLoaded(row.X, row.Y)
                || !Decor::Render::VisibleTo(player, row))
                return Reject(error, "Все предметы должны быть видимы на вашем участке в пределах 100 м.");
            return true;
        }
    }

    bool Snapshot(Player& player, uint64 selected, bool linkedGo, std::vector<Row>& rows, std::string& error)
    {
        rows.clear();
        error.clear();
        if (!IsWorldThread() || !RpsCollection::Enabled() || !Store::Writable() || !Store::GroupingEnabled()
            || (linkedGo && !Spawn::GroupsEnabled()))
            return Reject(error, "Группы единой коллекции сейчас недоступны.");
        WorldMode const mode = ResolveWorldMode(player);
        if (!player.IsInWorld() || !player.FindMap() || (mode != WorldMode::Service && mode != WorldMode::Personal)
            || !Decor::Active(player) || !Decor::CanEdit(player, player.GetPosition()) || GoEdit::View(player))
            return Reject(error, "Завершите правку GO и включите .worldsettings на своём участке.");

        std::unordered_set<uint64> seen;
        Row const* root = Store::Lookup(selected);
        while (root && root->ParentId)
        {
            if (!seen.insert(root->Id).second || seen.size() >= MaxParts)
                return Reject(error, "В цепочке опор есть цикл или превышен лимит 128 предметов.");
            root = Store::Lookup(root->ParentId);
        }
        if (!root || Store::Attachment(root->Id))
            return Reject(error, "Не найдена корневая опора группы.");
        auto const context = sRoleplayPhaseMgr.GetPlayerContext(player.GetGUID().GetCounter(), player.GetMapId());
        if (root->Phase != context.PhaseId || root->Layers != context.LayerMask || !context.LayerMask)
            return Reject(error, "Перейдите в фазу и слои группы.");
        if (!CheckPart(player, *root, linkedGo, error))
            return false;

        // Build privately so no failure exposes a partial subtree. Stable
        // siblings make repeated snapshots assign the same member indices.
        std::vector<Row> snapshot{ *root };
        seen.clear();
        seen.insert(root->Id);
        for (size_t i = 0; i < snapshot.size(); ++i)
        {
            auto children = Store::Children(snapshot[i].Id);
            if (children.size() > MaxParts - snapshot.size())
                return Reject(error, "Для шаблона допускается до 128 предметов вместе с опорой.");
            std::sort(children.begin(), children.end());
            for (uint64 id : children)
            {
                Row const* child = Store::Lookup(id);
                auto const* edge = Store::Attachment(id);
                if (!child || child->Id != id || !seen.insert(id).second || child->ParentId != snapshot[i].Id
                    || child->Service != root->Service || !edge || !Decor::Graph::Matches(snapshot[i], *child, *edge))
                    return Reject(error, "Связи группы повреждены или изменились. Проверьте состав и опоры.");
                if (!CheckPart(player, *child, linkedGo, error))
                    return false;
                snapshot.push_back(*child);
            }
        }
        if (snapshot.size() < 2 || !seen.contains(selected))
            return Reject(error, "Выберите участника целой группы из 2–128 предметов.");
        rows = std::move(snapshot);
        return true;
    }
}
