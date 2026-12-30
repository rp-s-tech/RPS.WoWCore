// Included in the same standalone probe as the GobGroup / GobBlueprint tests.
#include "RoleplayWorldDecorGraph.cpp"

using namespace RoleplayCore::NobleNext;
using namespace GobGroupTransform;
namespace Graph = RpsWorldDecor::Graph;
struct Row : RpsWorldDecor::Store::Record
{
    float Facing = 0;
};
using Scene = std::unordered_map<uint64, Row>;
using Quat = boost::math::quaternion<double>;

static Position Point(Row const& row)
{
    return {row.X, row.Y, row.Z, row.Facing};
}

static QuaternionData Rotation(Row const& row)
{
    return {row.RotX, row.RotY, row.RotZ, row.RotW};
}

static Quat Hamilton(Row const& row)
{
    Quat const q(row.RotW, row.RotX, row.RotY, row.RotZ);
    return q / std::sqrt(norm(q));
}

static Scene Fixture(uint64 count)
{
    Scene rows;
    for (uint64 i = 1; i <= count; ++i)
    {
        Row& r = rows[i];
        r.Id = i;
        r.ParentId = i == 1 ? 0 : (i == 2 ? 1 : 2);
        r.Owner = 81;
        r.Layers = 3;
        r.Entry = 100 + i % 3;
        r.X = -8429.125f + .5f * i;
        r.Y = -387.25f - .125f * (i % 7);
        r.Z = -135.5f + .375f * (i % 9);
        r.Scale = .25f + .375f * (i % 5);
        // Independent GO facing, deliberately not the model's yaw.
        r.Facing = Position::NormalizeOrientation(i == 1 ? 6.1f : .07f * i);
        auto q = Unitize({.36f, -.21f * (i % 4), .14f * (i % 7), i % 2 ? .82f : -.75f});
        r.RotX = q.x;
        r.RotY = q.y;
        r.RotZ = q.z;
        r.RotW = q.w;
    }
    return rows;
}

static void CheckTree(Scene const& rows)
{
    assert(Graph::Forest(rows));
    for (auto const& [id, r] : rows)
    {
        if (id == 1)
            continue;
        auto const& parent = rows.at(id == 2 ? 1 : 2);
        Graph::Link local;
        assert(Graph::Relative(parent, r, local));
        assert(local.ParentId == r.ParentId);
        assert(Graph::Matches(parent, r, local));
        Row restored = r;
        restored.X = restored.Y = restored.Z = restored.RotW = 0;
        assert(Graph::Apply(parent, local, restored));
        assert(PosNearlyEqual(Point(restored), Point(r), .002f, 1e-5f));
        assert(QuatNearlyEqual(Rotation(restored), Rotation(r), 1e-5f));
        assert(restored.Scale == r.Scale);
    }
}

