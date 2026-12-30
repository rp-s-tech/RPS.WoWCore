"""Exercise the WORLD login and resume callbacks with a delayed client and DB."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SERVER = Path(__file__).resolve().parents[1] / "src/server"
GAME = SERVER / "game"
COMPILER = shutil.which("cl.exe") or shutil.which("g++") or shutil.which("clang++")


def section(path, start, end):
    source = (GAME / path).read_text(encoding="utf-8")
    begin = source.index(start)
    return source[begin:source.index(end, begin)]


PROPERTY = "RolePlay/RoleplayProperty.cpp"
MARKET = "RolePlay/RoleplayPropertyMarket.cpp"
ACCESS = "RolePlay/RoleplayPropertyAccess.cpp"
HANDLER = "Handlers/CharacterHandler.cpp"
PROBE = r"""
#include "RoleplayProperty.h"
#include <cassert>
#include <chrono>
#include <functional>
#include <map>
#include <set>
#include <shared_mutex>
#include <string>
#include <utility>
#define TC_LOG_DEBUG(...) ((void)0)
#define TC_LOG_INFO(...) ((void)0)
using namespace std::chrono_literals;
struct Clock : std::chrono::steady_clock {
    static inline time_point time{};
    static time_point now() { return time; }
};
enum class HighGuid { Player };
struct ObjectGuid {
    using LowType = uint64;
    uint64 id;
    template<HighGuid> static ObjectGuid Create(uint64 n) { return {n}; }
    uint64 GetCounter() const { return id; }
    bool operator<(ObjectGuid right) const { return id < right.id; }
};
#include "RoleplayPropertyAccessPolicy.h"
struct Group { bool IsMember(ObjectGuid) const { return true; } };
struct Cache { uint64 GetCharacterGuildIdByGuid(ObjectGuid) const { return 0; } } cache;
Cache* sCharacterCache = &cache;
namespace rbac {
    constexpr uint32 RBAC_PERM_RPS_PROPERTY_VISIT = 3106;
    struct RBACData {
        bool staff = false;
        bool HasPermission(uint32 id) const { return staff && id == RBAC_PERM_RPS_PROPERTY_VISIT; }
    };
}
namespace WorldPackets::Character {
    struct LoadingScreenNotify { int32 MapID; bool Showing; };
}
struct WorldSession {
    Player* player = nullptr;
    bool logout = false, districts = true;
    uint32 account = 10;
    rbac::RBACData permissions;
    auto GetRBACData() const { return &permissions; }
    bool isLogingOut() const { return logout; }
    bool PlayerDisconnected() const { return false; }
    std::map<uint32, int> _pendingTimeSyncRequests;
    struct { void Clear() {} } m_playerLoading;
    bool PlayerLogout() const { return logout; }
    uint32 GetAccountId() const { return account; }
    Player* GetPlayer() { return player; }
    bool UsesRpsWorldDistricts() const { return districts; }
    void HandleLoadScreenOpcode(WorldPackets::Character::LoadingScreenNotify&);
    // TIME_SYNC
};
namespace RpsWorldDecor::Plot {
    bool IsClientMap(int32 map) { return map == 6063; }
    uint32 ClientMap(uint32 map) { return map == 0 ? 6063 : 0; }
}
namespace RpsWorldDecor::View {
    // WIRE_MAP
}
struct Player {
    ObjectGuid guid{1};
    mutable WorldSession session;
    std::shared_ptr<Player> login{this, [](Player*) {}};
    uint32 map = 0, instance = 0;
    int visits = 0, packets = 0;
    bool teleport = false, combat = false, world = true, online = true;
    bool gm = false;
    bool IsGameMaster() const { return gm; }
    Group const* GetGroup() const { return nullptr; }
    uint64 GetGuildId() const { return 0; }
    float distance = 0;
    Player() {
        session.player = this;
        session._pendingTimeSyncRequests[WorldSession::SPECIAL_INIT_ACTIVE_MOVER_TIME_SYNC_COUNTER] = 1;
    }
    std::weak_ptr<Player> GetWeakPtr() const { return login; }
    ObjectGuid GetGUID() const { return guid; }
    WorldSession* GetSession() const { return &session; }
    bool IsInWorld() const { return online; }
    bool IsBeingTeleported() const { return teleport; }
    bool IsWorldMap() const { return world; }
    bool IsInFlight() const { return false; }
    bool IsInCombat() const { return combat; }
    bool IsAlive() const { return true; }
    bool GetTransport() const { return false; }
    Player const* GetMap() const { return this; }
    uint32 GetInstanceId() const { return instance; }
    uint32 GetMapId() const { return map; }
    uint64 GetActivePropertyId() const { return 0; }
    float GetExactDist(Position const*) const { return distance; }
    void SendInitialPacketsAfterAddToMap() { ++packets; }
    void VisitProperty(RpsProperty::Visit const& visit) {
        assert(visit.PropertyId == 42 && visit.ResumeAt && visit.ResumeAt->x == 8);
        if (!RpsProperty::CanVisit(*this, visit, false))
            return;
        ++visits;
        RpsProperty::CancelResume(*this);
    }
    void screen(int32 id, bool showing) {
        WorldPackets::Character::LoadingScreenNotify packet{id, showing};
        session.HandleLoadScreenOpcode(packet);
    }
};
namespace ObjectAccessor {
    Player* active = nullptr;
    Player* FindConnectedPlayer(ObjectGuid) { return active; }
}
struct Field {
    uint32 n = 0;
    uint64 GetUInt64() const { return n; }
    uint32 GetUInt32() const { return n; }
    uint8 GetUInt8() const { return uint8(n); }
    float GetFloat() const { return float(n); }
};
struct Row {
    Field fields[14]{{42},{3},{7},{10},{0},{5001},{8}};
    Field* Fetch() { return fields; }
} row;
using QueryResult = Row*;
using Callback = std::function<void(QueryResult)>;
struct {
    std::vector<Callback> calls;
    void AddCallback(Callback fn) { calls.push_back(fn); }
    void finish(Row* data = &row) {
        Callback fn = calls.at(0);
        calls.erase(calls.begin());
        fn(data);
    }
} PositionChecks;
namespace Trinity {
    template<typename... Args> std::string StringFormat(Args...) { return ""; }
}
struct Database {
    int deletes = 0;
    Database& AsyncQuery(char const*) { return *this; }
    Callback WithCallback(Callback fn) { return fn; }
    template<typename... Args> void PExecute(Args...) { ++deletes; }
} CharacterDatabase;
bool RpsProperty::IsClosing(uint64) { return false; }
namespace RpsProperty::Market {
    bool Active = true, Interiors = true;
    bool Enabled() { return Active; }
    bool InteriorsEnabled() { return Interiors; }
    uint64 Now() { return 100; }
    std::shared_mutex IndexLock;
    std::set<uint64> Owners, Templates;
    Unit home;
    namespace Store {
        Unit const* Get(uint64 id) { return home.Id == id ? &home : nullptr; }
        bool PendingTemplate(uint64) { return false; }
    }
    struct Interaction { uint64 Id; Endpoint Source; } door{10, {1, 23, 24, 0}};
    Interaction* Current(Player const&, uint64 id) { return id == door.Id ? &door : nullptr; }
    Route const* FindRoute(Player const&, Unit const&, Endpoint const&) {
        static Route route{door.Source, Enter};
        return &route;
    }
    bool Available(Unit const&) { return true; }
    // ACCESS
    Visit manual(Player const& player) {
        auto* unit = &home;
        auto* session = &door;
        bool preview = false;
        // ADMISSION
        return visit;
    }
    // CHECK_VISIT
}
bool RpsProperty::CanVisit(Player const& player, Visit const& visit, bool atSource) {
    return Market::CheckVisit(player, visit, atSource);
}
RpsProperty::Record const* ResolveVisit(Player const& player, RpsProperty::Visit const& visit, bool atSource) {
    static RpsProperty::Record record{42, 1, 10, 4, 5001};
    return RpsProperty::CanVisit(player, visit, atSource) ? &record : nullptr;
}
bool enabled = true, ResumeEnabled = true;
bool RpsProperty::Enabled() { return enabled; }
// CORE
void tick(std::chrono::milliseconds elapsed) {
    Clock::time += elapsed;
    UpdateLoginChecks();
}
void begin(Player& player) {
    ObjectAccessor::active = &player;
    RpsProperty::ResumeOnLogin(player);
}
int main() {
    using RpsProperty::Market::home;
    home.Id = home.TemplateId = 3;
    home.PropertyId = 42;
    home.Owner = 1;
    home.Status = RpsProperty::Market::Owned;
    home.PaidUntil = 500;
    home.Generation = 7;
    Player p;
    auto mover = WorldSession::SPECIAL_INIT_ACTIVE_MOVER_TIME_SYNC_COUNTER;
    enabled = false; begin(p); enabled = true;
    ResumeEnabled = false; begin(p); ResumeEnabled = true;
    p.instance = 11; begin(p); p.instance = 0;
    p.world = false; begin(p); p.world = true;
    assert(PositionChecks.calls.empty() && LoginChecks.empty());

    // The primary login may never send loading=false. No blind timer from OnLogin.
    begin(p); PositionChecks.finish(); tick(10s);
    assert(!p.visits);
    p.session._pendingTimeSyncRequests.erase(mover);
    tick(0ms); tick(1499ms); assert(!p.visits);
    tick(1ms); tick(10s); assert(p.visits == 1 && LoginChecks.empty());
    p.screen(5001, false); p.screen(6063, false); tick(5s);
    assert(p.visits == 1 && p.packets == 2);

    // A visible screen wins over the mover. Account for 0 -> 6063 on the wire.
    begin(p); p.screen(6063, true); PositionChecks.finish();
    p.screen(0, false); p.screen(-1, false); p.screen(5001, false);
    tick(5s); tick(5s); assert(p.visits == 1);
    p.screen(6063, false); tick(0ms); tick(1s); p.screen(6063, false);
    tick(500ms); assert(p.visits == 2);

    // No district view. Screen closes before the query, even without mover.
    p.session.districts = false;
    p.session._pendingTimeSyncRequests[mover] = 1;
    begin(p); p.screen(0, false); tick(2s); PositionChecks.finish(); tick(0ms);
    tick(1500ms); assert(p.visits == 3);

    // H02 manual visit cancels the queued resume, including a late query.
    begin(p); RpsProperty::CancelResume(p); PositionChecks.finish();
    begin(p); p.screen(0, false); PositionChecks.finish(); tick(0ms);
    RpsProperty::CancelResume(p); tick(2s); assert(p.visits == 3);

    // Reused GUID, new login. A stale query must not consume the new token.
    Player next;
    begin(p); begin(next); PositionChecks.finish(); PositionChecks.finish();
    next.screen(6063, false); tick(0ms); tick(1500ms);
    assert(!LoginChecks.size() && next.visits == 1 && p.visits == 3);
    begin(next); PositionChecks.finish(nullptr); assert(LoginChecks.empty());
    begin(next); PositionChecks.finish(); tick(121s); assert(LoginChecks.empty());

    // A late first screen close supersedes the earlier mover deadline once.
    next.session._pendingTimeSyncRequests.erase(mover);
    begin(next); PositionChecks.finish(); tick(0ms); tick(1400ms);
    next.screen(6063, false); tick(0ms); tick(100ms); assert(next.visits == 1);
    next.screen(6063, false); tick(1400ms); assert(next.visits == 2);

    for (int reason = 0; reason < 9; ++reason) {
        Player other;
        begin(other); PositionChecks.finish(); other.screen(6063, false); tick(0ms);
        switch (reason) {
            case 0: other.teleport = true; break;
            case 1: other.instance = 1; break;
            case 2: other.map = 1; break;
            case 3: other.session.logout = true; break;
            case 4: other.combat = true; break;
            case 5: other.distance = 2.1f; break;
            case 6: other.session.account++; break;
            case 7: ObjectAccessor::active = &next; break;
            case 8: other.online = false; break;
        }
        tick(2s);
        assert(!other.visits && LoginChecks.empty());
    }
    assert(!CharacterDatabase.deletes && PositionChecks.calls.empty());

    // A guest with staff RBAC logged out inside. A lost key cannot restore
    // the visit through either the login query or a delayed mover ACK.
    Player former;
    former.guid = {81};
    former.session.permissions.staff = true;
    former.session._pendingTimeSyncRequests.erase(mover);
    row.fields[4].n = 1;
    begin(former); PositionChecks.finish(); tick(0ms); tick(1500ms);
    assert(!former.visits && LoginChecks.empty() && CharacterDatabase.deletes == 1);
    home.Keys[81] = 100;
    begin(former); PositionChecks.finish();
    assert(LoginChecks.empty() && CharacterDatabase.deletes == 2);
    home.Keys[81] = 101;
    begin(former); PositionChecks.finish(); tick(0ms);
    assert(LoginChecks.size() == 1);
    auto guest = RpsProperty::Market::manual(former);
    assert(RpsProperty::CanVisit(former, guest, true));
    home.Keys.clear();
    tick(1500ms);
    assert(!former.visits && LoginChecks.empty());
    assert(!RpsProperty::CanVisit(former, guest, true) && !RpsProperty::CanVisit(former, guest, false));

    // A fresh door interaction can explicitly use 3106. Recheck it even
    // after admission. Automatic staff admission also needs live GM mode.
    auto staff = RpsProperty::Market::manual(former);
    assert(RpsProperty::CanVisit(former, staff, true) && RpsProperty::CanVisit(former, staff, false));
    former.session.permissions.staff = false;
    former.gm = true;
    assert(!RpsProperty::CanVisit(former, staff, false));
    begin(former); PositionChecks.finish();
    assert(LoginChecks.empty() && CharacterDatabase.deletes == 3);
    former.session.permissions.staff = true;
    begin(former); PositionChecks.finish(); tick(0ms); tick(1500ms);
    assert(former.visits == 1);
    former.gm = false;
    home.Keys[81] = 0;
    begin(former); PositionChecks.finish(); tick(0ms); tick(1500ms);
    assert(former.visits == 2);
    ++home.Generation;
    begin(former); PositionChecks.finish();
    assert(LoginChecks.empty() && CharacterDatabase.deletes == 4 && former.visits == 2);
}
"""


class PropertyResumeTest(unittest.TestCase):
    def test_existing_protocol_and_world_hooks(self):
        source = (GAME / PROPERTY).read_text(encoding="utf-8")
        self.assertIn("UpdateLoginChecks();", source)
        self.assertIn("RpsProperty::CancelResume(*this);", source)
        login = (SERVER / "scripts/Custom/NobleNext/Properties/custom_property_commands.cpp").read_text(encoding="utf-8")
        self.assertRegex(login, r"if \(!firstLogin\)\s+RpsProperty::ResumeOnLogin")
        self.assertIn("RpsProperty::CancelResume(*player)", login)
        self.assertIn("RegisterTimeSync(WorldSession::SPECIAL_INIT_ACTIVE_MOVER_TIME_SYNC_COUNTER)",
                      (GAME / "Maps/Map.cpp").read_text(encoding="utf-8"))
        movement = (GAME / "Handlers/MovementHandler.cpp").read_text(encoding="utf-8")
        self.assertIn("HandleTimeSync(SPECIAL_INIT_ACTIVE_MOVER_TIME_SYNC_COUNTER,", movement)
        self.assertIn("_pendingTimeSyncRequests.extract(counter)", movement)

    @unittest.skipUnless(COMPILER, "Requires C++20")
    def test_resume_once_for_the_same_eligible_login(self):
        core = (section(PROPERTY, "struct LoginCheck", "bool ResumeEnabled")
                + section(PROPERTY, "bool CanStartVisit(", "bool Bind(")
                + section(PROPERTY, "void RpsProperty::CancelResume", "// OnLogout") + "}\n"
                + section(PROPERTY, "void RpsProperty::OnLoginScreen", "void Player::EnterProperty")
                + section(HANDLER, "void WorldSession::HandleLoadScreenOpcode", "void WorldSession::HandlePlayerLogin("))
        sync = section("Server/WorldSession.h", "static constexpr uint32 SPECIAL_INIT_ACTIVE_MOVER", "// Packets cooldown")
        wire = section("RolePlay/RoleplayWorldView.cpp", "uint32 WireMap(", "bool Ready(")
        access = (section(ACCESS, "bool AccessAvailable(", "bool CanManage(")
                  + section(ACCESS, "std::string_view Check(", "Response Describe(")
                  + section(ACCESS, "bool CanEnter(", "void AccessRequest(")
                  + section(MARKET, "bool IsOwner(", "Route const* FindRoute("))
        admission = section(MARKET, "Visit visit{ unit->Id", "if (!CanVisit(player, visit, true))")
        check_visit = section(MARKET, "bool CheckVisit(", "\n}\n\nbool RpsProperty::CanVisit")
        probe = (PROBE.replace("// TIME_SYNC", sync).replace("// WIRE_MAP", wire).replace("// CORE", core)
                 .replace("// ACCESS", access).replace("// ADMISSION", admission).replace("// CHECK_VISIT", check_visit))
        with tempfile.TemporaryDirectory() as work:
            tmp = Path(work)
            (tmp / "ObjectGuid.h").write_text("// Defined in probe.cpp\n")
            (tmp / "Position.h").write_text(
                "struct Position { float x=0,y=0,z=0,o=0; bool IsPositionValid() const { return true; } };\n")
            (tmp / "probe.cpp").write_text(probe, encoding="utf-8")
            includes = [GAME / "RolePlay", SERVER.parent / "common", SERVER.parent / "common/Utilities"]
            if Path(COMPILER).name.lower() == "cl.exe":
                flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/I.", *(f"/I{p}" for p in includes), "/Fe:probe.exe"]
            else:
                flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.", *(f"-I{p}" for p in includes), "-o", "probe.exe"]
            subprocess.run([COMPILER, *flags, "probe.cpp"], cwd=tmp, check=True)
            subprocess.run([tmp / "probe.exe"], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
