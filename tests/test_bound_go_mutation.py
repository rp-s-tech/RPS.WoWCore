"""Exercise bound GO mutations and live inspection rights without a server."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


SERVER = Path(__file__).resolve().parents[1] / "src/server"
GUARD = SERVER / "game/RolePlay/RoleplayCommandPhaseGuard.cpp"

PROBE = r"""
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <source_location>
#include <string_view>
#include <unordered_map>
using uint64 = std::uint64_t;
using uint32 = std::uint32_t;
constexpr int SEC_GAMEMASTER = 2;
enum class RoleplayPhaseSpawnType { GameObject, Creature };
namespace rbac {
    enum { RBAC_PERM_COMMAND_GM = 371, RBAC_PERM_COMMAND_RP_PHASE_ALL_PHASES = 3045 };
    struct RBACData {
        int level = 2;
        bool gm = true, phases = true;
        int GetSecurityLevel() const { return level; }
        bool HasPermission(int p) const { return p == 371 ? gm : p == 3045 && phases; }
    } rights;
}
struct WorldSession {
    int security = 2;
    rbac::RBACData const* cache = &rbac::rights;
    int GetSecurity() const { return security; }
    auto GetRBACData() const { return cache; }
    bool HasPermission(int p) const { return cache && cache->HasPermission(p); }
    uint32 GetBattlenetAccountId() const { return 7; }
    uint32 GetAccountId() const { return 8; }
} session;
struct Guid { uint64 GetCounter() const { return 11; } };
struct Player {
    bool gm = false, inspect = false;
    bool IsGameMaster() const { return gm; }
    bool IsGMWorldEnabled() const { return inspect; }
    auto GetSession() const { return &session; }
    Guid GetGUID() const { return {}; }
    int GetMapId() const { return 1; }
    int GetActivePropertyId() const { return 0; }
} player;
struct ChatHandler {
    void SendSysMessage(char const*) {}
    void PSendSysMessage(char const*, uint64) {}
    void SetSentErrorMessage(bool) {}
};
struct SpawnData { int mapId = 1; } data;
enum { SPAWN_TYPE_CREATURE, SPAWN_TYPE_GAMEOBJECT };
struct Objects { auto GetSpawnData(int, uint64) { return &data; } } objects, *sObjectMgr = &objects;
struct GameObjectAuthor { uint64 PlayerGuid; uint32 BnetAccountId; } author{12, 7};
struct Settings { auto GetAuthor(uint64) { return author; } } sGameObjectSettingsMgr;
namespace RpsCollection {
    namespace Spawn { bool bound = true; bool Bound(uint64) { return bound; } }
    namespace GoLock { bool busy = false; bool Busy(uint64) { return busy; } }
}
namespace fmt { int format(auto...) { return 0; } }
struct Phases {
    int writes = 0;
    bool CanMutateCommonWorld(int level) { return level >= SEC_GAMEMASTER; }
    bool CanEdit(auto...) { return true; }
    void WriteAudit(auto...) { ++writes; }
} sRoleplayPhaseMgr;
namespace RoleplayCommandPhaseGuard {
    enum class Mutation { General, Pose };
    struct SpawnContext { uint64 ViewerPhaseId, SpawnPhaseId; bool CrossPhase; } scope{1,1,false};
    SpawnContext Resolve(auto...) { return scope; }
    bool DenyCrossPhase(auto...) { return false; }
}

/* GUARD */

