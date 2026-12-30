#include "RoleplayWorldDecorGraph.h"

#include <boost/math/quaternion.hpp>
#include <cmath>
#include <limits>

namespace RpsWorldDecor::Graph
{
    namespace
    {
        // Boost uses (w,x,y,z). A vector is a pure imaginary quaternion.
        using Quat = boost::math::quaternion<double>;

        template<class Pose>
        Quat Position(Pose const& pose)
        {
            return Quat(0, pose.X, pose.Y, pose.Z);
        }

        template<class Pose>
        bool ReadRotation(Pose const& pose, Quat& q)
        {
            q = Quat(pose.RotW, pose.RotX, pose.RotY, pose.RotZ);
            double const squared = norm(q);
            if (!std::isfinite(squared) || std::abs(squared - 1.0) >= 0.001)
                return false;
            q /= std::sqrt(squared);
            return true;
        }

        bool FitsFloat(double value)
        {
            return std::abs(value) <= std::numeric_limits<float>::max();
        }
    }

    bool SameScope(Store::Record const& a, Store::Record const& b)
    {
        return a.Owner == b.Owner && a.Map == b.Map && a.Phase == b.Phase && a.Layers == b.Layers;
    }

    bool Relative(Store::Record const& parent, Store::Record const& child, Link& out)
    {
        Quat frame, world;
        if (!parent.Id || parent.Id == child.Id || !SameScope(parent, child)
            || !ReadRotation(parent, frame) || !ReadRotation(child, world))
            return false;

        Quat const offset = conj(frame) * (Position(child) - Position(parent)) * frame;
        if (!std::isfinite(offset.R_component_2()) || !std::isfinite(offset.R_component_3())
            || !std::isfinite(offset.R_component_4()))
            return false;

        Quat const local = conj(frame) * world;
        out = { parent.Id, offset.R_component_2(), offset.R_component_3(), offset.R_component_4(),
            local.R_component_2(), local.R_component_3(), local.R_component_4(), local.real() };
        return true;
    }

    bool Apply(Store::Record const& parent, Link const& link, Store::Record& child)
    {
        Quat frame, local;
        if (!parent.Id || link.ParentId != parent.Id || parent.Id == child.Id || !SameScope(parent, child)
            || !ReadRotation(parent, frame) || !ReadRotation(link, local))
            return false;

        Quat const position = Position(parent) + frame * Position(link) * conj(frame);
        if (!FitsFloat(position.R_component_2()) || !FitsFloat(position.R_component_3())
            || !FitsFloat(position.R_component_4()))
            return false;

        Quat const world = frame * local;
        child.X = float(position.R_component_2());
        child.Y = float(position.R_component_3());
        child.Z = float(position.R_component_4());
        child.RotX = float(world.R_component_2());
        child.RotY = float(world.R_component_3());
        child.RotZ = float(world.R_component_4());
        child.RotW = float(world.real());
        return true;
    }

    bool Matches(Store::Record const& parent, Store::Record const& child, Link const& link)
    {
        Store::Record expected = child;
        Quat actual, predicted;
        if (!Apply(parent, link, expected) || !ReadRotation(child, actual) || !ReadRotation(expected, predicted))
            return false;

        // World XYZ are floats (about 0.002 yards per ULP at the map edge).
        // Unit quaternions q and -q represent the same orientation.
        return norm(Position(expected) - Position(child)) <= 0.002 * 0.002
            && (norm(actual - predicted) <= 1e-10 || norm(actual + predicted) <= 1e-10);
    }
}
