#include "RoleplayCollectionGuestAccess.h"
#include "Housing.h"
#include "MapManager.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RoleplayCollectionHome.h"
#include "RoleplayCollectionHomeAccess.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayProperty.h"
#include "RoleplayPropertyStore.h"
#include "RoleplayPropertyWmo.h"
#include "RoleplayServerCollection.h"

namespace RpsCollection::GuestAccess
{
    namespace Market = RpsProperty::Market;

    Housing const* Resolve(Player& guest, Scope& location, std::string& error)
    {
        location = {};
        error.clear();
        if (!IsWorldThread() || !GuestMoveEnabled() || ResolveWorldMode(guest) != WorldMode::Personal)
        {
            error = "Перемещение мебели гостем сейчас недоступно.";
            return nullptr;
        }

        auto const* visit = guest.GetPropertyVisit();
        if (!guest.IsInWorld() || guest.IsBeingTeleported() || guest.IsInCombat()
            || !visit || !visit->Guest || visit->Preview || !visit->PropertyId || !visit->UnitId || !visit->Generation
            || MapManager::GetMapPropertyId(guest.FindMap()) != visit->PropertyId
            || !MapManager::CanEnterPropertyMap(guest.FindMap(), &guest))
        {
            error = "Войдите в дом как гость и дождитесь завершения перехода и боя.";
            return nullptr;
        }

        uint64 const property = visit->PropertyId;
        if (Home::Pending(property) || RpsProperty::IsClosing(property) || RpsProperty::Wmo::IsPending(property)
            || Market::Store::Busy(visit->UnitId) || Market::Store::PendingTemplate(property))
        {
            error = "Дом закрывается или сохраняется. Повторите действие позже.";
            return nullptr;
        }

        // Check the current contract and entrance rights even when the owner
        // is offline. The guest snapshot alone cannot establish either.
        auto const* unit = Market::Store::Get(visit->UnitId);
        auto const* record = RpsProperty::Lookup(property);
        auto const* scene = guest.GetGuestPropertyScene(property);
        if (!unit || !record || !scene || unit->Status != Market::Owned || unit->PropertyId != property
            || unit->Generation != visit->Generation || unit->MapId != record->MapId || unit->Owner != record->Owner
            || !record->Owner || record->Owner == guest.GetGUID().GetCounter() || record->MapId != guest.GetMapId()
            || scene->GetOwnerGuid() != ObjectGuid::Create<HighGuid::Player>(record->Owner)
            || scene->GetPropertySnapshotAccount() != record->Account || !RpsProperty::CanVisit(guest, *visit, false))
        {
            error = "Проверьте доступ к дому и срок действия договора.";
            return nullptr;
        }

        location = { Area::House, property, record->MapId, visit->Generation, 0, 1, visit->UnitId };
        return scene;
    }

    bool Recipient(Player& owner, uint64 guid, Scope const& location, std::string& error)
    {
        Scope current;
        if (!HomeAccess::Resolve(owner, current, error))
            return false;

        if (!GuestMoveEnabled() || current != location || !current.UnitId || !guid || guid == owner.GetGUID().GetCounter())
        {
            error = "Выберите гостя, который сейчас находится в вашем доме.";
            return false;
        }

        Player* guest = ObjectAccessor::FindPlayer(ObjectGuid::Create<HighGuid::Player>(guid));
        Scope admission;
        if (!guest || guest->GetGUID().GetCounter() != guid || guest->FindMap() != owner.FindMap()
            || !Resolve(*guest, admission, error) || admission != current)
        {
            error = "Гость должен находиться в вашем доме, иметь доступ и быть вне боя.";
            return false;
        }
        return true;
    }
}