int main() {
    using namespace RoleplayCommandPhaseGuard;
    constexpr auto go = RoleplayPhaseSpawnType::GameObject;
    auto check = [&](bool allowed, Mutation op = Mutation::Pose, std::source_location loc = std::source_location::current()) {
        int before = sRoleplayPhaseMgr.writes;
        ChatHandler chat;
        bool direct = AllowsViewerSpawnMutation(&player, &chat, go, 3, scope.CrossPhase, "gobject_move", true, op);
        bool mover = AllowsAuthorizedGobMoverMutation(&player, go, 3, "gobgroup_capture", op);
        if (direct != allowed || mover != allowed)
            std::fprintf(stderr, "line %u gm=%d inspect=%d owner=%llu expected=%d direct=%d mover=%d\n",
                loc.line(), player.gm, player.inspect, (unsigned long long)author.PlayerGuid, allowed, direct, mover);
        assert(direct == allowed && mover == allowed);
        assert(sRoleplayPhaseMgr.writes == before + (allowed ? 2 : 0));
    };
    check(false); // Another character on the same Battle.net account.
    player.inspect = true;
    check(false);
    author = {11, 99};
    check(false);
    author = {11, 7};
    check(true);
    check(false, Mutation::General);
    player.inspect = false;
    rbac::rights.gm = false;
    check(true); // The author's ordinary edits don't require a GM grant.
    rbac::rights.gm = true;
    author = {12, 99};
    player.gm = true;
    check(true);
    player.inspect = true;
    check(true);
    check(false, Mutation::General);
    RpsCollection::GoLock::busy = true;
    check(false);
    RpsCollection::GoLock::busy = false;
    session.security = 1; check(false); session.security = 3;
    rbac::rights.level = 1; check(false); rbac::rights.level = 3;
    rbac::rights.gm = false; check(false); rbac::rights.gm = true;
    session.cache = nullptr; check(false); session.cache = &rbac::rights;
    scope = {1,2,true};
    assert(AuthorizeGobMoverTarget(&player, go, 3, true));
    check(true);
    rbac::rights.phases = false; check(false); rbac::rights.phases = true;
    player.gm = false;
    check(false); // Existing cross-phase target cannot outlive the GM grant.
    player.inspect = false;
    check(false);
    RpsCollection::Spawn::bound = false;
    check(true); // Ordinary GO keeps its original command/phase rules.
}
"""


INSPECTION = r"""
#include "RBAC.h"
#include <cassert>
#include <optional>
#include <string_view>
template<class T> using Optional = std::optional<T>;
#define TC_LOG_TRACE(...) ((void)0)
#define TC_LOG_DEBUG(...) ((void)0)
constexpr int SEC_GAMEMASTER = 2;
enum { LOGIN_INS_RBAC_ACCOUNT_PERMISSION, LOGIN_DEL_RBAC_ACCOUNT_PERMISSION };
struct LoginDatabasePreparedStatement {
    void setUInt32(int, uint32) {}
    void setInt32(int, int32) {}
    void setBool(int, bool) {}
};
struct {
    LoginDatabasePreparedStatement statement;
    auto GetPreparedStatement(int) { return &statement; }
    void Execute(LoginDatabasePreparedStatement*) {}
} LoginDatabase;
struct Accounts {
    std::map<uint32, rbac::RBACPermission> roles;
    auto GetRBACPermission(uint32 id) { return roles.contains(id) ? &roles.at(id) : nullptr; }
} accounts, *sAccountMgr = &accounts;
namespace rbac {
    #include "rights.inc"
}
namespace RpsCollection {
    bool enabled = true, world = true;
    bool Enabled() { return enabled; }
    bool IsWorldThread() { return world; }
}
struct Player;
rbac::RBACData rights(49,"test",1,2);
struct WorldSession {
    Player* target = nullptr;
    auto GetPlayer() const { return target; }
    auto GetRBACData() const { return &rights; }
    int GetSecurity() const { return 2; }
    bool PlayerLogout() const { return false; }
} session;
struct Guid { int GetCounter() const { return 137; } };
struct Player {
    bool gm = true, inspect = false, mode = true;
    bool IsGameMaster() const { return gm; }
    bool IsGMWorldEnabled() const { return inspect; }
    bool IsInWorld() const { return true; }
    bool IsBeingTeleported() const { return false; }
    auto GetSession() const { return &session; }
    int GetWorldSelectionMask() const { return 3; }
    Guid GetGUID() const { return {}; }
    bool CanInspectWorldObjects() const;
} viewer;
#include "player.inc"

std::string events;
bool plot = false;
struct GameObject {
    uint32 GetSpawnId() const { return 50004933; }
    auto GetGOInfo() const { return this; }
} foreign;
struct Author { uint32 BnetAccountId = 42; };
struct {
    Author GetAuthor(uint32) const { return {}; }
    void ClearSelection(int owner) { assert(owner == 137); events += "clear "; }
} sGameObjectSettingsMgr;
namespace RpsWorldDecor {
    bool SessionId(Player const&) { return plot; }
    void ResetPickList(Player&) { events += "reset "; }
    void ReleaseSupport(Player&) { events += "release "; }
    namespace Render { void RefreshOwner(int owner) { assert(owner == 137); events += "render "; } }
}
namespace Trinity {
    std::string StringFormat(std::string_view format, uint32 mask, int inspect) {
        assert(format == "SELECT|{}|{}" && mask == 3);
        return "SELECT|3|" + std::to_string(inspect);
    }
}
namespace GameObjectSettingsAdapter {
    bool IsModeActive(Player const* p) { return p->mode; }
    int GoModel(GameObject const&) { return 1; }
    bool OwnMenu(Player const&,uint32,Author) { return false; }
    void SelectionMessage(Player&,std::string const& body) { events += body; }
    void SendOwnClickStates(Player*);
    #include "selection.inc"
    void SendOwnClickStates(Player* p) {
        assert(p == &viewer);
        events += CanSelectGo(*p,foreign) ? "highlight " : "filter ";
    }
}
struct AccountIdentifier {
    WorldSession* online = &session;
    WorldSession* GetConnectedSession() { return online; }
} account;
struct RBACCommandData { rbac::RBACData* rbac; };
RBACCommandData GetRBACData(AccountIdentifier&) { return { &rights }; }
#include "change.inc"

