#include "RoleplayCollectionGuestEditor.h"
#include "Chat.h"
#include "Housing.h"
#include "HousingPackets.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RoleplayCollectionGuestAccess.h"
#include "RoleplayCollectionGuestLocks.h"
#include "RoleplayCollectionGuestMirror.h"
#include "RoleplayCollectionGuestMode.h"
#include "RoleplayCollectionGuestOffers.h"
#include "RoleplayCollectionGuestPackets.h"
#include "RoleplayCollectionHome.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayProperty.h"
#include "RoleplayServerCollection.h"
#include "WorldSession.h"
#include <chrono>
#include <optional>
#include <unordered_map>
#include <utility>

namespace RpsCollection::GuestEditor
{
    namespace
    {
        using Clock = std::chrono::steady_clock;

        // One editor per visiting character, never on the owner's Housing.
        // Basic and Expert are client modes of the same DECOR context.
        struct Visit
        {
            decltype(std::declval<Player&>().GetWeakPtr()) Login;
            ObjectGuid House;
            Scope Location;
            uint64 Source;
            uint32 Instance;
            std::optional<uint32> RequestId;
            Clock::time_point Deadline{};
            bool Loading = false;
            bool Granted = false;
            bool Editing = false;
            GuestLocks::View Locks{};

            bool Matches(Player& player) const
            {
                auto const* visit = player.GetPropertyVisit();
                return Login.lock().get() == &player && player.IsInWorld() && !player.IsBeingTeleported()
                    && player.GetInstanceId() == Instance && visit && visit->Guest && !visit->Preview
                    && visit->PropertyId == Location.Scene && visit->UnitId == Location.UnitId
                    && visit->Generation == Location.Generation && visit->Source == Source;
            }
        };

        std::unordered_map<ObjectGuid, Visit> Visits;

        void Discard(ObjectGuid guid, Player* player)
        {
            GuestPackets::Clear(guid);
            GuestOffers::Drop(guid);
            auto it = Visits.find(guid);
            if (it == Visits.end())
                return;
            Visit visit = std::move(it->second);
            Visits.erase(it);
            if (!player)
            {
                GuestMode::Forget(guid);
                return;
            }

            if (visit.Locks.RequestId && visit.Matches(*player))
                GuestLocks::Refresh(visit.Locks, *player, visit.House, true);
            if (visit.Editing)
                GuestMode::Stop(*player, visit.House);
            if (visit.Granted && visit.Matches(*player) && player->GetSession() && !player->GetSession()->PlayerLogout())
                GuestMirror::Permissions(*player, visit.House, false);
        }

        void Reply(Player& player, uint32 id, Housing const* scene, char const* error = nullptr)
        {
            bool const selectionList = id && scene && GuestEditorLocksEnabled();
            GuestMirror::Reply(player, id, scene, selectionList);
            if (selectionList)
            {
                // A fresh request needs its own complete snapshot even if not
                // one grant changed since the previous editor was opened.
                Visit& visit = Visits.at(player.GetGUID());
                visit.Locks = {};
                visit.Locks.RequestId = id;
                GuestLocks::Refresh(visit.Locks, player, visit.House);
            }
            if (!id)
                ChatHandler(player.GetSession()).SendSysMessage(scene
                    ? "Перенос разрешён. Откройте /nnhome edit basic или /nnhome edit expert. Список вещей — .rps home moves."
                    : (error ? error : "Нужен доступ гостя и разрешение на конкретную вещь. Проверьте .rps home moves."));
        }

