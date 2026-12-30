#include "RoleplayServerCollection.h"
#include <cmath>
#include <limits>

namespace RpsCollection
{
    namespace
    {
        Change Reject(Error reason)
        {
            Change change;
            change.Result = reason;
            return change;
        }

        bool Valid(Scope const& scope)
        {
            if (scope.Type == Area::World)
                return !scope.UnitId && scope.Scene == scope.Map && scope.Layers && scope.Map != 2783 && scope.Map != 5001;
            return scope.Type == Area::House && scope.Scene && !scope.Phase && scope.Layers == 1
                && bool(scope.UnitId) == bool(scope.Generation)
                && (scope.Map == 2783 || scope.Map == 5001);
        }

        bool Finite(Point const& point)
        {
            return std::isfinite(point.X) && std::isfinite(point.Y) && std::isfinite(point.Z);
        }

        bool Valid(Placement const& p)
        {
            float norm = 0;
            for (float coord : p.Rotation)
                norm += coord * coord;
            return p.Object && p.Placer && Valid(p.Location) && Finite(p.Position)
                && std::abs(norm - 1) < 0.001f && std::isfinite(p.Scale) && p.Scale > 0;
        }

        bool Identified(Actor const& actor)
        {
            return actor.Character && actor.Account;
        }

        bool Personal(Item const& item)
        {
            return item.Account && (item.Source == Origin::Personal || item.Source == Origin::Legacy);
        }

        bool Valid(Item const& item)
        {
            if (!item.Key || !item.Author || !item.Revision || item.Revision >= std::numeric_limits<Id>::max() - 1)
                return false;
            if (item.PairVersion && !(item.Go && item.Decor))
                return false;
            if (!(item.Kind == Form::GameObject && item.Go) && !(item.Kind == Form::Decor && item.Decor))
                return false;
            if (!Personal(item) && !((item.Source == Origin::Staff || item.Source == Origin::Bound) && !item.Account))
                return false;
            if (item.Status == State::Stored)
                return !item.Placed && Personal(item) && item.Kind == Form::Decor;
            if (item.Status != State::Placed || !item.Placed || !Valid(*item.Placed))
                return false;
            if (item.Source != Origin::Staff)
                return true;
            if (item.Kind == Form::Decor)
                return !item.Go && !item.PairVersion;
            // Ordinary command spawns have no decor counterpart. Only a
            // projection carries the pinned file in the staff version range.
            return !item.Decor || (item.Placed->Location.Type == Area::World
                && item.PairVersion && item.PairVersion == StaffPairVersion(item.PairVersion & 0x7fffffffu)
                && item.Placed->Scale >= 0.1f && item.Placed->Scale <= 3.0f);
        }

        bool CanPlace(Actor const& actor, Request const& request)
        {
            return actor.CanBuild && request.NewObject && Finite(request.Destination)
                && (request.Location.Type != Area::House || actor.CanDecorateHouse);
        }

        // All changes of representation, including a direct GO return, use
        // the same approved pair. Cached entry IDs alone are not authorization.
        bool ChangeForm(Item& item, Form target, Pair const& pair)
        {
            if (!pair.Enabled || !pair.Unambiguous || !pair.StaticModel || !pair.Inert || !pair.CompatiblePivot
                || !pair.Version || !pair.Go || !pair.Decor || !pair.File
                || pair.GoFile != pair.File || pair.DecorFile != pair.File
                || (item.Go && item.Go != pair.Go) || (item.Decor && item.Decor != pair.Decor)
                || (item.PairVersion && item.PairVersion != pair.Version)
                || (item.Placed && (item.Placed->Scale < 0.1f || item.Placed->Scale > 3.0f)))
                return false;
            if (item.Source == Origin::Staff && pair.Version != StaffPairVersion(pair.File))
                return false;
            bool const clear = item.Source == Origin::Staff && target == Form::Decor;
            item.Go = clear ? 0 : pair.Go;
            item.Decor = pair.Decor;
            item.PairVersion = clear ? 0 : pair.Version;
            item.Kind = target;
            return true;
        }

