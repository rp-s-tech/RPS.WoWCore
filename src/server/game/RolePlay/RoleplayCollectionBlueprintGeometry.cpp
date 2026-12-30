#include "RoleplayCollectionBlueprintGeometry.h"

#include <cmath>
#include <limits>
#include <unordered_map>

namespace RpsCollection::Blueprint
{
    namespace
    {
        using Row = RpsWorldDecor::Store::Record;

        template<class Pose>
        bool ValidPose(Pose const& pose)
        {
            double const x = pose.RotX, y = pose.RotY, z = pose.RotZ, w = pose.RotW;
            return pose.Entry && pose.Scale >= 0.01f && pose.Scale <= 5.f
                && std::isfinite(pose.X) && std::isfinite(pose.Y) && std::isfinite(pose.Z)
                && std::abs(x*x + y*y + z*z + w*w - 1.) < 0.001;
        }

        double Heading(Row const& root)
        {
            double const x = root.RotX, y = root.RotY, z = root.RotZ, w = root.RotW;
            double const forwardX = w*w + x*x - y*y - z*z;
            double const forwardY = 2.*(w*z + x*y);
            // A vertical forward vector has no reliable bearing. Use the
            // horizontal projection of the lateral axis at the pole.
            if (std::hypot(forwardX, forwardY) < 1e-6)
                return std::atan2(2.*(w*z - x*y), w*w - x*x + y*y - z*z);
            return std::atan2(forwardY, forwardX);
        }

        // Apply the same world Z rotation to every offset and mesh, once.
        // Chaining the transforms through parents would accumulate rounding
        // on deep hierarchies. Scale belongs to the individual mesh.
        struct Frame
        {
            explicit Frame(double yaw) : C(std::cos(yaw)), S(std::sin(yaw)),
                HalfC(std::cos(yaw * 0.5)), HalfS(std::sin(yaw * 0.5)) { }

            template<class Source, class Target>
            bool Apply(Source const& from, Target& to, double dx, double dy, double dz,
                double originX = 0, double originY = 0, double originZ = 0) const
            {
                double const px = originX + (C * dx - S * dy);
                double const py = originY + (S * dx + C * dy);
                double const pz = originZ + dz;
                constexpr double bound = std::numeric_limits<float>::max();
                if (!(std::abs(px) <= bound && std::abs(py) <= bound && std::abs(pz) <= bound))
                    return false;

                double const x = HalfC * from.RotX - HalfS * from.RotY;
                double const y = HalfS * from.RotX + HalfC * from.RotY;
                double const z = HalfC * from.RotZ + HalfS * from.RotW;
                double const w = HalfC * from.RotW - HalfS * from.RotZ;
                // q and -q denote the same rotation, including half turns.
                double const sign = w != 0 ? w : z != 0 ? z : y != 0 ? y : x;
                double const divisor = std::copysign(std::sqrt(x*x + y*y + z*z + w*w), sign);
                to.X = float(px);
                to.Y = float(py);
                to.Z = float(pz);
                to.RotX = float(x / divisor);
                to.RotY = float(y / divisor);
                to.RotZ = float(z / divisor);
                to.RotW = float(w / divisor);
                to.Entry = from.Entry;
                to.Scale = from.Scale;
                to.Dyes = from.Dyes;
                return true;
            }

            double C, S, HalfC, HalfS;
        };
    }

    bool Validate(std::vector<Part> const& parts)
    {
        if (parts.size() < 2 || parts.size() > MaxParts)
            return false;

        // Only backward references are legal. This also excludes separate
        // trees, cycles, self references and out-of-range parents.
        for (size_t i = 0; i < parts.size(); ++i)
        {
            Part const& part = parts[i];
            if (!ValidPose(part) || part.Parent > i || (!part.Parent && i))
                return false;
        }
        Part const& root = parts.front();
        return root.X == 0 && root.Y == 0 && root.Z == 0;
    }

    bool Capture(std::vector<Row> const& rows, std::vector<Part>& parts)
    {
        if (rows.size() < 2 || rows.size() > MaxParts || !ValidPose(rows.front()))
            return false;

        Row const& root = rows.front();
        Frame const frame(-Heading(root));
        std::unordered_map<uint64, uint32> index;
        std::vector<Part> captured;
        captured.reserve(rows.size());
        for (Row const& row : rows)
        {
            if (!row.Id || !ValidPose(row) || row.Owner != root.Owner || row.Map != root.Map
                || row.Phase != root.Phase || row.Layers != root.Layers || row.Service != root.Service)
                return false;
            Part& part = captured.emplace_back();
            if (row.ParentId)
            {
                auto parent = index.find(row.ParentId);
                if (parent == index.end())
                    return false;
                part.Parent = parent->second;
            }
            if (!index.emplace(row.Id, uint32(captured.size())).second
                || !frame.Apply(row, part, double(row.X) - root.X, double(row.Y) - root.Y, double(row.Z) - root.Z))
                return false;
        }
        if (!Validate(captured))
            return false;
        parts.swap(captured);
        return true;
    }

    bool Materialize(std::vector<Part> const& parts, float x, float y, float z, float yaw, std::vector<Row>& rows)
    {
        if (!Validate(parts) || !std::isfinite(yaw))
            return false;

        Frame const frame(yaw);
        std::vector<Row> placed;
        placed.reserve(parts.size());
        for (Part const& part : parts)
        {
            Row& row = placed.emplace_back();
            row.Id = placed.size();
            row.ParentId = part.Parent;
            if (!frame.Apply(part, row, part.X, part.Y, part.Z, x, y, z))
                return false;
        }
        rows.swap(placed);
        return true;
    }
}