        void Loaded(ObjectGuid guid, bool ready)
        {
            auto it = Visits.find(guid);
            Player* player = ObjectAccessor::FindConnectedPlayer(guid);
            if (it == Visits.end())
                return;
            Visit& visit = it->second;
            if (!player || !visit.Matches(*player))
                return Discard(guid, player);

            auto request = std::exchange(visit.RequestId, std::nullopt);
            visit.Loading = false;
            Housing const* scene = player->GetGuestPropertyScene(visit.Location.Scene);
            if (ready && Clock::now() < visit.Deadline && scene && scene->GetHouseGuid() == visit.House && GuestOffers::Ready(*player))
            {
                visit.Granted = true;
                if (visit.Locks.RequestId && !request.value_or(0))
                    GuestLocks::Refresh(visit.Locks, *player, visit.House);
                GuestMirror::Permissions(*player, visit.House, true);
            }
            else
            {
                scene = nullptr;
                Discard(guid, player);
            }
            if (request)
                Reply(*player, *request, scene);
        }

        void Load(Player& player, std::optional<uint32> request, bool changed)
        {
            ObjectGuid const guid = player.GetGUID();
            auto it = Visits.find(guid);
            if (it != Visits.end() && !it->second.Matches(player))
            {
                Discard(guid, &player);
                it = Visits.end();
            }

            if (it != Visits.end() && !changed)
            {
                Visit& visit = it->second;
                if (visit.Loading)
                {
                    if (request)
                        visit.RequestId = request;
                    return;
                }
                if (Allowed(player))
                {
                    if (request)
                    {
                        GuestMirror::Permissions(player, visit.House, true);
                        Reply(player, *request, player.GetGuestPropertyScene(visit.Location.Scene));
                    }
                    return;
                }
            }

            Scope location;
            std::string error;
            Housing const* scene = GuestAccess::Resolve(player, location, error);
            if (!scene || !player.GetPropertyVisit() || scene->GetHouseGuid().IsEmpty())
            {
                if (it != Visits.end())
                    Discard(guid, &player);
                if (request)
                    Reply(player, *request, nullptr, error.empty() ? nullptr : error.c_str());
                return;
            }

            if (it == Visits.end())
                it = Visits.emplace(guid, Visit{ player.GetWeakPtr(), scene->GetHouseGuid(), location,
                    player.GetPropertyVisit()->Source, player.GetInstanceId(), request }).first;
            Visit& visit = it->second;
            if (request)
                visit.RequestId = request;
            visit.Loading = true;
            visit.Deadline = Clock::now() + std::chrono::seconds(8);
            GuestPackets::Clear(guid);
            GuestOffers::Drop(guid);
            if (visit.Locks.RequestId)
                GuestLocks::Refresh(visit.Locks, player, visit.House, true);
            if (!GuestOffers::Request(player, [guid](bool ok) { Loaded(guid, ok); }))
                Loaded(guid, false);
        }
    }

    bool Allowed(Player& player)
    {
        if (!IsWorldThread() || !GuestEditorEnabled() || !player.IsPropertyGuest() || player.IsPropertyPreview()
            || player.IsInCombat() || ResolveWorldMode(player) != WorldMode::Personal)
            return false;
        auto it = Visits.find(player.GetGUID());
        return it != Visits.end() && it->second.Matches(player) && it->second.Granted && !it->second.Loading
            && GuestOffers::Ready(player);
    }

    bool Active(Player& player)
    {
        return Allowed(player) && Visits.at(player.GetGUID()).Editing;
    }

    void Request(Player& player, uint32 requestId)
    {
        if (!GuestEditorEnabled() || !IsWorldThread())
            return Reply(player, requestId, nullptr, "Гостевой редактор сейчас отключён.");
        if (!player.GetSession()->CheckHousingDecorThrottle())
            return Reply(player, requestId, nullptr, "Слишком много запросов. Повторите через несколько секунд.");
        // Ready preserves an existing editor during MOVE, but Movable cannot
        // issue a fresh list until that write settles. Keep the old view alive.
        if (requestId && GuestEditorLocksEnabled() && player.IsPropertyGuest() && Home::Pending(player.GetActivePropertyId()))
            return Reply(player, requestId, nullptr, "Дом сохраняется. Повторите действие позже.");
        Load(player, requestId, false);
    }

