#include "RoleplayCollectionGuest.h"
#include "AsyncCallbackProcessor.h"
#include "Chat.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RoleplayCollectionGrantWrite.h"
#include "RoleplayCollectionGuestAccess.h"
#include "RoleplayCollectionGuestEditor.h"
#include "RoleplayCollectionHome.h"
#include "RoleplayCollectionHomeAccess.h"
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayProperty.h"
#include "StringFormat.h"
#include "WorldSession.h"
#include <set>

namespace RpsCollection::Guest
{
    namespace
    {
        constexpr uint32 PageSize = 15;
        QueryCallbackProcessor Reads;
        std::set<ObjectGuid> Reading;

        bool Refuse(std::string& error, char const* message)
        {
            error = message;
            return false;
        }

        bool Access(Player& player, bool guest, Scope& location, std::string& error)
        {
            if (!IsWorldThread() || !GuestMoveEnabled() || !RpsWorldDecor::Store::Writable())
                return Refuse(error, "Разрешения на перемещение мебели сейчас недоступны.");
            if (guest)
                return GuestAccess::Resolve(player, location, error) != nullptr;

            if (!HomeAccess::Resolve(player, location, error))
                return false;
            if (!location.UnitId || !location.Generation)
                return Refuse(error, "Для разрешений нужен личный дом с действующим договором.");
            if (Home::Pending(location.Scene))
                return Refuse(error, "Дом сохраняется. Повторите действие через несколько секунд.");
            return true;
        }

        // Do not deliver a private list, or execute a delayed move, after a
        // change of login, instance, address, contract or admission rights.
        auto Visitor(Player& player, Scope location, bool guest)
        {
            return [guid = player.GetGUID(), login = player.GetWeakPtr(), instance = player.GetInstanceId(),
                location, guest]() -> Player*
            {
                Player* current = ObjectAccessor::FindConnectedPlayer(guid);
                Scope actual;
                std::string error;
                if (!current || login.lock().get() != current || current->GetInstanceId() != instance
                    || !Access(*current, guest, actual, error) || actual != location)
                    return nullptr;
                return current;
            };
        }

        void Reply(Player& player, std::string const& message)
        {
            ChatHandler(player.GetSession()).SendSysMessage(message);
        }

        Item const* Placed(uint64 key, Scope const& location)
        {
            auto const& inventory = World::Inventory();
            Item const* item = inventory.Find(key);
            if (!item || !item->Placed || item->Placed->Location != location || item->Kind != Form::Decor
                || (item->Source != Origin::Personal && item->Source != Origin::Legacy)
                || inventory.Pending(key) || !Home::Managed(location.Scene, item->Placed->Object))
                return nullptr;
            return item;
        }

        bool Edit(Player& owner, uint64 key, uint64 recipient, uint32 minutes, bool revoke, std::string& error)
        {
            Scope location;
            if (!Access(owner, false, location, error))
                return false;
            if (!recipient || (!revoke && (!minutes || minutes > 10080)))
                return Refuse(error, "Укажите GUID гостя и срок от 1 до 10080 минут.");
            if (!owner.GetSession()->CheckHousingDecorThrottle())
                return Refuse(error, "Слишком много действий с декором. Повторите чуть позже.");

            Actor actor;
            actor.Character = owner.GetGUID().GetCounter();
            actor.Account = owner.GetSession()->GetBattlenetAccountId();
            actor.CanGrantHouseMove = actor.CanBuild = true;
            auto const* item = Placed(key, location);
            if (!item || item->Account != actor.Account || actor.Character != item->Placed->Placer)
                return Refuse(error, "Выберите свою установленную вещь из .rps home items.");
            if (!revoke && !GuestAccess::Recipient(owner, recipient, location, error))
                return false;

            Request request;
            request.Op = revoke ? Action::RevokeMove : Action::GrantMove;
            request.ExpectedRevision = item->Revision;
            request.Location = location;
            request.Now = GameTime::GetGameTime();
            request.GrantUntil = revoke ? 0 : request.Now + uint64(minutes) * 60;
            request.ScopeAllowed = true;
            request.ValidRecipient = !revoke;
            request.Recipient = recipient;
            Change const plan = Plan(actor, *item, request);
            if (!plan || (revoke ? plan.Revoke != recipient : !plan.AllowMove))
                return Refuse(error, "Нельзя изменить разрешение на эту вещь.");

            // Keep the address and its placement fixed until the grant receipt
            // has been checked. The grant has a revision separate from the item.
            uint64 const property = location.Scene, object = item->Placed->Object;
            auto ticket = RpsProperty::TrackWrite(property);
            if (ticket.use_count() != 1 || !Home::ReserveGrant(property, object))
                return Refuse(error, "Дом сохраняется. Повторите действие через несколько секунд.");
            auto done = [ticket, property, object, key, recipient, minutes, revoke, check = Visitor(owner, location, false)](bool ok)
            {
                Home::FinishGrant(property, object);
                // A failed confirmation can mean a later grant superseded this
                // one. Invalidate the guest view even if the owner logged out.
                if (GuestEditorEnabled())
                    GuestEditor::Changed(ObjectGuid::Create<HighGuid::Player>(recipient), property);
                if (Player* current = check())
                {
                    if (!ok)
                        Reply(*current, "Не удалось изменить разрешение. Проверьте .rps home moves.");
                    else if (revoke)
                        Reply(*current, Trinity::StringFormat("У гостя {} отозвано право перемещать вещь {}.", recipient, key));
                    else
                        Reply(*current, Trinity::StringFormat("Гость {} может перемещать вещь {} в течение {} мин.", recipient, key, minutes));
                }
            };
            if (GrantWrite::Start(*item, actor.Character, recipient, request.GrantUntil, revoke, std::move(done)))
                return true;
            Home::FinishGrant(property, object);
            return Refuse(error, "Не удалось начать запись разрешения.");
        }

