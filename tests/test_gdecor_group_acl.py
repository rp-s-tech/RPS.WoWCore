"""Exercise group pose scope and .gobject target with the actual command helpers."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


SCRIPTS = Path(__file__).resolve().parents[1] / "src/server/scripts"
GROUP = SCRIPTS / "Custom/NobleNext/GobGroup/custom_gobgroup_commands.cpp"
OBJECT = SCRIPTS / "Commands/cs_gobject.cpp"
COMMANDS = SCRIPTS / "Custom/NobleNext/WorldSettings/custom_worldsettings_commands.cpp"
ADAPTER = SCRIPTS.parent / "game/RolePlay/GameObjectSettingsAdapter.cpp"


def helper(path, start, end):
    source = path.read_text(encoding="utf-8")
    a = source.index(start)
    return source[a:source.index(end, a)]


PROBE = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
using uint64 = std::uint64_t;
using uint32 = std::uint32_t;
constexpr uint64 root = UINT64_MAX - 2, child = UINT64_MAX - 1;
enum { SEC_GAMEMASTER = 2 };
namespace rbac {
    enum { RBAC_PERM_COMMAND_GOBJECT_DELETE = 391, RBAC_PERM_COMMAND_GOBJECT_GROUP_DELETE = 3017,
           RBAC_PERM_COMMAND_GOBJECT_ADD = 392 };
}
struct Identity { uint64 GetCounter() const { return 81; } };
struct Session;
using WorldSession = Session;
struct Player {
    bool gm = false;
    Session const* GetSession() const;
    bool IsInWorld() const { return true; }
    bool IsBeingTeleported() const { return false; }
    uint32 GetInstanceId() const { return 0; }
    uint32 GetActivePropertyId() const { return 0; }
    bool IsGameMaster() const { return gm; }
    uint32 GetMapId() const { return 0; }
    Identity GetGUID() const { return {}; }
} player;
struct Security {
    bool group = true, remove = true;
    int level = SEC_GAMEMASTER;
    int GetSecurityLevel() const { return level; }
    bool HasPermission(int permission) const {
        return permission == 392 || (permission == 391 && remove) || (permission == 3017 && group);
    }
} security;
struct Session {
    Security* GetRBACData() const { return &security; }
    int GetSecurity() const { return SEC_GAMEMASTER; }
    uint32 GetBattlenetAccountId() const { return 1; }
} session;
Session const* Player::GetSession() const { return &session; }
struct ChatHandler {
    bool HasPermission(int permission) const { return security.HasPermission(permission); }
    Player* GetPlayer() { return &player; }
    Session* GetSession() { return &session; }
    std::string action, hints;
    void SendSysMessage(std::string const& msg) { hints += msg; }
    void PSendSysMessage(std::string const& msg, uint64 id) { assert(id == child); hints += msg; }
    void PSendSysMessage(std::string const& msg, char const* error) {
        assert(msg.find("%s") != std::string::npos);
        hints += error;
    }
    void PSendSysMessage(std::string const& msg, uint64 guid, uint64 link) {
        assert(guid == child && link == child && msg.find("gdecor:fromgo:") != std::string::npos);
        action = "single";
    }
    void PSendSysMessage(std::string const& msg, uint64 first, uint32 count, uint64 guid, uint64 link) {
        assert(first == root && count == 2 && guid == child && link == child);
        assert(msg.find("gdecor:fromgogroup:") != std::string::npos);
        action = "group";
    }
} handler;
bool editable = true;
bool NobleNext_CanGameObjectBeEdited(uint64, std::string& error) { error = "busy"; return editable; }
struct Collection {
    bool locked = false;
    bool IsProtectedSpawn(uint64) { return locked; }
} sGameObjectCollectionMgr;
bool grouped = true, mode = true, standalone = false;
struct GobGroup {
    bool TryGetGroupSpawnIds(uint64, std::vector<uint64>& rows) {
        if (!grouped) return false;
        rows = {root, child};
        return true;
    }
} sGobGroupMgr;
bool NobleNext_GetGameObjectGroup(uint64 id, std::vector<uint64>& rows) {
    return sGobGroupMgr.TryGetGroupSpawnIds(id, rows);
}
struct GameObjectAuthor { uint64 PlayerGuid = 81; uint32 BnetAccountId = 1; } owner[2];
struct Settings {
    GameObjectAuthor GetAuthor(uint64 id) { return owner[id-root]; }
} sGameObjectSettingsMgr;
struct Data {
    uint32 mapId = 0, id = 1, entry = 1, scriptId = 0;
    bool dbData = true;
    std::string StringId;
} data[2];
using GameObjectData = Data;
using GameObjectTemplate = Data;
struct SelectedSpawn {
    uint64 SpawnId = child;
    bool Note = false, Teleport = false, CanEditGo = false, CanConvertDecor = false;
    std::optional<bool> Grouped;
};
struct Objects {
    Data* GetGameObjectData(uint64 id) { return &data[id-root]; }
    Data* GetGameObjectTemplate(uint32 id) { return id ? &data[0] : nullptr; }
} objects;
Objects* sObjectMgr = &objects;
enum class RoleplayPhaseSpawnType { GameObject };
struct Scope { uint64 PhaseId = 1; uint32 LayerMask = 3; } context[2];
struct Phases {
    Scope GetSpawnContext(RoleplayPhaseSpawnType, uint64 id, uint32) { return context[id-root]; }
} sRoleplayPhaseMgr;
namespace RpsCollection {
    enum class WorldMode { Personal, Service };
    WorldMode ResolveWorldMode(Player const& p) { return p.gm ? WorldMode::Service : WorldMode::Personal; }
    bool IsWorldThread() { return true; }
    bool PermanentGoEnabled() { return true; }
    bool conversion = false, right3115 = true;
    bool ConversionEnabled() { return conversion; }
    bool CanConvert(Player const& p) { return right3115 && (!p.gm || ConversionEnabled()); }
    bool CanEditPermanentGo(Player const&) { return true; }
    namespace GoLock {
        uint64 pending = 0;
        bool Busy(uint64 id) { return pending == id; }
        bool Standalone(uint64) { return standalone; }
        std::optional<bool> Grouped(uint64) { return grouped; }
    }
    namespace World { bool InertModelFile(Data const&) { return true; } }
    namespace Spawn {
        bool enabled = true, bound[2] = {true, true};
        bool Enabled() { return true; }
        bool GroupsEnabled() { return enabled; }
        bool Bound(uint64 id) { return bound[id-root]; }
        uint64 PlacementId(uint64 id) { return Bound(id) ? id : 0; }
    }
}
namespace RpsWorldDecor::Store {
    struct Row { uint64 SpawnGuid, Owner = 81; uint32 GameObjectEntry = 1; bool Service = false; } placements[2] = {{root},{child}};
    bool Writable() { return true; }
    bool Pending(uint64) { return false; }
    Row* Lookup(uint64 id) { return &placements[id-root]; }
    bool CanUsePlacement(Player const&, Row const&) { return mode; }
}
using RpsCollection::WorldMode;
namespace Spawn = RpsCollection::Spawn;
/* HELPERS */
int main()
{
    using namespace RpsCollection;
    auto expect = [](char const* action) {
        handler.action.clear();
        PrintDecorAction(&handler, child, Spawn::PlacementId(child));
        assert(handler.action == action);
    };
    auto menu = [] {
        SelectedSpawn selected;
        FillDecorActions(player, data[1], data[1], selected);
        return selected.CanConvertDecor;
    };
    auto hint = [](bool toGo) { return SpawnPermission(&handler, ResolveWorldMode(player), toGo); };
    auto hints = [](bool check) {
        handler.hints.clear();
        handler.action.clear();
        PrintGameObjectEditHints(&handler, child, check);
        return handler.hints;
    };
    owner[1].PlayerGuid++; // Foreign GO, GM level 2 with GM mode off.
    auto const foreign = hints(true);
    assert(!menu() && handler.action.empty() && foreign.find(".gm on") != std::string::npos);
    assert(foreign.find(".gobject delete нельзя") != std::string::npos);
    assert(foreign.find("Доступны") == std::string::npos && foreign.find("Декорации карты") == std::string::npos);
    assert(hints(false) == foreign); // .gobject target
    player.gm = true; assert(hints(true) == foreign && handler.action.empty()); player.gm = false;
    owner[1].PlayerGuid--;
    assert(hints(true) == foreign && handler.action == "group");
    assert(SameCollectionScope(player, child));
    expect("group");
    // With Convert off, only a bound personal GO may go back to decor.
    assert(menu() && hint(false) && !hint(true));
    // A live demotion changes RBAC before session security. Direct add/delete grants can survive it.
    conversion = true;
    assert(hint(true) && hint(false));
    security.level = 1;
    expect(""); assert(!menu() && !hint(true) && !hint(false));
    security.level = SEC_GAMEMASTER;
    conversion = false;
    grouped = false; standalone = true; expect("single"); assert(menu());
    grouped = true; standalone = false;
    right3115 = false; expect(""); assert(!menu() && !hint(false)); right3115 = true;
    security.remove = false; expect(""); assert(!menu() && !hint(false)); security.remove = true;
    security.group = false; expect(""); assert(!menu()); security.group = true;
    Spawn::enabled = false; expect(""); Spawn::enabled = true;
    mode = false; expect(""); mode = true;
    GoLock::pending = root;
    assert(!SameCollectionScope(player, child)); expect(""); GoLock::pending = 0;
    owner[0].PlayerGuid++; assert(!SameCollectionScope(player, child)); expect(""); owner[0].PlayerGuid--;
    owner[1].BnetAccountId++; assert(!SameCollectionScope(player, root)); expect(""); owner[1].BnetAccountId--;
    context[0].LayerMask = 1; assert(!SameCollectionScope(player, child)); context[0].LayerMask = 3;
    context[1].PhaseId++; assert(!SameCollectionScope(player, root)); context[1].PhaseId--;
    data[0].mapId++; assert(!SameCollectionScope(player, child)); expect(""); data[0].mapId--;
    Spawn::bound[0] = false; assert(!SameCollectionScope(player, child)); expect("");
    Spawn::bound[1] = false; expect(""); assert(!menu());
    assert(hints(false).empty() && hints(true).find("Декорации карты") != std::string::npos);
    editable = false; assert(hints(true) == "busy"); editable = true;
    sGameObjectCollectionMgr.locked = true;
    assert(hints(true).find("до сверки") != std::string::npos);
    sGameObjectCollectionMgr.locked = false;
    player.gm = true; expect(""); assert(!menu() && !hint(false) && !hint(true));
    // The library and conversion grants are independent of the building commands (3112).
    assert(!security.HasPermission(3112));
    conversion = true; expect("group"); assert(menu() && hint(false) && hint(true));
    grouped = false; expect("");
    standalone = true; expect("single");
}
"""