    void Arrived(Player& player)
    {
        if (IsWorldThread() && GuestEditorEnabled())
            Load(player, std::nullopt, false);
    }

    void Changed(ObjectGuid guest, uint64 property)
    {
        if (!IsWorldThread() || !GuestEditorEnabled())
            return;
        Player* player = ObjectAccessor::FindConnectedPlayer(guest);
        if (!player)
            return Discard(guest, nullptr);
        if (player->IsPropertyGuest() && player->GetActivePropertyId() == property)
            Load(*player, std::nullopt, true);
    }

    void Leave(Player& player)
    {
        if (IsWorldThread() && GuestEditorEnabled())
            Discard(player.GetGUID(), &player);
    }

    bool Handle(Player& player, bool enter)
    {
        if (!GuestEditorEnabled() || !player.IsPropertyGuest())
            return false;
        if (!player.IsInWorld() || player.IsBeingTeleported())
        {
            Leave(player);
            return true;
        }

        ObjectGuid const guid = player.GetGUID();
        auto const* scene = player.GetGuestPropertyScene(player.GetActivePropertyId());
        if (scene && IsWorldThread())
        {
            auto it = Visits.find(guid);
            if (it != Visits.end() && it->second.Matches(player)
                && (enter ? Allowed(player) && !Home::Pending(it->second.Location.Scene) : it->second.Editing))
            {
                Visit& visit = it->second;
                // Grants may have expired between the addon reply and native entry.
                if (enter && !visit.Editing && visit.Locks.RequestId)
                    GuestLocks::Refresh(visit.Locks, player, visit.House);
                if (GuestMode::Set(player, *scene, enter))
                {
                    if (!enter || !visit.Editing)
                        GuestPackets::Clear(guid);
                    visit.Editing = enter;
                    if (!enter && visit.Locks.RequestId)
                        GuestLocks::Refresh(visit.Locks, player, visit.House, true);
                    return true;
                }
                if (!visit.Editing && visit.Locks.RequestId)
                    GuestLocks::Refresh(visit.Locks, player, visit.House, true);
            }
        }
        // Never fall through to the owner's handler, including on an expired
        // grant. A repeated EXIT after forced revocation is idempotent.
        if (!enter && IsWorldThread())
        {
            auto it = Visits.find(guid);
            if (it != Visits.end() && it->second.Editing)
            {
                Leave(player); // Stop already acknowledges an active editor.
                return true;
            }
        }
        WorldPackets::Housing::HousingDecorSetEditModeResponse response;
        if (scene)
            response.HouseGuid = scene->GetHouseGuid();
        response.BNetAccountGuid = player.GetSession()->GetBattlenetAccountGUID();
        response.Result = enter ? HOUSING_RESULT_INVALID_INTERACTION : HOUSING_RESULT_SUCCESS;
        player.SendDirectMessage(response.Write());
        return true;
    }

    void Update()
    {
        if (!IsWorldThread() || !GuestEditorEnabled())
            return;
        GuestOffers::Update();
        auto const now = Clock::now();
        for (auto it = Visits.begin(); it != Visits.end();)
        {
            auto current = it++;
            ObjectGuid const guid = current->first;
            Visit& visit = current->second;
            Player* player = ObjectAccessor::FindConnectedPlayer(guid);
            if (!player || !visit.Matches(*player))
                Discard(guid, player);
            else if (visit.Loading)
            {
                if (now >= visit.Deadline)
                    Loaded(guid, false);
            }
            else if (!Allowed(*player))
                Discard(guid, player);
            // Catch partial grant expiry without polling the map or sending unchanged lists.
            else if (visit.Editing && visit.Locks.RequestId && now >= visit.Locks.NextCheck
                && !Home::Pending(visit.Location.Scene))
                GuestLocks::Refresh(visit.Locks, *player, visit.House);
        }
    }
}
