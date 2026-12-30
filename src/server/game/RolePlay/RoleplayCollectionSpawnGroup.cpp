#include "RoleplayCollectionSpawnGroup.h"
#include "Chat.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RBAC.h"
#include "RoleplayCollectionGoLock.h"
#include "RoleplayCollectionGroupMeta.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionSpawnRegistry.h"
#include "RoleplayCollectionSpawnRuntime.h"
#include "RoleplayCollectionSpawnWrite.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldDecorRender.h"
#include "RoleplayWorldModels.h"
#include "WorldSession.h"
#include <algorithm>
#include <unordered_set>

namespace RpsCollection::Spawn
{
    namespace
    {
        namespace Store = RpsWorldDecor::Store;
        using Row = Store::Record;
        constexpr size_t MaxParts = 129; // GobGroup root and up to 128 members

        bool Reject(std::string& error, char const* message)
        {
            error = message;
            return false;
        }

        bool Allowed(Player& player, bool exporting, std::string& error)
        {
            if (!IsWorldThread() || !GroupsEnabled())
                return Reject(error, "Обмен групп отключён. Проверьте SpawnGroups и журнал housing.");
            if (!CheckAction(player, exporting, error))
                return false;
            ConversionAccess const access = GroupPermissions(player);
            if (exporting)
                return access.ToGo || Reject(error, "Для создания группы GO нужны права 3010 и 3012.");
            return access.FromGo || Reject(error, "Для замены группы GO декором нужно право 3017.");
        }

        // Accept a selected child, but exchange exactly one complete tree.
        // On import its edges still identify every nested decor placement.
        bool Tree(uint64 selected, std::vector<uint64>& order)
        {
            std::unordered_set<uint64> seen;
            Row const* root = Store::Lookup(selected);
            while (root && root->ParentId)
            {
                if (!seen.insert(root->Id).second || seen.size() >= MaxParts)
                    return false;
                root = Store::Lookup(root->ParentId);
            }
            if (!root)
                return false;
            order.push_back(root->Id);
            seen.clear();
            seen.insert(root->Id);
            for (size_t i = 0; i < order.size(); ++i)
                for (uint64 child : Store::Children(order[i]))
                {
                    Row const* row = Store::Lookup(child);
                    if (!row || row->ParentId != order[i] || order.size() >= MaxParts || !seen.insert(child).second)
                        return false;
                    order.push_back(child);
                }
            return order.size() > 1 && seen.contains(selected);
        }

        // Called before any import is staged. A foreign or missing binding
        // must never turn an existing player's copy into a new service item.
        bool OrderSpawns(uint64 selected, std::vector<uint64>& ids)
        {
            std::unordered_set<uint64> distinct(ids.begin(), ids.end());
            if (ids.size() < 2 || ids.size() > MaxParts || distinct.size() != ids.size()
                || distinct.contains(0) || !distinct.contains(selected))
                return false;
            uint64 const root = PlacementId(ids.front());
            if (!root)
                return std::ranges::none_of(ids, Bound);
            std::vector<uint64> order;
            if (!Tree(root, order) || order.front() != root || order.size() != ids.size())
                return false;
            for (size_t i = 0; i < order.size(); ++i)
            {
                Row const* row = Store::Lookup(order[i]);
                if (!row || !distinct.erase(row->SpawnGuid) || PlacementId(row->SpawnGuid) != row->Id)
                    return false;
                ids[i] = row->SpawnGuid;
            }
            return true;
        }

        struct Operation
        {
            std::unique_ptr<GroupAdapter> Adapter;
            std::vector<uint64> Ids;
            std::vector<GroupMember> Members;
            ObjectGuid Actor;
            uint32 Account;
            std::string Name;
            size_t Locked = 0;
            bool Exporting;
            bool Reserved = false;
            bool Queued = false;

            Operation(Player& player, bool exporting, std::unique_ptr<GroupAdapter> adapter)
                : Adapter(std::move(adapter)), Actor(player.GetGUID()), Account(player.GetSession()->GetAccountId()),
                  Exporting(exporting) { }

            void Release()
            {
                if (Reserved)
                    Adapter->Release(Ids);
                for (size_t i = 0; i < Locked; ++i)
                    GoLock::Release(Ids[i]);
            }

