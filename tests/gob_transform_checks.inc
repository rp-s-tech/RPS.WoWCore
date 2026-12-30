// Included by test_gob_transforms.py in an isolated translation unit.
using namespace RoleplayCore::NobleNext;
using namespace GobGroupTransform;

static void checkScene()
{
    // World deltas from a common root. Model sizes do not scale these offsets.
    struct Pose { Position delta; QuaternionData q; float size; };
    Pose const scene[] = {
        {{}, {0, 0, .227133006f, .973864019f}, 1},
        {{-4.37097168f, -2.17901611f, .00450134f}, {0, 0, .597936988f, .801542997f}, .25f},
        {{-4.41296387f, -2.19601440f, .07810020f}, {0, 0, .154997006f, -.987914979f}, 1.75f},
        {{-4.36096191f, -2.09500122f, .06500053f}, {0, 0, -.804096997f, .594497979f}, .65f},
        {{-8.88201904f, -4.31802368f, -.06829834f}, {0, 0, .974467993f, -.224525005f}, 1},
        {{-6.63897705f, 2.22698975f, -.33309937f}, {3.71362e-8f, -2.66912e-8f, .848518014f, .529166996f}, 1},
        {{-2.13299561f, -6.61401367f, -.08369827f}, {3.85368e-10f, 6.18254e-10f, -.528971016f, .848640025f}, 1}
    };
    auto const root = scene[0].q;
    GobGroupRelativeSnapshot snap;
    std::unordered_map<uint64, Position> positions;
    std::unordered_map<uint64, QuaternionData> rotations;
    std::vector<uint64> order;
    std::unordered_map<uint64, MemberRelativeTransform> locals;
    for (uint32 i = 0; i < std::size(scene); ++i)
    {
        uint32 const id = i + 1;
        auto const& [delta, q, size] = scene[i];
        objects.rows[id].size = size;
        positions[id] = delta;
        rotations[id] = q;
        auto const legacy = ComputeRelative({}, root, delta, q, Version::Legacy);
        auto const rigid = ConvertRelative(legacy, root, Version::Legacy, Version::Rigid);
        snap.Members.push_back({id, id, rigid});
        if (i)
        {
            order.push_back(id);
            locals[id] = rigid;
            assert(PosNearlyEqual(MemberWorldPos({}, root, rigid), delta, 1e-5f, 1e-5f));
            assert(QuatNearlyEqual(MemberWorldRot(root, rigid, Version::Rigid), q, 2e-6f));
        }
    }

    // A quarter-turn about Z maps each delta to (-y, x, z), for all sizes.
    auto const turn = YawQuat(1.570796327f);
    GroupTransformPlan plan;
    std::string error;
    assert(BuildPlan(1, 0, 0, {3, 5, 2}, ComposeLocalDelta(turn, root), order, locals,
        positions, rotations, plan, error, Version::Rigid));
    assert(plan.Rows.size() == std::size(scene));
    for (auto const& row : plan.Rows)
    {
        auto const& [delta, q, size] = scene[row.SpawnId - 1];
        Position const expected(3 - delta.GetPositionY(), 5 + delta.GetPositionX(), 2 + delta.GetPositionZ());
        assert(PosNearlyEqual(row.NewWorld, expected, 1e-5f, 1e-5f));
        assert(QuatNearlyEqual(row.NewRotation, ComposeLocalDelta(turn, q), 2e-6f));
    }
    GobBlueprintRecord bp;
    bp.Id = 7;
    bp.Revision = 1;
    float const heading = 2 * std::atan2(root.z, root.w);
    auto const tilt = ComputeRelativeRotation(root, heading, Version::Rigid);
    bp.Members = SnapshotToMembers(snap, tilt);
    assert(spawnCountAllowed(bp));
    replace(bp, bp.Members);
}

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "near")
    {
        std::vector<std::pair<uint64, MemberRelativeTransform>> rows;
        for (uint64 member = 1; member <= 33; ++member)
            rows.emplace_back(member, MemberRelativeTransform{});
        AppendRelativeUpsertChunks(&RoleplayDatabase, 100, rows, false);
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "scene")
    {
        checkScene();
        return 0;
    }
    constexpr float angle = 1.57079632679f;
    constexpr float half = 0.70710678118f;
    QuaternionData const yaw(0, 0, half, half), pitch(0, half, 0, half);
    // Independent Hamilton products. A swap of operands flips the X component.
    QuaternionData const yawPitch(-.5f, .5f, .5f, .5f), pitchYaw(.5f, .5f, .5f, .5f);
    assert(QuatNearlyEqual(YawQuat(angle), yaw));
    assert(QuatNearlyEqual(ComposeLocalDelta(yaw, pitch), yawPitch));
    assert(QuatNearlyEqual(ApplyRootTilt(pitch, 0, angle, Version::Rigid), yawPitch));
    assert(QuatNearlyEqual(ApplyRootTilt(pitch, 0, angle, Version::Legacy), pitchYaw));

    // ZYX(90,30,0) with local (2,2,4) and Rx(60). A pure yaw cannot test
    // whether vertical displacements are rotated in the root's local frame.
    QuaternionData const tilted(-.18301270f, .18301270f, .68301270f, .68301270f);
    MemberRelativeTransform localTilt{2, 2, 4, .1f, {.5f, 0, 0, .8660254f}};
    auto const tiltedPos = MemberWorldPos({10, 20, 30, angle}, tilted, localTilt);
    assert(PosNearlyEqual(tiltedPos, {8, 23.7320508f, 32.4641016f, angle + .1f}, 1e-5f, 1e-5f));
    auto const turned = ApplyRootTilt(tilted, angle, 2 * angle, Version::Rigid);
    auto const turnedPos = MemberWorldPos({-5, 40, 12, 2 * angle}, turned, localTilt);
    assert(PosNearlyEqual(turnedPos, {-8.7320508f, 38, 14.4641016f, 2 * angle + .1f}, 1e-5f, 1e-5f));
    assert(QuatNearlyEqual(MemberWorldRot(turned, localTilt, Version::Rigid),
        {-.22414387f, .48296291f, .83651630f, .12940952f}, 1e-5f));

    Position const origin(10, 20, 30, angle), member(7, 22, 34, angle + .2f);
    for (Version version : {Version::Legacy, Version::Rigid})
    {
        Version const other = version == Version::Rigid ? Version::Legacy : Version::Rigid;
        auto const world = version == Version::Rigid ? yawPitch : pitchYaw;
        auto const local = ComputeRelative(origin, yaw, member, world, version);
        assert(QuatNearlyEqual(local.RelativeRotation, pitch, 1e-5f));
        assert(PosNearlyEqual(MemberWorldPos(origin, yaw, local), member, 1e-5f, 1e-5f));
        auto const stored = ConvertRelative(local, yaw, version, other);
        assert(QuatNearlyEqual(MemberWorldRot(yaw, stored, other), world, 1e-5f));
        assert(PosNearlyEqual(MemberWorldPos(origin, yaw, stored), member, 1e-5f, 1e-5f));
        auto const restored = ConvertRelative(stored, yaw, other, version);
        assert(QuatNearlyEqual(restored.RelativeRotation, pitch, 1e-5f));

        for (float factor : {.25f, 1.f, 2.5f})
        {
            auto relative = restored;
            scale(relative, factor);
            Position const target(-5, 40, 12, 0);
            Position const expected(-5 + 2 * factor, 40 + 3 * factor, 12 + 4 * factor, .2f);
            GroupTransformPlan plan;
            std::string error;
            assert(BuildPlan(1, 0, 0, target, {}, {2}, {{2, relative}}, {{1, origin}, {2, member}},
                {{1, yaw}, {2, world}}, plan, error, version));
            assert(plan.Rows.size() == 2 && PosNearlyEqual(plan.Rows[1].NewWorld, expected, 1e-5f, 1e-5f));
            assert(QuatNearlyEqual(plan.Rows[1].NewRotation, pitch, 1e-5f));
            assert(BuildPlan(1, 0, 1, origin, yaw, {2}, {{2, relative}}, {{1, origin}, {2, member}},
                {{1, yaw}, {2, world}}, plan, error, version));
            assert(plan.CrossMap && QuatNearlyEqual(plan.Rows[1].NewRotation, world, 1e-5f));
        }
    }

    static_assert(GOBGROUP_MAX_MEMBERS == 128);
    GobBlueprintRecord bp;
    assert(!spawnCountAllowed(bp));
    GroupTransformPlan plan;
    std::string error;
    for (uint32 i = 1; i <= 130; ++i)
    {
        plan.Rows.push_back({ .SpawnId = i });
        bp.Members.push_back({ .IsRoot = i == 1, .Entry = i });
        if (i >= 128)
        {
            assert(ValidatePlan(plan, error) == (i <= 129)); // root plus 128 members
            assert(spawnCountAllowed(bp) == (i <= 128));
            bp.Members.front().Entry = 0;
            assert(bp.HasVirtualRoot() && bp.PhysicalMemberCount() == i - 1);
            assert(spawnCountAllowed(bp) == (i <= 129));
            bp.Members.front().Entry = 1;
        }
    }
    assert(!ValidSize(0) && !ValidSize(-2) && !ValidSize(INFINITY) && !ValidSize(NAN));
    bp.Id = 7;
    bp.Revision = 1;
    bp.Members.resize(128);
    constexpr float sizes[] = {-1.f, .25f, 1.f, 2.5f};
    for (uint32 i = 0; i < bp.Members.size(); ++i)
    {
        bp.Members[i].SortOrder = i;
        bp.Members[i].Size = sizes[i % 4];
        assert(ValidSize(bp.Members[i].Size));
    }
    replace(bp, bp.Members);
}