static Scene Exchange(Scene const& scene, Version version, bool move)
{
    auto const& root = scene.at(1);
    auto const q = Rotation(root);
    auto const p = Point(root);
    float const factor = move ? 1.5f : 1.f;
    GobGroupRelativeSnapshot snap;
    std::unordered_map<uint64, Position> positions;
    std::unordered_map<uint64, QuaternionData> rotations;
    std::unordered_map<uint64, MemberRelativeTransform> locals;
    std::vector<uint64> members;
    for (uint64 id = 1; id <= scene.size(); ++id)
    {
        auto const& row = scene.at(id);
        positions[id] = Point(row);
        rotations[id] = Rotation(row);
        // Live poses use the configured convention. World persists Legacy.
        auto rel = ComputeRelative(p, q, Point(row), Rotation(row), version);
        auto db = ConvertRelative(rel, q, version, Version::Legacy);
        auto loaded = ConvertRelative(db, q, Version::Legacy, version);
        objects.rows[id].size = row.Scale;
        snap.Members.push_back({id, row.Entry, loaded});
        if (id != 1)
        {
            members.push_back(id);
            scale(loaded, factor);
            locals[id] = loaded;
        }
    }
    auto const parts = SnapshotToMembers(snap, ComputeRelativeRotation(q, p.GetOrientation(), version));
    assert(parts.size() == scene.size());
    for (auto const& part : parts)
    {
        auto const& row = scene.at(part.SortOrder + 1);
        assert(part.Size == row.Scale && part.Entry == row.Entry);
        if (part.IsRoot)
            assert(QuatNearlyEqual(MemberWorldRot(YawQuat(p.GetOrientation()), part.Relative, version), q, 1e-5f));
        else
        {
            assert(PosNearlyEqual(MemberWorldPos(p, q, part.Relative), Point(row), .002f, 1e-5f));
            assert(QuatNearlyEqual(MemberWorldRot(q, part.Relative, version), Rotation(row), 1e-5f));
        }
    }

    Position const dest = move ? Position(-542.5f, -411.25f, -17.5f, .31f) : p;
    auto const turn = move ? ComposeLocalDelta(YawQuat(float(M_PI_2)), q) : q;
    GroupTransformPlan plan;
    std::string error;
    bool ok = BuildPlan(1, 0, 0, dest, turn, members, locals, positions, rotations, plan, error, version);
    if (scene.size() > 129)
    {
        assert(!ok && error.find("max group size") != std::string::npos);
        return {};
    }
    assert(ok && plan.Rows.size() == scene.size());
    Scene result = scene;
    for (auto const& change : plan.Rows)
    {
        Row& row = result.at(change.SpawnId);
        row.X = change.NewWorld.GetPositionX();
        row.Y = change.NewWorld.GetPositionY();
        row.Z = change.NewWorld.GetPositionZ();
        row.Facing = change.NewWorld.GetOrientation();
        row.RotX = change.NewRotation.x;
        row.RotY = change.NewRotation.y;
        row.RotZ = change.NewRotation.z;
        row.RotW = change.NewRotation.w;
        row.Scale = parts[change.SpawnId - 1].Size * factor;
        auto const facing = dest.GetOrientation() + positions.at(row.Id).GetOrientation() - p.GetOrientation();
        assert(PosNearlyEqual(change.NewWorld, {row.X, row.Y, row.Z, facing}, .002f, 1e-5f));
    }
    CheckTree(result);
    return result;
}

int main(int argc, char** argv)
{
    assert(argc == 3);
    Version const version = std::string_view(argv[1]) == "rigid" ? Version::Rigid : Version::Legacy;
    auto const original = Fixture(std::stoul(argv[2]));
    CheckTree(original);
    auto scene = Exchange(original, version, true);
    if (original.size() > 129)
        return 0;
    auto const& root = original.at(1);
    auto const pivot = Hamilton(root);
    Quat const turn = Quat(1, 0, 0, 1) / std::sqrt(2.);
    for (int pass = 0; pass <= 10; ++pass)
    {
        for (auto const& [id, src] : original)
        {
            auto const& out = scene.at(id);
            // Independent quarter turn around world Z. Both formats rotate
            // offsets rigidly but differ in their multiplication order.
            assert(std::abs(out.X - (-542.5 - 1.5 * (src.Y - root.Y))) < .002);
            assert(std::abs(out.Y - (-411.25 + 1.5 * (src.X - root.X))) < .002);
            assert(std::abs(out.Z - (-17.5 + 1.5 * (src.Z - root.Z))) < .002);
            auto expected = version == Version::Rigid ? turn * Hamilton(src)
                : Hamilton(src) * conj(pivot) * turn * pivot;
            auto actual = Hamilton(out);
            assert(std::min(norm(actual - expected), norm(actual + expected)) < 1e-10);
            assert(out.Scale == src.Scale * 1.5f);
            assert(out.ParentId == src.ParentId);
        }
        if (pass < 10)
            scene = Exchange(scene, version, false);
    }
}
