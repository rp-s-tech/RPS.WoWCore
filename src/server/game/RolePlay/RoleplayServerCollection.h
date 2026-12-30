#ifndef RPS_ROLEPLAY_SERVER_COLLECTION_H
#define RPS_ROLEPLAY_SERVER_COLLECTION_H

#include "RoleplayCollectionSession.h"
#include "RoleplayCollectionVisit.h"
#include <array>
#include <cstdint>
#include <optional>

namespace RpsCollection
{
    using Id = std::uint64_t;
    using Entry = std::uint32_t;

    // Numeric values are shared with rps_collection_item and rps_collection_placement.
    enum class Origin : std::uint8_t { Personal, Staff, Legacy, Bound };
    enum class Form : std::uint8_t { GameObject, Decor };
    enum class State : std::uint8_t { Stored, Placed, Offered, Retired, Pending };
    enum class Area : std::uint8_t { World, House };
    enum class Action : std::uint8_t
    {
        Place, Move, Return, Convert, GrantMove, RevokeMove, ReassignObject, DeleteObject
    };
    enum class Error : std::uint8_t
    {
        None, Invalid, Stale, Denied, Busy, BadScope, BadPair, AtCapacity, Attached
    };

    struct Actor
    {
        Id Character = 0;
        Entry Account = 0; // Battle.net
        std::uint8_t Security = 0;
        bool GmOn = false;
        bool Library = false;
        bool CorrectDecor = false;
        bool ManageObjects = false;
        bool CanBuild = false;
        bool CanDecorateHouse = false;
        bool CanGrantHouseMove = false;

        bool Staff() const { return GmOn && Security >= 2; }
    };

    struct Scope
    {
        Area Type = Area::World;
        Id Scene = 0; // mapId in the world, propertyId in a house
        Entry Map = 0;
        Entry Generation = 0;
        Id Phase = 0;
        Entry Layers = 1;
        Id UnitId = 0; // Different addresses can share a public template.
        bool operator==(Scope const&) const = default;
    };

    struct Point
    {
        float X = 0, Y = 0, Z = 0;
        bool operator==(Point const&) const = default;
    };

    struct Placement
    {
        Scope Location;
        Id Object = 0;
        Id Placer = 0;
        Point Position;
        std::array<float, 4> Rotation{0, 0, 0, 1};
        float Scale = 1;
    };

    struct Item
    {
        Id Key = 0;
        Id Revision = 0;
        Id Author = 0; // permanent provenance, never grants access
        Entry Account = 0;
        Origin Source = Origin::Personal;
        Form Kind = Form::Decor;
        State Status = State::Stored;
        Entry Go = 0; // May retain mapping metadata on a stored decor copy, never a second balance.
        Entry Decor = 0;
        Entry PairVersion = 0;
        std::array<Entry, 3> Colors{};
        std::optional<Placement> Placed;
    };

    // Model IDs and eligibility must be resolved from the server catalog.
    struct Pair
    {
        Entry Version = 0, Go = 0, Decor = 0, File = 0;
        Entry GoFile = 0, DecorFile = 0;
        bool Enabled = false, StaticModel = false, Inert = false, CompatiblePivot = false;
        // Check both directions within the pinned version, or across all
        // active versions for an item that has never been mapped.
        bool Unambiguous = false;
    };

    // Staff projections pin one FileDataID. Zero never identifies a pair.
    constexpr Entry StaffPairVersion(Entry file)
    {
        return file && file < 0x40000000u ? 0x80000000u | file : 0;
    }

    struct Grant
    {
        Id ItemKey = 0;
        Id Character = 0;
        Scope Location;
        Id Until = 0;
        Entry Actions = 1;
    };

    // Built from revalidated server facts at commit time, never from a client payload.
    struct Request
    {
        Action Op = Action::Move;
        Id ExpectedRevision = 0;
        Scope Location;
        Id Now = 0;
        bool ScopeAllowed = false;  // map/visit, phase, visibility, role, pose and bounds
        bool Capacity = false; // destination quota, including the owner's shelf on Return
        bool Attached = false;
        Id NewObject = 0;
        Id Recipient = 0;
        Id GrantUntil = 0;
        bool ValidRecipient = false;
        bool RecipientStaff = false;
        Id AuditId = 0; // resolved reason and actor for staff changes
        Point Destination;
        Pair Mapping;
        std::optional<Grant> ExistingGrant;
    };

    // A proposed state only. The caller must commit it together with the scene,
    // revision guard, grant changes and idempotent operation receipt before publishing.
    struct Change
    {
        Error Result = Error::Invalid;
        Item Next;
        bool ClearGrants = false;
        std::optional<Grant> AllowMove;
        Id Revoke = 0;
        explicit operator bool() const { return Result == Error::None; }
    };

    bool IsValidItem(Item const& item);
    bool CanWithdraw(Actor const& actor, Item const& item);
    // Both catalogs place decor only. Command-created GOs are separate placements.
    Change PlaceStaff(Actor const& actor, Id newKey, Entry approvedDecor, Request const& request);
    // WORLD entry point for furnishing another character's house. Resolve the
    // editor and visit from the active session immediately before planning.
    Change PlaceDuringVisit(Session& editor, Session::Ticket ticket, Session::Context const& current,
        Visit::Grant& visit, Id visitId, Visit::Actor const& visitor, Visit::Home const& home,
        Id newKey, Entry approvedDecor, Request const& request);
    Change Plan(Actor const& actor, Item const& item, Request const& request);
}
#endif
