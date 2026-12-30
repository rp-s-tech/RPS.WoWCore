#include "RoleplayWorldDecorGraph.h"
#include "RoleplayWorldDecorPlan.h"
#include "catch2/catch_test_macros.hpp"

#include <cmath>
#include <limits>
#include <set>
#include <unordered_map>

namespace
{
    namespace Graph = RpsWorldDecor::Graph;
    using RpsWorldDecor::Store::Record;

    Record Object(uint64 id, uint64 parent = 0)
    {
        Record row;
        row.Id = id;
        row.Owner = 123;
        row.ParentId = parent;
        return row;
    }

    bool Close(double a, double b)
    {
        return std::abs(a - b) < 0.00001;
    }

    struct Scene
    {
        std::unordered_map<uint64, Record> Rows;
        std::unordered_map<uint64, Graph::Link> Edges;
        std::unordered_map<uint64, std::set<uint64>> Children;
        Graph::Plan Plan;

        Scene()
        {
            // 1 -> 2 -> 3, with an independent support 4.
            Rows.emplace(1, Object(1)).first->second.X = 10;
            Rows.emplace(2, Object(2, 1)).first->second.X = 12;
            Rows.emplace(3, Object(3, 2)).first->second.X = 15;
            Rows.emplace(4, Object(4)).first->second.X = 20;
            for (auto& [id, row] : Rows)
            {
                row.Entry = 900;
                row.Revision = 1;
                if (row.ParentId)
                {
                    Children[row.ParentId].insert(id);
                    REQUIRE(Graph::Relative(Rows.at(row.ParentId), row, Edges[id]));
                }
            }
        }

        bool Prepare(Record const& next, bool split = false, uint64 busy = 0, float limit = 500)
        {
            return Graph::Prepare(Rows, Edges, Children, next, split,
                [busy](uint64 id) { return id == busy; },
                [limit](Record const& row) { return row.X <= limit; }, Plan);
        }
    };
}

TEST_CASE("Reload preserves the saved attachment at large world coordinates", "[WorldDecor]")
{
    Record parent = Object(1);
    parent.X = -8441.3544921875f; parent.Y = 358.271240234375f; parent.Z = 135.6635284423828f;
    parent.RotZ = 0.609349191f; parent.RotW = 0.792901993f;
    Record child = Object(2, 1);
    child.X = -8438.517578125f; child.Y = 362.8554992675781f; child.Z = 137.22528076171875f;
    child.RotZ = -0.173634604f; child.RotW = 0.984810174f;
    Graph::Link const link{ parent.Id, 5.160032266794332, -1.561509795226394, 1.5617523193359373,
        0, 0, -0.737768482199126, 0.6750538250196035 };
    REQUIRE(Graph::Matches(parent, child, link));

    // Short FLOAT text in the old startup query would change the relative X by ~0.007 yards.
    parent.X = -8441.35f;
    child.X = -8438.52f;
    REQUIRE_FALSE(Graph::Matches(parent, child, link));
}