        bool HasMoveGrant(Actor const& actor, Item const& item, Request const& request)
        {
            if (!request.ExistingGrant || !request.Now || request.Location.Type != Area::House)
                return false;
            auto const& grant = *request.ExistingGrant;
            return grant.Actions == 1 && grant.ItemKey == item.Key && grant.Character == actor.Character
                && grant.Location == request.Location && (!grant.Until || grant.Until > request.Now);
        }
    }

    bool IsValidItem(Item const& item)
    {
        return Valid(item);
    }

    bool CanWithdraw(Actor const& actor, Item const& item)
    {
        return Identified(actor) && !actor.GmOn && actor.CanBuild && Valid(item)
            && item.Status == State::Stored && item.Account == actor.Account;
    }

    Change PlaceStaff(Actor const& actor, Id newKey, Entry approvedDecor, Request const& request)
    {
        if (!newKey || !approvedDecor || request.Op != Action::Place || request.ExpectedRevision)
            return Reject(Error::Invalid);
        if (!Identified(actor) || !actor.Staff() || !actor.Library || !request.AuditId || !CanPlace(actor, request))
            return Reject(Error::Denied);
        if (!request.ScopeAllowed || !Valid(request.Location))
            return Reject(Error::BadScope);
        if (!request.Capacity)
            return Reject(Error::AtCapacity);
        Change change;
        Item& item = change.Next;
        item.Key = newKey;
        item.Author = actor.Character;
        item.Revision = 1;
        item.Source = Origin::Staff;
        item.Kind = Form::Decor;
        item.Status = State::Placed;
        item.Decor = approvedDecor;
        item.Placed = Placement{ request.Location, request.NewObject, actor.Character, request.Destination };
        change.Result = Error::None;
        return change;
    }

    Change PlaceDuringVisit(Session& editor, Session::Ticket ticket, Session::Context const& current,
        Visit::Grant& visit, Id visitId, Visit::Actor const& visitor, Visit::Home const& home,
        Id newKey, Entry approvedDecor, Request const& request)
    {
        if (ticket.Source() != Session::Mode::Service || !editor.Consume(ticket, current))
            return Reject(Error::Stale);
        if (visitor.Session != current.Login || visitor.Character != current.Character
            || visitor.Security != current.Security || visitor.GmOn != current.GameMaster
            || visitor.RightsRevision != current.RightsRevision)
            return Reject(Error::Denied);

        auto const& scene = home.Key;
        Scope const location{ Area::House, scene.PropertyId, scene.MapId, scene.Generation, 0, 1, scene.UnitId };
        if (current.Location != Session::Scope::Home || current.Address != scene.PropertyId
            || current.UnitId != scene.UnitId || current.ScopeGeneration != scene.Generation
            || current.Map != scene.MapId || request.Location != location)
            return Reject(Error::BadScope);
        if (!request.Now || !visit.Allows(Visit::Action::Decorate, visitor, home, visitId, request.Now))
            return Reject(Error::Denied);

        Actor staff;
        staff.Character = current.Character;
        staff.Account = current.BnetAccountId;
        staff.Security = current.Security;
        staff.GmOn = current.GameMaster;
        staff.Library = current.Library;
        staff.CanBuild = current.WorldSettings;
        staff.CanDecorateHouse = true;
        return PlaceStaff(staff, newKey, approvedDecor, request);
    }

