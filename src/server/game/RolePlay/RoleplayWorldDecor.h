#ifndef RPS_WORLD_DECOR_H
#define RPS_WORLD_DECOR_H

#include "ObjectGuid.h"
#include "Position.h"
#include <string>
#include <string_view>
#include <unordered_set>

class Player;
class UpdateData;

namespace RpsWorldDecor
{
    void Initialize();
    TC_GAME_API bool EnabledForWorld();
    void Update(uint32 diff);
    TC_GAME_API void Start(Player& player);
    TC_GAME_API void RequestEditor(Player& player);
    ObjectGuid CurrentHouse(uint64 owner);
    // WORLD only. A nonzero serial identifies the owner's current plot origin.
    struct PlacementView
    {
        uint64 Serial = 0;
        ObjectGuid House;
        Position Local;
    };
    PlacementView ViewForPlacement(uint64 owner, uint32 map, uint64 phase, uint32 layers, Position const& target);
    TC_GAME_API void Stop(Player& player);
    TC_GAME_API void Logout(Player& player);
    TC_GAME_API void InvalidateOwner(uint64 guid);
    bool Active(Player const& player);
    namespace Store { struct Record; }
    TC_GAME_API bool Selectable(Player const& player, Store::Record const& row);
    void ResetPickList(Player const& player);
    void PublishPickList(Player& player, std::unordered_set<uint64> current);
    TC_GAME_API bool Editing(Player const& player);
    // WORLD only. A matching addon hint selects preview behaviour, never permissions.
    uint64 EditorEpoch(Player const& player);
    bool ExpertEditing(Player const& player);
    void HandleEditorMode(Player& player, std::string_view message);
    TC_GAME_API bool CanEdit(Player const& player, Position const& target);
    TC_GAME_API uint64 SessionId(Player const& player);
    bool TakePending(Player& player, ObjectGuid decor, uint32& entry);
    TC_GAME_API bool TakeForCommand(Player& player, uint32 entry, uint64 storedId, ObjectGuid& decor);
    TC_GAME_API void CancelCommandOffer(Player& player, ObjectGuid decor, uint32 entry);
    // Capture SessionId before enqueueing. A later plot may belong to a different login.
    TC_GAME_API void ReturnToStorage(uint64 owner, ObjectGuid decor, uint32 entry, uint64 issuingSerial);
    bool SyncRemoval(Player const& player);
    // One sequence across home and world so an old echo cannot release a new return.
    std::string SendStockMarker(Player& player, uint64 serial);
    // WORLD only, after the matching REMOVE response and before publishing stock.
    void RetireAfterAck(Player& player, ObjectGuid decor);
    uint64 EditorInput(Player const& player);
    uint64 TakeScaleGesture(Player const& player, uint64 id, float requestedScale);
    void CorrectAfterReject(Player& player, ObjectGuid decor, uint64 input, uint64 scaleGesture);
    TC_GAME_API void RefreshStorage(Player& player, bool send = true);
    bool BuildStorage(Player& player, UpdateData& data);
    bool SetEditor(Player& player, bool active);
    // WORLD only. Remember a successful selection independently of group gestures.
    void TrackSelection(Player const& player, ObjectGuid decor, bool locked, bool replyBit);
    // LOCK grants a ticket for one selection, not a preview. Each drag ends
    // independently, even if Expert keeps the same decor selected.
    bool SelectSupport(Player& player, uint64 id, bool clientFollows);
    TC_GAME_API void ReleaseSupport(Player& player, uint64 id = 0);
    bool GestureActive(Player const& player, uint64 id);
    void FinishGesture(Player& player, uint64 id);
    void ResumeGesture(Player& player);
    bool Status(Player& player);
    bool Storage(Player& player, ObjectGuid requested);
    bool Redeem(Player& player, uint32 entry, uint32 token);
}
#endif