TEST_CASE("Decor follows a tilted parent in its local frame, independently of mesh scales", "[WorldDecor]")
{
    // Independent matrix fixture: parent Rz(90) Ry(30), child adds local Rx(60).
    Record parent = Object(1);
    parent.X = 10; parent.Y = 20; parent.Z = 30;
    parent.RotX = -0.183012702f; parent.RotY = 0.183012702f;
    parent.RotZ = 0.683012702f; parent.RotW = 0.683012702f;
    parent.Scale = 1.25f;
    Record child = Object(2, 1);
    child.X = 8; child.Y = 23.732050808f; child.Z = 32.464101615f;
    child.RotX = 0.183012702f; child.RotY = 0.5f;
    child.RotZ = 0.5f; child.RotW = 0.683012702f;
    child.Scale = 0.75f;
    child.Revision = 42;
    Graph::Link link;
    REQUIRE(Graph::Relative(parent, child, link));
    REQUIRE(link.ParentId == parent.Id);
    REQUIRE(Close(link.X, 2));
    REQUIRE(Close(link.Y, 2));
    REQUIRE(Close(link.Z, 4));
    REQUIRE(Close(link.RotX, 0.5));
    REQUIRE(Close(link.RotY, 0));
    REQUIRE(Close(link.RotZ, 0));
    REQUIRE(Close(link.RotW, 0.866025404));
    REQUIRE(Graph::Matches(parent, child, link));

    Record moved = parent;
    moved.X = -5; moved.Y = 40; moved.Z = 12;
    moved.RotX = -0.258819045f; moved.RotY = 0;
    moved.RotZ = 0.965925826f; moved.RotW = 0; // Rz(180) Ry(30)
    moved.Scale = 3;
    REQUIRE(Graph::Apply(moved, link, child));
    REQUIRE(Close(child.X, -8.732050808));
    REQUIRE(Close(child.Y, 38));
    REQUIRE(Close(child.Z, 14.464101615));
    REQUIRE(Close(child.RotX, -0.224143868));
    REQUIRE(Close(child.RotY, 0.482962913));
    REQUIRE(Close(child.RotZ, 0.836516304));
    REQUIRE(Close(child.RotW, 0.129409523));
    REQUIRE(child.Scale == 0.75f);
    REQUIRE(child.ParentId == 1);
    REQUIRE(child.Revision == 42);
    REQUIRE(Graph::Matches(moved, child, link));
    REQUIRE_FALSE(Graph::Matches(parent, child, link));

    child.RotX *= -1; child.RotY *= -1; child.RotZ *= -1; child.RotW *= -1;
    REQUIRE(Graph::Matches(moved, child, link));
    child.RotX *= -1;
    REQUIRE_FALSE(Graph::Matches(moved, child, link));
    REQUIRE(Graph::Apply(parent, link, child));
    REQUIRE(Close(child.X, 8));
    REQUIRE(Close(child.Y, 23.732050808));
    REQUIRE(Close(child.Z, 32.464101615));
    REQUIRE(Graph::Matches(parent, child, link));
}

TEST_CASE("Invalid decor transforms leave outputs intact", "[WorldDecor]")
{
    Record parent = Object(1);
    Record child = Object(2, 1);
    child.X = 10;
    Graph::Link link;
    REQUIRE_FALSE(Graph::Apply(parent, link, child));
    REQUIRE_FALSE(Graph::Relative(parent, parent, link));
    link.ParentId = 1;
    link.RotW = 0;
    REQUIRE_FALSE(Graph::Apply(parent, link, child));
    link.RotW = 1;
    link.X = std::numeric_limits<double>::max();
    REQUIRE_FALSE(Graph::Apply(parent, link, child));
    link.X = std::numeric_limits<double>::quiet_NaN();
    REQUIRE_FALSE(Graph::Matches(parent, child, link));
    REQUIRE(child.X == 10);
    parent.RotW = 2;
    REQUIRE_FALSE(Graph::Relative(parent, child, link));
    REQUIRE(std::isnan(link.X));
    parent.RotW = 1;
    child.Z = std::numeric_limits<float>::infinity();
    REQUIRE_FALSE(Graph::Relative(parent, child, link));
}