    Change Plan(Actor const& actor, Item const& item, Request const& request)
    {
        if (!Identified(actor))
            return Reject(Error::Denied);
        if (item.Revision != request.ExpectedRevision)
            return Reject(Error::Stale);
        if (item.Status == State::Pending || item.Status == State::Offered || item.Status == State::Retired)
            return Reject(Error::Busy);
        if (!Valid(item))
            return Reject(Error::Invalid);
        if (!request.ScopeAllowed || !Valid(request.Location)
            || (item.Placed && item.Placed->Location != request.Location))
            return Reject(Error::BadScope);

        bool const house = request.Location.Type == Area::House;
        bool const personal = Personal(item);
        bool const owner = personal && actor.CanBuild && !actor.GmOn && actor.Account == item.Account
            && item.Placed && actor.Character == item.Placed->Placer;
        bool const service = item.Source == Origin::Staff;
        bool const staffGo = service && item.Kind == Form::GameObject;
        bool const audited = actor.Staff() && request.AuditId;
        bool const fix = audited && actor.CorrectDecor && !staffGo;
        bool const manage = staffGo && audited && actor.ManageObjects;
        bool const authoring = service && audited && actor.Library && item.Placed
            && item.Placed->Placer == actor.Character;

        // A linked object needs a separate all-members plan with per-item rights.
        if (request.Attached && request.Op != Action::RevokeMove)
            return Reject(Error::Attached);

        Change change;
        Item& next = change.Next;
        next = item;
        ++next.Revision;
        switch (request.Op)
        {
            case Action::Place:
                // CanWithdraw accepts only stored decor. A cached GO mapping
                // never changes how a copy leaves the collection.
                if (!CanWithdraw(actor, item) || !CanPlace(actor, request))
                    return Reject(Error::Denied);
                if (!request.Capacity)
                    return Reject(Error::AtCapacity);
                next.Status = State::Placed;
                next.Placed = Placement{ request.Location, request.NewObject, actor.Character, request.Destination };
                break;
            case Action::Move:
                if (!item.Placed || !(owner || fix || manage || authoring
                    || (!actor.GmOn && HasMoveGrant(actor, item, request))))
                    return Reject(Error::Denied);
                if (!Finite(request.Destination))
                    return Reject(Error::Invalid);
                // A delegated move cannot smuggle an attachment, rotation or resize.
                next.Placed->Position = request.Destination;
                break;
            case Action::Return:
                // A correction never credits the GM or changes who owns the copy.
                if (!item.Placed || !personal || !(owner || fix))
                    return Reject(Error::Denied);
                // Never delete first. A rejected mapping leaves the placement,
                // its grants and its revision untouched, including on GM return.
                if (item.Kind == Form::GameObject && !ChangeForm(next, Form::Decor, request.Mapping))
                    return Reject(Error::BadPair);
                if (!request.Capacity)
                    return Reject(Error::AtCapacity);
                next.Status = State::Stored;
                next.Placed.reset();
                change.ClearGrants = true;
                break;
            case Action::Convert:
                // Form switching is an in-scene action. Storage is always decor.
                if (!CanPlace(actor, request))
                    return Reject(Error::Denied);
                if (service)
                {
                    if (!authoring || house || !item.Decor
                        || request.NewObject != item.Placed->Object)
                        return Reject(Error::Denied);
                }
                else if (item.Source != Origin::Personal || !owner)
                    return Reject(Error::Denied);
                if (!ChangeForm(next, item.Kind == Form::Decor ? Form::GameObject : Form::Decor, request.Mapping))
                    return Reject(Error::BadPair);
                if (!request.Capacity)
                    return Reject(Error::AtCapacity);
                next.Placed->Object = request.NewObject;
                change.ClearGrants = true;
                break;
            case Action::GrantMove:
            case Action::RevokeMove:
                if (!item.Placed || !house || !request.Recipient || request.Recipient == actor.Character
                    || !actor.CanGrantHouseMove || (actor.GmOn && !audited))
                    return Reject(Error::Denied);
                if (request.Op == Action::RevokeMove)
                    change.Revoke = request.Recipient;
                else
                {
                    if (!request.ValidRecipient || !request.Now || (request.GrantUntil && request.GrantUntil <= request.Now))
                        return Reject(Error::Invalid);
                    change.AllowMove = Grant{ item.Key, request.Recipient, request.Location, request.GrantUntil };
                }
                break;
            case Action::ReassignObject:
                if (!item.Placed || !manage || !request.ValidRecipient || !request.RecipientStaff || !request.Recipient
                    || request.Recipient == item.Placed->Placer)
                    return Reject(Error::Denied);
                next.Placed->Placer = request.Recipient;
                change.ClearGrants = true;
                break;
            case Action::DeleteObject:
                if (!item.Placed || !service || !(manage || authoring || fix))
                    return Reject(Error::Denied);
                next.Status = State::Retired;
                next.Placed.reset();
                change.ClearGrants = true;
                break;
            default:
                return Reject(Error::Invalid);
        }
        change.Result = Error::None;
        return change;
    }
}