int main() {
    using namespace rbac;
    for (uint32 id : {197,371,3067,3112,3114})
        accounts.roles.emplace(id, RBACPermission(id, id == 3112 ? "Command: worlddecor build" : "test"));
    accounts.roles.at(197).AddLinkedPermission(3112);
    session.target = &viewer;
    // Login under a direct denial, with 3112 otherwise inherited from the GM role.
    rights.DenyPermission(3112);
    rights.GrantPermission(371);
    rights.GrantPermission(3067);
    rights.GrantPermission(197,1);
    assert(!viewer.CanInspectWorldObjects());
    auto apply = [&](PermissionChange change, uint32 id, std::string_view expected, RBACCommandResult code = RBAC_OK) {
        events.clear();
        assert(ChangePermission(account,change,id,1) == code);
        assert(events == expected);
    };
    auto grant = &RBACData::GrantPermission, revoke = &RBACData::RevokePermission, deny = &RBACData::DenyPermission;
    apply(revoke,3112,"clear highlight reset SELECT|3|1");
    apply(revoke,3112,"",RBAC_CANT_REVOKE_NOT_IN_LIST);
    apply(grant,3114,"");
    plot = true;
    apply(deny,3112,"clear filter release render reset SELECT|3|0");
    apply(grant,3112,"",RBAC_IN_DENIED_LIST);
    apply(revoke,3112,"clear highlight release render reset SELECT|3|1");
    viewer.gm = false;
    viewer.inspect = true;
    apply(revoke,197,"clear filter release render reset SELECT|3|0");
    apply(grant,3112,"clear highlight release render reset SELECT|3|1");
    viewer.mode = false;
    apply(revoke,3112,"");
    viewer.mode = true;
    RpsCollection::enabled = false;
    apply(grant,3112,"");
    RpsCollection::enabled = true;
    RpsCollection::world = false;
    apply(revoke,3112,"");
    RpsCollection::world = true;
    account.online = nullptr;
    apply(grant,3112,"");
}
"""


class BoundGameObjectAccess(unittest.TestCase):
    @unittest.skipUnless(shutil.which("g++"), "C++20 compiler required")
    def test_live_rbac_changes_refresh_foreign_go_and_inspection_hints(self):
        commands = (SERVER / "scripts/Commands/cs_rbac.cpp").read_text(encoding="utf-8")
        for action in ("Grant", "Deny", "Revoke"):
            self.assertIn(f"ChangePermission(*account, &rbac::RBACData::{action}Permission, permId, *realmId)", commands)
        game = SERVER / "game"
        rbac = (game / "Accounts/RBAC.cpp").read_text(encoding="utf-8")
        player = (game / "Entities/Player/Player.cpp").read_text(encoding="utf-8")
        adapter = (game / "RolePlay/GameObjectSettingsAdapter.cpp").read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory() as work:
            tmp = Path(work)
            (tmp / "Define.h").write_text("#pragma once\n#include <cstdint>\n#define TC_GAME_API\n"
                "using uint8=std::uint8_t; using uint32=std::uint32_t; using int32=std::int32_t;\n")
            (tmp / "DatabaseEnvFwd.h").write_text("class QueryCallback; class PreparedQueryResult;\n")
            (tmp / "rights.inc").write_text(
                rbac[rbac.index("RBACPermission::RBACPermission("):rbac.index("void RBACData::LoadFromDB()")]
                + rbac[rbac.index("void RBACData::CalculateNewPermissions("):rbac.index("void RBACData::ClearData(")])
            (tmp / "player.inc").write_text(player[player.index("static bool HasWorldInspectionPermission("):
                                                   player.index("bool Player::SetGMWorldEnabled(")])
            (tmp / "selection.inc").write_text(adapter[adapter.index("    bool CanSelectGo("):
                                                       adapter.index("    void RefreshSpawn(")])
            (tmp / "change.inc").write_text(commands[commands.index("    using PermissionChange ="):
                                                      commands.index("    static bool HandleRBACPermGrantCommand(")])
            subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.", "-I", game / "Accounts",
                            "-x", "c++", "-", "-o", "check"], cwd=tmp, input=INSPECTION, text=True, check=True)
            subprocess.run([tmp / "check"], cwd=tmp, check=True)

    def test_owner_and_live_staff_only(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("C++20 compiler required")
        source = GUARD.read_text(encoding="utf-8")
        declarations = source[source.index("namespace\n{"):source.index("std::string FormatPhaseTag(")]
        guard = declarations + source[source.index("bool AllowsViewerSpawnMutation("):]
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "check.exe"
            subprocess.run([compiler, "-std=c++20", "-x", "c++", "-", "-o", str(exe)], check=True,
                           input=PROBE.replace("/* GUARD */", guard), encoding="utf-8")
            subprocess.run([str(exe)], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