TEST_CASE("Decor forest checks every component and exact placement scope without recursion", "[WorldDecor]")
{
    std::unordered_map<uint64, Record> rows;
    REQUIRE(Graph::Forest(rows));
    rows.emplace(1, Object(1));
    rows.emplace(2, Object(2, 1));
    rows.emplace(3, Object(3, 1));
    rows.emplace(4, Object(4));
    REQUIRE(Graph::Forest(rows));
    rows.at(4).ParentId = 4;
    REQUIRE_FALSE(Graph::Forest(rows));
    rows.at(4).ParentId = 5;
    REQUIRE_FALSE(Graph::Forest(rows));
    rows.at(4).ParentId = 0;
    rows.at(2).Owner++;
    REQUIRE_FALSE(Graph::Forest(rows));
    rows.at(2) = Object(2, 1);
    rows.at(2).Map++;
    REQUIRE_FALSE(Graph::Forest(rows));
    rows.at(2) = Object(2, 1);
    rows.at(2).Phase++;
    REQUIRE_FALSE(Graph::Forest(rows));
    rows.at(2) = Object(2, 1);
    rows.at(2).Layers = 3;
    REQUIRE_FALSE(Graph::Forest(rows));
    rows.at(2) = Object(2, 1);
    for (uint64 id = 5; id <= 10000; ++id)
        rows.emplace(id, Object(id, id - 1));
    REQUIRE(Graph::Forest(rows));
    rows.at(4).ParentId = 10000;
    REQUIRE_FALSE(Graph::Forest(rows));
}

TEST_CASE("Decor plan propagates a rigid move down the chain and checks the final positions", "[WorldDecor]")
{
    Scene scene;
    Record next = scene.Rows.at(1);
    next.X = 30;
    REQUIRE_FALSE(scene.Prepare(next, false, 3));
    REQUIRE_FALSE(scene.Prepare(next, false, 0, 34));
    REQUIRE(scene.Prepare(next));
    REQUIRE(scene.Plan.Followers.size() == 2);
    REQUIRE(scene.Plan.Followers[0].Id == 2);
    REQUIRE(Close(scene.Plan.Followers[0].X, 32));
    REQUIRE(scene.Plan.Followers[1].Id == 3);
    REQUIRE(Close(scene.Plan.Followers[1].X, 35));
    REQUIRE(scene.Plan.Followers[1].Scale == 1);
    REQUIRE(scene.Plan.ResizedLinks.empty());
    REQUIRE(scene.Plan.Locks.contains(3));
    REQUIRE_FALSE(scene.Plan.Locks.contains(4));
    REQUIRE(scene.Rows.at(3).X == 15);
}

TEST_CASE("Resizing a support changes direct offsets only and round-trips after a reload", "[WorldDecor]")
{
    Scene scene;
    Record& middle = scene.Rows.at(2);
    middle.Scale = 0.75f;
    middle.Y = -2;
    middle.Z = 1.5f;
    REQUIRE(Graph::Relative(scene.Rows.at(1), middle, scene.Edges.at(2)));
    REQUIRE(Graph::Relative(middle, scene.Rows.at(3), scene.Edges.at(3)));
    Record root = scene.Rows.at(1);
    root.Scale = 2;
    // Both the immediate child (14) and the grandchild (17) must fit.
    REQUIRE_FALSE(scene.Prepare(root, false, 0, 13));
    REQUIRE_FALSE(scene.Prepare(root, false, 0, 16));
    REQUIRE(scene.Plan.ResizedLinks.empty());
    REQUIRE(scene.Prepare(root));
    REQUIRE(scene.Plan.ResizedLinks.size() == 1);
    auto const& edge = scene.Plan.ResizedLinks.at(2);
    REQUIRE(edge.ParentId == 1);
    REQUIRE(Close(edge.X, 4));
    REQUIRE(Close(edge.Y, -4));
    REQUIRE(Close(edge.Z, 3));
    REQUIRE(scene.Plan.Followers.size() == 2);
    auto const& child = scene.Plan.Followers[0];
    auto const& leaf = scene.Plan.Followers[1];
    REQUIRE(Close(child.X, 14));
    REQUIRE(Close(child.Y, -4));
    REQUIRE(Close(child.Z, 3));
    REQUIRE(Close(child.Scale, 0.75));
    REQUIRE(Close(leaf.X, 17));
    REQUIRE(Close(leaf.Y, -2));
    REQUIRE(Close(leaf.Z, 1.5));
    REQUIRE(Close(leaf.Scale, 1));
    REQUIRE(Graph::Matches(root, child, edge));
    REQUIRE(Graph::Matches(child, leaf, scene.Edges.at(3)));
    REQUIRE(Close(scene.Edges.at(2).X, 2));
    REQUIRE(Close(scene.Rows.at(2).X, 12));

    scene.Rows.at(1) = root;
    scene.Rows.at(2) = child;
    scene.Rows.at(3) = leaf;
    scene.Edges.at(2) = edge;
    root.Scale = 1;
    REQUIRE(scene.Prepare(root));
    REQUIRE(Close(scene.Plan.ResizedLinks.at(2).X, 2));
    REQUIRE(Close(scene.Plan.Followers[0].X, 12));
    REQUIRE(Close(scene.Plan.Followers[0].Y, -2));
    REQUIRE(Close(scene.Plan.Followers[0].Z, 1.5));
    REQUIRE(Close(scene.Plan.Followers[1].X, 15));
    REQUIRE(Close(scene.Plan.Followers[1].Y, 0));
    REQUIRE(Close(scene.Plan.Followers[1].Z, 0));
}

