#pragma once

#include "Define.h"
#include "DatabaseEnvFwd.h"
#include <functional>
#include <string>
#include <string_view>
#include <vector>

class Player;
class ObjectGuid;
namespace WorldPackets::Housing { class HousingDecorPlace; class HousingDecorMove; }
namespace RpsCollection { struct Grant; }
namespace RpsCollection::HomeScene { struct Change; }

namespace RpsCollection::Home
{
    void Initialize();
    void Update();

    // Queries are safe from scene persistence callbacks. All writes run on WORLD.
    bool Managed(uint64 property, uint64 object);
    bool Pending(uint64 property);
    bool Occupied(uint64 property);
    // Hold the entire collection projection until the expiry receipt is verified.
    bool ReserveRecovery(uint64 property, std::vector<uint64>& objects);
    void FinishRecovery(uint64 property, bool committed);
    bool ReserveGrant(uint64 property, uint64 object);
    void FinishGrant(uint64 property, uint64 object);

    using Callback = std::function<void(bool)>;
    bool GuestMove(Player& guest, uint64 key, Grant const& grant, uint64 revision, Callback done, std::string& error);
    bool GuestMoveNative(Player& guest, uint64 key, Grant const& grant, uint64 revision,
        WorldPackets::Housing::HousingDecorMove const& packet, Callback done, std::string& error);
    bool PlaceNative(Player& player, uint64 key, WorldPackets::Housing::HousingDecorPlace const& packet,
        Callback done, std::string& error);
    TC_GAME_API bool List(Player& player, bool placed, uint32 page, std::vector<std::string>& lines, std::string& error);
    TC_GAME_API bool Place(Player& player, uint64 item, Callback done, std::string& error);
    TC_GAME_API bool ReturnItem(Player& player, uint64 item, Callback done, std::string& error);
    bool Move(Player& player, ObjectGuid guid, HomeScene::Change const& next, Callback done, std::string& error);
    // Called inline after reservation. The completion reports the verified
    // database outcome even when the original viewer has left the instance.
    using DyePayment = std::function<void(CharacterDatabaseTransaction const&, uint64)>;
    bool Dye(Player& player, HomeScene::Change const& next, DyePayment const& charge, Callback done, std::string& error);
    bool Return(Player& player, ObjectGuid guid, Callback done, std::string& error);
    // WORLD only. A matching echo can only release publication of a verified REMOVE.
    void RemovalReplied(Player& player, ObjectGuid guid);
    bool AcknowledgeRemoval(Player& player, std::string_view message);
    // Old placement keys are valid only as deletions, never as offers.
    std::vector<ObjectGuid> RetiredFor(Player& player);
    bool ConsumeRetired(Player& player, ObjectGuid guid);
}