            ~Operation()
            {
                // Once queued, the store owns the offers and the verification
                // callback releases the guards even if the actor went offline.
                if (Queued)
                    return;
                for (GroupMember const& part : Members)
                    if (!part.Row.Revision)
                        Store::Release(part.Row.Owner, part.Row.Id);
                Release();
            }

            bool Reserve(std::string& error)
            {
                Reserved = Adapter->Reserve(Ids, Exporting, Name, error);
                return Reserved;
            }

            void Append(CharacterDatabaseTransaction const& tx)
            {
                auto group = [&]() { return Adapter->Stage(tx, WorldSchema(), Account, Name, Ids, Members, Exporting); };
                if (!Exporting && !group())
                {
                    tx->Append("INSERT INTO rps_world_decor_guard(id) VALUES (1),(1)");
                    return;
                }
                for (GroupMember const& part : Members)
                {
                    // The single-spawn writer handles only the physical GO.
                    // Store checks and writes all graph edges in this same tx.
                    Row physical = part.Row;
                    physical.ParentId = 0;
                    if (Exporting)
                        AppendExport(tx, WorldSchema(), RoleplaySchema(), part.Guid, part.Entry, physical, part.Yaw);
                    else
                    {
                        AppendImport(tx, WorldSchema(), RoleplaySchema(), part.Guid, part.Entry,
                            physical, part.Yaw, part.RawSize, part.Row.Revision != 0);
                        GroupMeta::Append(tx, part.Row, part.Yaw, part.Row.ParentId ? std::string{} : Name);
                    }
                }
                if (Exporting && !group())
                    tx->Append("INSERT INTO rps_world_decor_guard(id) VALUES (1),(1)");
            }

            void Complete(bool applied, Row const& root)
            {
                std::string error;
                bool published = false;
                if (applied)
                {
                    if (Exporting)
                    {
                        std::vector<uint64> placements;
                        for (GroupMember const& part : Members)
                        {
                            Bind(part.Guid, part.Row);
                            placements.push_back(part.Row.Id);
                        }
                        RpsWorldDecor::Render::RefreshBatch(placements);
                        bool const spawned = PublishGroup(Members);
                        published = Adapter->Commit(Account, Name, Ids, true, error) && spawned;
                    }
                    else
                    {
                        published = Adapter->Commit(Account, Name, Ids, false, error);
                        published = WithdrawGroup(Members) && published;
                        for (GroupMember const& part : Members)
                        {
                            if (part.Row.Revision)
                                Unbind(part.Guid);
                            GroupMeta::Publish(part.Row, part.Yaw, part.Row.ParentId ? std::string{} : Name);
                        }
                    }
                    if (!published)
                        TC_LOG_ERROR("housing", "RPS group {} committed but runtime publication failed: {}", Ids.front(), error);
                }
                Release();
                TC_LOG_INFO("housing", "RPS group {} owner={} placement={} revision={} root={} count={} committed={} published={}",
                    Exporting ? "export" : "import", Actor, root.Id, root.Revision, Ids.front(), Ids.size(), applied, published);
                Player* actor = ObjectAccessor::FindConnectedPlayer(Actor);
                if (!actor || !actor->GetSession() || actor->GetSession()->PlayerLogout() || !actor->IsInWorld()
                    || actor->IsBeingTeleported())
                    return;
                ChatHandler chat(actor->GetSession());
                if (!applied)
                    chat.SendSysMessage("Обмен группы не подтверждён. Проверьте состав и дождитесь завершения правок.");
                else if (!published)
                    chat.SendSysMessage("Группа сохранена в БД, но не загружена в мир. Проверьте журнал housing перед повтором.");
                else
                {
                    if (RpsWorldDecor::Active(*actor) && actor->GetMapId() == root.Map)
                        RpsWorldDecor::RefreshStorage(*actor);
                    if (Exporting)
                    {
                        chat.PSendSysMessage("Создана группа GO из %u объектов. GUID корня %llu. Вернуть — .gdecor fromgo %llu group.",
                            uint32(Ids.size()), Ids.front(), Ids.front());
                        ShowWmoMenu(*actor, Ids.front(), root);
                    }
                    else
                        chat.PSendSysMessage("В декор переведено %u объектов. Корень ID %llu, ревизия %llu. Проверить — .gdecor info %llu.",
                            uint32(Ids.size()), root.Id, root.Revision, root.Id);
                }
            }
        };