TEST_CASE("Resizing and rotating the middle keeps its parent and carries just its own children", "[WorldDecor]")
{
    Scene scene;
    Record middle = scene.Rows.at(2);
    middle.Scale = 0.5f;
    middle.RotZ = 0.70710678f;
    middle.RotW = 0.70710678f;
    REQUIRE(scene.Prepare(middle));
    REQUIRE(Graph::Matches(scene.Rows.at(1), middle, scene.Plan.Attachment));
    REQUIRE(scene.Plan.ResizedLinks.size() == 1);
    REQUIRE(Close(scene.Plan.ResizedLinks.at(3).X, 1.5));
    REQUIRE(scene.Plan.Followers.size() == 1);
    auto const& leaf = scene.Plan.Followers[0];
    REQUIRE(Graph::Matches(middle, leaf, scene.Plan.ResizedLinks.at(3)));
    REQUIRE(Close(leaf.X, 12));
    REQUIRE(Close(leaf.Y, 1.5));
    REQUIRE(Close(leaf.Scale, 1));
    REQUIRE(Close(scene.Rows.at(1).X, 10));
    REQUIRE(Close(scene.Edges.at(3).X, 3));
}

TEST_CASE("Every drag sample starts from the committed tree and cancellation leaves both branches intact", "[WorldDecor]")
{
    Scene scene;
    // A -> B -> C and A -> D -> E. Use map-sized coordinates and different
    // absolute scales so accumulated rounding or inherited scale is visible.
    scene.Rows.at(1) = { .Id = 1, .Owner = 123, .X = -8440, .Y = 360, .Z = 135, .Scale = 2, .Revision = 1 };
    scene.Rows.at(2) = { .Id = 2, .Owner = 123, .X = -8436, .Y = 358, .Z = 137, .Scale = 0.5f, .Revision = 1, .ParentId = 1 };
    scene.Rows.at(3) = { .Id = 3, .Owner = 123, .X = -8435, .Y = 358, .Z = 137,
        .RotX = 0.5f, .RotW = 0.8660254f, .Revision = 1, .ParentId = 2 };
    scene.Rows.at(4) = { .Id = 4, .Owner = 123, .X = -8442, .Y = 364, .Z = 135, .Scale = 1.5f, .Revision = 1, .ParentId = 1 };
    scene.Rows[5] = { .Id = 5, .Owner = 123, .X = -8442, .Y = 364, .Z = 136, .Revision = 1, .ParentId = 4 };
    for (auto& [id, row] : scene.Rows)
    {
        row.Entry = 900;
        if (row.ParentId)
        {
            scene.Children[row.ParentId].insert(id);
            REQUIRE(Graph::Relative(scene.Rows.at(row.ParentId), row, scene.Edges[id]));
        }
    }

    Record const start = scene.Rows.at(1);
    for (int step = 0; step <= 120; ++step)
    {
        double const t = step / 120.0;
        double const angle = std::acos(-1.0) * t / 2;
        double const s = std::sin(angle / 2), c = std::cos(angle / 2);
        Record root = start;
        root.X += float(20 * t);
        root.Y -= float(25 * t);
        root.Z += float(t);
        root.Scale += float(t);
        root.RotZ = float(s);
        root.RotW = float(c);
        REQUIRE(scene.Prepare(root));
        REQUIRE(scene.Plan.Followers.size() == 4);
        REQUIRE(scene.Plan.ResizedLinks.size() == (step ? 2 : 0));

        // Independent planar rotation of the original offsets. Only A's
        // contact points grow. C and E retain their distance from B and D.
        double const k = 1 + t / 2;
        std::unordered_map<uint64, Record const*> moved;
        for (auto const& item : scene.Plan.Followers)
            moved.emplace(item.Id, &item);
        REQUIRE(moved.size() == 4);
        auto check = [&](uint64 id, double x, double y, double z)
        {
            auto const& item = *moved.at(id);
            double const dx = item.X - root.X - (x * std::cos(angle) - y * std::sin(angle));
            double const dy = item.Y - root.Y - (x * std::sin(angle) + y * std::cos(angle));
            REQUIRE(std::hypot(dx, dy, item.Z - root.Z - z) <= 0.002);
            REQUIRE(item.Scale == scene.Rows.at(id).Scale);
            REQUIRE(item.ParentId == scene.Rows.at(id).ParentId);
            REQUIRE(item.Revision == 1);
            // C has an additional local Rx(60 degrees). Check q and -q alike.
            double const a = id == 3 ? 0.5 : 0.0, b = id == 3 ? std::sqrt(0.75) : 1.0;
            double const sign = item.RotW < 0 ? -1.0 : 1.0;
            REQUIRE(Close(item.RotX, sign * c * a));
            REQUIRE(Close(item.RotY, sign * s * a));
            REQUIRE(Close(item.RotZ, sign * s * b));
            REQUIRE(Close(item.RotW, sign * c * b));
        };
        check(2, 4 * k, -2 * k, 2 * k);
        check(3, 4 * k + 1, -2 * k, 2 * k);
        check(4, -2 * k, 4 * k, 0);
        check(5, -2 * k, 4 * k, 1);
    }

    // Dropping the plan models cancellation before any storage publication.
    // A new drag of B must start from the original C and leave D -> E alone.
    scene.Plan = {};
    Record middle = scene.Rows.at(2);
    middle.X += 3;
    REQUIRE(scene.Prepare(middle));
    REQUIRE(scene.Plan.Followers.size() == 1);
    REQUIRE(scene.Plan.Followers.front().Id == 3);
    REQUIRE(scene.Plan.Followers.front().X == -8432);
    REQUIRE_FALSE(scene.Plan.Locks.contains(4));
    REQUIRE_FALSE(scene.Plan.Locks.contains(5));
    REQUIRE(scene.Rows.at(1).X == -8440);
    REQUIRE(scene.Rows.at(1).Scale == 2);
    for (auto const& [id, link] : scene.Edges)
        REQUIRE(Graph::Matches(scene.Rows.at(link.ParentId), scene.Rows.at(id), link));
}