class GroupAccess(unittest.TestCase):
    def test_scope_and_chat_links(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("C++20 compiler required")
        fragments = helper(GROUP, "static bool SameCollectionScope(", "static bool ResolveGroupRoot(")
        fragments += helper(OBJECT, "static void PrintDecorAction(", "static void PrintGameObjectSpawnDetail(")
        fragments += helper(COMMANDS, "static bool SpawnPermission(", "static bool GroupPermission(")
        fragments += helper(ADAPTER, "static void FillDecorActions(", "Optional<SelectedSpawn> GetSelectedSpawn(")
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp) / "check.cpp", Path(tmp) / "check.exe"
            src.write_text(PROBE.replace("/* HELPERS */", fragments), encoding="utf-8")
            subprocess.run([compiler, "-std=c++20", str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_pose_permissions_are_explicit(self):
        source = GROUP.read_text(encoding="utf-8")
        for verb in ("move", "turn", "nudge", "rotate", "scale", "sync", "recalc"):
            self.assertIn(f'"gobgroup_{verb}", SpawnMutation::Pose', source)
        for verb in ("create", "add", "remove", "dissolve", "delete", "relocate", "addnear"):
            self.assertNotIn(f'"gobgroup_{verb}", SpawnMutation::Pose', source)
        self.assertIn('!SameCollectionScope(*player, anyGuid)', source)


if __name__ == "__main__":
    unittest.main()
