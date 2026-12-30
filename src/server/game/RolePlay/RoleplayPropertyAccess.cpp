#include "RoleplayPropertyAccessPolicy.h"
#include "RoleplayProperty.h"
#include "RoleplayPropertyStore.h"
#include "CharacterCache.h"
#include "GameTime.h"
#include "Group.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "RBAC.h"
#include "StringConvert.h"
#include "WorldSession.h"
#include <utility>

namespace RpsProperty::Market
{
namespace
{
    uint64 Now() { return uint64(GameTime::GetGameTime()); }

    bool AccessAvailable(Unit const& unit)
    {
        return Enabled() && AccessPolicy::Available(unit, InteriorsEnabled(),
            unit.Status == Owned && RpsProperty::IsClosing(unit.PropertyId));
    }

    bool HasPropertyPermission(Player const& player, uint32 permission)
    {
        // A missing RBAC cache must not trigger a synchronous auth query during a visit check.
        rbac::RBACData const* permissions = player.GetSession()->GetRBACData();
        return permissions && permissions->HasPermission(permission);
    }

    bool CanManage(Player const& player, Unit const& unit)
    {
        return AccessPolicy::CanManage(unit, player.GetGUID().GetCounter(),
            unit.Status == Public && HasPropertyPermission(player, rbac::RBAC_PERM_RPS_PROPERTY_ROUTES));
    }

    // WORLD only. A party needs a connected owner. Guild membership, in contrast,
    // is kept current in CharacterCache even when the owner is offline.
    std::string_view Check(Player const& player, Unit const& unit, bool allowStaff = true)
    {
        if (!AccessAvailable(unit) || !player.GetSession())
            return {};

        AccessPolicy::Viewer viewer{ player.GetGUID().GetCounter() };
        uint64 now = Now();
        if (auto reason = AccessPolicy::Reason(unit, viewer, now); !reason.empty())
            return reason;

        if (unit.Status == Owned && unit.Owner && (unit.Access & (AccessPolicy::GroupOrRaid | AccessPolicy::GuildMembers)))
        {
            ObjectGuid ownerGuid = ObjectGuid::Create<HighGuid::Player>(unit.Owner);
            Player const* owner = ObjectAccessor::FindConnectedPlayer(ownerGuid);
            if ((unit.Access & AccessPolicy::GroupOrRaid) && owner && owner->GetSession() && !owner->GetSession()->PlayerLogout())
                if (Group const* group = player.GetGroup(); group && group == owner->GetGroup())
                    viewer.SameGroup = group->IsMember(player.GetGUID()) && group->IsMember(ownerGuid);
            if ((unit.Access & AccessPolicy::GuildMembers) && player.GetGuildId())
            {
                ObjectGuid::LowType guild = owner ? owner->GetGuildId() : sCharacterCache->GetCharacterGuildIdByGuid(ownerGuid);
                viewer.SameGuild = player.GetGuildId() == guild;
            }
        }

        viewer.StaffVisit = allowStaff && HasPropertyPermission(player, rbac::RBAC_PERM_RPS_PROPERTY_VISIT);
        return AccessPolicy::Reason(unit, viewer, now);
    }

    Response Describe(Unit const& unit, std::string message = {})
    {
        uint64 now = Now();
        Response response;
        response.Data = {
            { "unitId", std::to_string(unit.Id) }, { "revision", std::to_string(unit.Revision) },
            { "generation", std::to_string(unit.Generation) }, { "server", unit.Status == Public ? "1" : "0" },
            { "owner", std::to_string(unit.Owner) }, { "mask", std::to_string(unit.Access) },
            { "paidUntil", std::to_string(unit.PaidUntil) }, { "contract", std::to_string(unit.Contract) },
            { "message", std::move(message) },
            { "maxKeys", std::to_string(AccessPolicy::MaxKeys) }
        };
        for (auto const& [id, expiry] : unit.Keys)
        {
            if (expiry && expiry <= now)
                continue;
            CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(ObjectGuid::Create<HighGuid::Player>(id));
            std::string name = entry && !entry->IsDeleted ? entry->Name : "Персонаж № " + std::to_string(id);
            response.Rows.push_back({ { "guid", std::to_string(id) }, { "name", std::move(name) },
                { "expires", std::to_string(expiry) } });
        }
        return response;
    }