TEST_CASE("Editor recreates the support before its children even with reverse grid order", "[WorldDecor]")
{
    Scene scene;
    std::unordered_map<uint64, Record const*> batch;
    std::vector<uint64> shown;
    auto visit = [&](Record const& row) { shown.push_back(row.Id); };
    for (uint64 id : { 3, 2, 1 })
        batch.emplace(id, &scene.Rows.at(id));
    Graph::VisitParentFirst(batch, visit);
    REQUIRE((shown == std::vector<uint64>{ 1, 2, 3 }));

    // Missing root: only project loaded objects. The middle item can still
    // act as a private anchor for its own children.
    shown.clear();
    batch.erase(1);
    Graph::VisitParentFirst(batch, visit);
    REQUIRE((shown == std::vector<uint64>{ 2, 3 }));

    // Detaching the middle does not detach its descendants.
    shown.clear();
    scene.Rows.at(2).ParentId = 0;
    Graph::VisitParentFirst(batch, visit);
    REQUIRE((shown == std::vector<uint64>{ 2, 3 }));
}

TEST_CASE("Decor plan rejects cycles and locks both supports on reparent", "[WorldDecor]")
{
    Scene scene;
    Record next = scene.Rows.at(2);
    next.ParentId = 3;
    REQUIRE_FALSE(scene.Prepare(next));
    next.ParentId = 99;
    REQUIRE_FALSE(scene.Prepare(next));
    next.ParentId = 4;
    REQUIRE_FALSE(scene.Prepare(next, false, 1));
    REQUIRE_FALSE(scene.Prepare(next, false, 4));
    scene.Rows.at(4).Owner++;
    REQUIRE_FALSE(scene.Prepare(next));
    scene.Rows.at(4).Owner--;
    REQUIRE(scene.Prepare(next));
    REQUIRE(scene.Plan.Attachment.ParentId == 4);
    REQUIRE(Close(scene.Plan.Attachment.X, -8));
    REQUIRE(scene.Plan.Locks.contains(1));
    REQUIRE(scene.Plan.Locks.contains(4));
}