        bool Queue(std::shared_ptr<Operation> const& op, std::string& error)
        {
            std::vector<Row> rows;
            rows.reserve(op->Members.size());
            for (GroupMember const& part : op->Members)
                rows.push_back(part.Row);
            op->Queued = Store::ExchangeSpawnGroup(std::move(rows),
                [op](CharacterDatabaseTransaction const& tx) { op->Append(tx); },
                [op](bool applied, Row const& root) { op->Complete(applied, root); });
            return op->Queued || Reject(error, "Обмен отклонён. Проверьте лимит, целостность группы и доступность всех моделей.");
        }
    }

    ConversionAccess GroupPermissions(Player const& player)
    {
        auto const* session = player.GetSession();
        auto const* permissions = session ? session->GetRBACData() : nullptr;
        if (!permissions)
            return {};
        return { permissions->HasPermission(rbac::RBAC_PERM_COMMAND_GOBJECT_GROUP_CREATE)
                && permissions->HasPermission(rbac::RBAC_PERM_COMMAND_GOBJECT_GROUP_ADD),
            permissions->HasPermission(rbac::RBAC_PERM_COMMAND_GOBJECT_GROUP_DELETE) };
    }

    bool ExportGroup(Player& player, uint64 id, uint64 revision, std::string& error, std::unique_ptr<GroupAdapter> adapter)
    {
        if (!adapter || !Allowed(player, true, error))
            return false;
        std::vector<uint64> order;
        if (!Tree(id, order))
            return Reject(error, "Выберите целую группу декора от 2 до 129 объектов.");
        auto op = std::make_shared<Operation>(player, true, std::move(adapter));
        op->Members.reserve(order.size());
        op->Ids.reserve(order.size());
        for (uint64 decor : order)
        {
            GroupMember member;
            if (!PrepareExport(player, decor, decor == id ? revision : Store::Lookup(decor)->Revision, true, member, error))
            {
                error = "Декор " + std::to_string(decor) + ". " + error;
                return false;
            }
            op->Ids.push_back(member.Guid);
            ++op->Locked;
            op->Members.push_back(member);
        }
        op->Name = GroupMeta::Name(op->Members.front().Row);
        if (op->Name.empty())
            op->Name = "Decor " + std::to_string(order.front());
        return op->Reserve(error) && Queue(op, error);
    }

    bool ImportGroup(Player& player, uint64 guid, uint64 expectedId, uint64 expectedRevision,
        std::string& error, std::unique_ptr<GroupAdapter> adapter)
    {
        if (!adapter || !Allowed(player, false, error))
            return false;
        auto op = std::make_shared<Operation>(player, false, std::move(adapter));
        if (!op->Adapter->Members(guid, op->Ids) || !OrderSpawns(guid, op->Ids))
            return Reject(error, "Нужна группа GO от 2 до 129 объектов с полным набором привязок или без них.");
        for (uint64 spawn : op->Ids)
        {
            if (!GoLock::Acquire(spawn))
                return Reject(error, "Участник группы занят. Дождитесь сохранения правок.");
            ++op->Locked;
        }
        if (!op->Reserve(error))
            return false;

        std::vector<uint32> models;
        op->Members.reserve(op->Ids.size());
        for (uint64 spawn : op->Ids)
        {
            GroupMember member;
            if (!PrepareImport(player, spawn, spawn == guid ? expectedId : 0, spawn == guid ? expectedRevision : 0,
                true, member, error))
            {
                error = "GO " + std::to_string(spawn) + ". " + error;
                return false;
            }
            if (!member.Row.Revision && !op->Members.empty())
                member.Row.ParentId = op->Members.front().Row.Id;
            if (RpsWorldDecor::Models::IsReserved(member.Row.Entry))
                models.push_back(member.Row.Entry);
            op->Members.push_back(member);
        }
        if (!Queue(op, error))
            return false;
        if (!models.empty())
        {
            std::ranges::sort(models);
            models.erase(std::unique(models.begin(), models.end()), models.end());
            RpsWorldDecor::Models::Send(*player.GetSession(), models);
        }
        return true;
    }
}