    std::string RevokeMessage(Unit const& unit, uint64 guest)
    {
        if (AccessPolicy::Expired(unit, Now()))
            return "Ключ отозван. Вход приостановлен до продления дома.";
        if ((unit.Status == Public && unit.Access == 0) || (unit.Access & AccessPolicy::Everyone))
            return "Ключ отозван. Вход по-прежнему открыт для всех.";
        if (unit.Access & (AccessPolicy::GroupOrRaid | AccessPolicy::GuildMembers))
        {
            ObjectGuid guestGuid = ObjectGuid::Create<HighGuid::Player>(guest);
            if (Player* player = ObjectAccessor::FindConnectedPlayer(guestGuid))
            {
                std::string_view reason = Check(*player, unit);
                if (reason == "party")
                    return "Ключ отозван. Гость по-прежнему может войти в составе вашей группы или рейда.";
                if (reason == "guild")
                    return "Ключ отозван. Гость по-прежнему может войти как согильдиец.";
            }
            else if (unit.Access & AccessPolicy::GuildMembers)
            {
                ObjectGuid::LowType guild = sCharacterCache->GetCharacterGuildIdByGuid(guestGuid);
                if (guild && guild == sCharacterCache->GetCharacterGuildIdByGuid(ObjectGuid::Create<HighGuid::Player>(unit.Owner)))
                    return "Ключ отозван. Гость по-прежнему может войти как согильдиец.";
            }
        }
        return "Ключ отозван.";
    }
}

bool CanEnter(Player const& player, Unit const& unit, bool allowStaff)
{
    return !Check(player, unit, allowStaff).empty();
}

std::string AccessReason(Player const& player, Unit const& unit)
{
    return std::string(Check(player, unit));
}

void AccessRequest(Player& player, Request const& request, Unit const& unit)
{
    auto reject = [&](char const* error) { Reply(player, request, {}, error); };
    if (!player.GetSession() || request.UnitId != unit.Id || !CanManage(player, unit))
        return reject("Нет прав на управление доступом.");
    if (!AccessAvailable(unit))
        return reject("Управление доступом к этому дому сейчас недоступно.");
    if (request.Op == "access")
        return Reply(player, request, Describe(unit));
    if (Store::Busy(unit.Id))
        return reject("Дождитесь сохранения изменений дома.");

    auto revision = request.Args.find("revision");
    if (revision == request.Args.end() || Trinity::StringTo<uint32>(revision->second) != unit.Revision)
        return reject("Данные дома изменились. Откройте доступ заново.");

    uint64 now = Now();
    if (AccessPolicy::Expired(unit, now) && request.Op != "revoke")
        return reject("Сначала продлите содержание дома.");

    Unit updated = unit;
    std::erase_if(updated.Keys, [now](auto const& pair) { return pair.second && pair.second <= now; });
    std::string action;
    uint64 guest = 0;
    if (request.Op == "rules")
    {
        auto mask = request.Args.find("mask");
        if (mask == request.Args.end())
            return reject("Укажите правила входа.");
        auto value = Trinity::StringTo<uint32>(mask->second);
        if (!value || !AccessPolicy::ValidMask(unit.Status, *value))
            return reject("Недопустимое сочетание прав доступа.");
        if (unit.Access == *value)
            return Reply(player, request, Describe(unit, "Правила доступа уже действуют."));
        updated.Access = *value;
        action = "rules:" + std::to_string(*value);
    }
    else if (request.Op == "grant")
    {
        auto target = request.Args.find("name");
        if (target == request.Args.end() || target->second.empty() || target->second.size() > 64)
            return reject("Введите имя персонажа.");
        std::string name = target->second;
        if (!normalizePlayerName(name))
            return reject("Некорректное имя персонажа.");
        CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByName(name);
        if (!entry || entry->IsDeleted || !entry->AccountId || entry->Guid.IsEmpty())
            return reject("Персонаж не найден.");
        guest = entry->Guid.GetCounter();
        if (guest == unit.Owner)
            return reject("Владельцу не требуется ключ.");
        if (updated.Keys.contains(guest))
            return reject("У персонажа уже есть действующий ключ.");
        if (updated.Keys.size() >= AccessPolicy::MaxKeys)
            return reject("Достигнут предел ключей. Отзовите один из выданных ключей.");
        uint64 expires = 0;
        if (auto it = request.Args.find("days"); it != request.Args.end())
        {
            auto days = Trinity::StringTo<uint16>(it->second);
            if (!days)
                return reject("Укажите срок в целых днях или 0 для бессрочного ключа.");
            if (*days)
                expires = now + uint64(*days) * 86400;
        }
        updated.Keys.emplace(guest, expires);
        action = "grant:" + std::to_string(guest) + ":" + std::to_string(expires);
    }
    else if (request.Op == "revoke")
    {
        auto id = request.Args.find("guid");
        if (id != request.Args.end())
            guest = Trinity::StringTo<uint64>(id->second).value_or(0);
        if (!guest || !updated.Keys.erase(guest))
            return reject("Действующий ключ не найден.");
        action = "revoke:" + std::to_string(guest);
    }
    else
        return reject("Неизвестное действие с доступом.");

    ObjectGuid actor = player.GetGUID();
    Store::Save(std::move(updated), actor.GetCounter(), std::move(action),
        [request, actor, account = player.GetSession()->GetAccountId(), generation = unit.Generation, guest](bool ok)
    {
        Player* current = ObjectAccessor::FindConnectedPlayer(actor);
        if (!current || !current->GetSession() || current->GetSession()->GetAccountId() != account)
            return;
        Unit const* saved = Store::Get(request.UnitId);
        if (!ok || !saved || !AccessAvailable(*saved) || saved->Generation != generation || !CanManage(*current, *saved))
            return Reply(*current, request, {}, "Не удалось подтвердить изменение доступа. Обновите карточку дома.");
        std::string message = request.Op == "revoke" ? RevokeMessage(*saved, guest) :
            request.Op == "grant" ? "Ключ выдан." : "Правила доступа сохранены.";
        Reply(*current, request, Describe(*saved, std::move(message)));
    });
}
}