TEST_CASE("A new attachment locks the entire path and a refused edit leaves the previous plan intact", "[WorldDecor]")
{
    Scene scene;
    Record added = Object(5, 3);
    added.Entry = 900;
    added.X = 16;
    REQUIRE_FALSE(scene.Prepare(added, false, 1));
    REQUIRE(scene.Prepare(added));
    REQUIRE(scene.Plan.Locks.size() == 4);
    REQUIRE(scene.Plan.Locks.contains(1));
    REQUIRE(scene.Plan.Attachment.ParentId == 3);
    REQUIRE(Close(scene.Plan.Attachment.X, 1));

    Record next = scene.Rows.at(1);
    ++next.Revision;
    REQUIRE_FALSE(scene.Prepare(next));
    --next.Revision;
    scene.Rows.at(3).Revision = std::numeric_limits<uint64>::max();
    REQUIRE_FALSE(scene.Prepare(next));
    scene.Rows.at(3).Revision = 1;
    scene.Edges.erase(3);
    REQUIRE_FALSE(scene.Prepare(next));
    REQUIRE(scene.Plan.Attachment.ParentId == 3);
    REQUIRE(scene.Plan.Followers.empty());
}

TEST_CASE("A default split detaches direct children in place and preserves their subtrees", "[WorldDecor]")
{
    Scene scene;
    REQUIRE_FALSE(scene.Prepare(scene.Rows.at(2), true));
    REQUIRE_FALSE(scene.Prepare(scene.Rows.at(1), true, 2));
    REQUIRE(scene.Prepare(scene.Rows.at(1), true));
    REQUIRE(scene.Plan.Attachment.ParentId == 0);
    REQUIRE(scene.Plan.Followers.size() == 1);
    Record const& detached = scene.Plan.Followers.front();
    REQUIRE(detached.Id == 2);
    REQUIRE(detached.ParentId == 0);
    REQUIRE(Close(detached.X, 12));
    REQUIRE(Graph::Matches(detached, scene.Rows.at(3), scene.Edges.at(3)));
}