        std::string Active(Scope const& location)
        {
            return Trinity::StringFormat("g.scopeType=1 AND g.scopeId={} AND g.unitId={} AND g.generation={} "
                "AND g.actions=1 AND (g.expiresAt=0 OR g.expiresAt>UNIX_TIMESTAMP())",
                location.Scene, location.UnitId, location.Generation);
        }

        bool BeginRead(Player& player, std::string& error)
        {
            return (player.GetSession()->CheckHousingDecorThrottle() && Reading.insert(player.GetGUID()).second)
                || Refuse(error, "Дождитесь ответа на предыдущее действие с декором.");
        }
    }

    bool Allow(Player& owner, uint64 item, uint64 recipient, uint32 minutes, std::string& error)
    {
        return Edit(owner, item, recipient, minutes, false, error);
    }

    bool Deny(Player& owner, uint64 item, uint64 recipient, std::string& error)
    {
        return Edit(owner, item, recipient, 0, true, error);
    }

    bool Move(Player& guest, uint64 key, std::string& error)
    {
        Scope location;
        if (!Access(guest, true, location, error))
            return false;
        if (!BeginRead(guest, error))
            return false;
        // Use the same query and response for an unknown key and a private copy.
        auto const* item = Placed(key, location);
        ObjectGuid const guid = guest.GetGUID();
        auto sql = Trinity::StringFormat("SELECT g.expiresAt,g.revision FROM rps_collection_grant g "
            "WHERE g.itemId={} AND g.characterGuid={} AND {}", key, guid.GetCounter(), Active(location));
        Reads.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback(
            [guid, key, location, revision = item ? item->Revision : 0, check = Visitor(guest, location, true)](QueryResult result)
            {
                Reading.erase(guid);
                Player* current = check();
                if (!current)
                    return;
                auto const* latest = Placed(key, location);
                if (!result || !latest || latest->Revision != revision)
                {
                    Reply(*current, "Проверьте разрешение и положение вещи через .rps home moves.");
                    return;
                }
                Field* row = result->Fetch();
                Grant const grant{ key, guid.GetCounter(), location, row[0].GetUInt64() };
                auto done = [check, key](bool ok)
                {
                    if (Player* visitor = check())
                        Reply(*visitor, ok ? Trinity::StringFormat("Вещь {} перенесена.", key)
                            : "Не удалось подтвердить перенос. Проверьте положение вещи и разрешение.");
                };
                std::string reason;
                if (!Home::GuestMove(*current, key, grant, row[1].GetUInt64(), std::move(done), reason))
                    Reply(*current, reason);
            }));
        return true;
    }

    bool List(Player& player, uint32 page, std::string& error)
    {
        Scope location;
        bool const guest = player.IsPropertyGuest();
        if (!Access(player, guest, location, error))
            return false;
        if (!page)
            return Refuse(error, "Номер страницы начинается с 1.");
        if (!BeginRead(player, error))
            return false;
        ObjectGuid const guid = player.GetGUID();
        auto sql = Trinity::StringFormat("SELECT g.itemId,g.characterGuid,g.expiresAt FROM rps_collection_grant g "
            "WHERE {}{} ORDER BY g.itemId,g.characterGuid LIMIT {} OFFSET {}", Active(location),
            guest ? Trinity::StringFormat(" AND g.characterGuid={}", guid.GetCounter()) : "",
            PageSize + 1, uint64(page - 1) * PageSize);
        Reads.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback(
            [guid, guest, page, location, check = Visitor(player, location, guest)](QueryResult result)
            {
                Reading.erase(guid);
                Player* current = check();
                if (!current)
                    return;
                if (guest)
                    Reply(*current, Trinity::StringFormat("Ваш GUID {}. Для переноса к ногам введите .rps home move <itemId>.", guid.GetCounter()));
                uint32 count = 0;
                uint64 const now = GameTime::GetGameTime();
                if (result)
                    do
                    {
                        Field* row = result->Fetch();
                        uint64 const key = row[0].GetUInt64(), character = row[1].GetUInt64(), until = row[2].GetUInt64();
                        auto const* item = Placed(key, location);
                        if (!item || (guest && character != guid.GetCounter()) || (until && until <= now))
                            continue;
                        if (++count > PageSize)
                        {
                            Reply(*current, Trinity::StringFormat("Далее — .rps home moves {}", uint64(page) + 1));
                            break;
                        }
                        Reply(*current, Trinity::StringFormat("Вещь {} (декор {}), гость {}, {}.", key, item->Decor,
                            character, until ? Trinity::StringFormat("осталось {} мин", (until - now + 59) / 60) : "без срока"));
                    } while (result->NextRow());
                if (!count)
                    Reply(*current, "На этой странице нет действующих разрешений на перенос.");
            }));
        return true;
    }

    void Update()
    {
        GrantWrite::Update();
        Reads.ProcessReadyCallbacks();
    }
}