TEST_CASE("Removing a decor dissolves the entire tree only at its original root", "[WorldDecor]")
{
    Scene scene;
    // 1 -> 2 -> 3 -> 5, 1 -> 6, and the independent support 4.
    scene.Rows[5] = { .Id = 5, .Owner = 123, .Entry = 900, .X = 17, .Y = -7, .Z = 3.25f,
        .RotX = 0.5f, .RotY = -0.5f, .RotZ = 0.5f, .RotW = 0.5f, .Scale = 1.75f, .Revision = 42, .ParentId = 3 };
    scene.Rows[6] = { .Id = 6, .Owner = 123, .Entry = 900, .X = 8, .Revision = 2, .ParentId = 1 };
    for (uint64 id : { 5, 6 })
    {
        Record const& row = scene.Rows.at(id);
        scene.Children[row.ParentId].insert(id);
        REQUIRE(Graph::Relative(scene.Rows.at(row.ParentId), row, scene.Edges[id]));
    }

    auto prepareRemoval = [&](uint64 id, uint64 busy = 0, uint64 denied = 0)
    {
        Record next = scene.Rows.at(id);
        next.ParentId = 0;
        return Graph::Prepare(scene.Rows, scene.Edges, scene.Children, next, true,
            [busy](uint64 other) { return other == busy; },
            [denied](Record const& row) { return row.Id != denied; }, scene.Plan, true);
    };

    SECTION("All descendants detach in their exact world poses before the store advances revisions")
    {
        REQUIRE(prepareRemoval(1));
        REQUIRE((scene.Plan.Locks == std::set<uint64>{ 1, 2, 3, 5, 6 }));
        REQUIRE(scene.Plan.Attachment.ParentId == 0);
        REQUIRE(scene.Plan.ResizedLinks.empty());
        std::set<uint64> detached;
        for (Record const& row : scene.Plan.Followers)
        {
            REQUIRE(detached.insert(row.Id).second);
            Record const& original = scene.Rows.at(row.Id);
            REQUIRE(original.ParentId != 0);
            REQUIRE(row.ParentId == 0);
            REQUIRE(row.X == original.X);
            REQUIRE(row.Y == original.Y);
            REQUIRE(row.Z == original.Z);
            REQUIRE(row.RotX == original.RotX);
            REQUIRE(row.RotY == original.RotY);
            REQUIRE(row.RotZ == original.RotZ);
            REQUIRE(row.RotW == original.RotW);
            REQUIRE(row.Scale == original.Scale);
            REQUIRE(row.Revision == original.Revision);
        }
        REQUIRE((detached == std::set<uint64>{ 2, 3, 5, 6 }));
    }

    SECTION("Interior removal cuts only incident edges and leaves other branches alone")
    {
        REQUIRE_FALSE(prepareRemoval(2, 1));
        REQUIRE_FALSE(prepareRemoval(2, 3));
        REQUIRE_FALSE(prepareRemoval(2, 0, 3));
        REQUIRE(prepareRemoval(2, 5, 6));
        REQUIRE((scene.Plan.Locks == std::set<uint64>{ 1, 2, 3 }));
        REQUIRE(scene.Plan.Attachment.ParentId == 0);
        REQUIRE(scene.Plan.Followers.size() == 1);
        Record const& child = scene.Plan.Followers.front();
        REQUIRE(child.Id == 3);
        REQUIRE(child.ParentId == 0);
        REQUIRE(Graph::Matches(child, scene.Rows.at(5), scene.Edges.at(5)));
        REQUIRE(Graph::Matches(scene.Rows.at(1), scene.Rows.at(6), scene.Edges.at(6)));
    }

    SECTION("A rejected deep descendant preserves the previous leaf removal plan")
    {
        REQUIRE(prepareRemoval(6));
        REQUIRE_FALSE(prepareRemoval(1, 5));
        REQUIRE_FALSE(prepareRemoval(1, 0, 5));
        scene.Rows.at(5).Revision = std::numeric_limits<uint64>::max();
        REQUIRE_FALSE(prepareRemoval(1));
        REQUIRE((scene.Plan.Locks == std::set<uint64>{ 1, 6 }));
        REQUIRE(scene.Plan.Followers.empty());
        REQUIRE(scene.Rows.at(5).ParentId == 3);
    }
}
