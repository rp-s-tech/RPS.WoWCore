"""Verify explicit group selection in the actual gdecor command dispatchers."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "src/server/scripts/Custom/NobleNext/WorldSettings/custom_worldsettings_commands.cpp"


PROBE = r"""
#include <cassert>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
using uint64 = std::uint64_t;
template <typename T> using Optional = std::optional<T>;
enum class PersonalAction { ToGo, ToDecor };
enum class WorldMode { Personal };
namespace rbac {
    enum Permission { RBAC_PERM_COMMAND_GOBJECT_GROUP_CREATE = 1,
                      RBAC_PERM_COMMAND_GOBJECT_GROUP_ADD = 2,
                      RBAC_PERM_COMMAND_GOBJECT_GROUP_DELETE = 4 };
}
struct Player {} player;
struct ChatHandler {
    unsigned permissions = 7;
    bool HasPermission(unsigned p) const { return (permissions & p) == p; }
    Player* GetPlayer() { return &player; }
    void SendSysMessage(std::string const&) {}
} chat;
constexpr uint64 Guid = UINT64_MAX, Id = UINT64_MAX - 2, Revision = UINT64_MAX - 3;
bool allowed = true, inspect = true, grouped = false, enabled = true;
unsigned imports = 0, groupImports = 0, hints = 0, changes = 0;
PersonalAction selected{};
bool groupedChange = false;
namespace Spawn {
    bool Import(Player&, uint64 guid, std::string&, uint64 id, uint64 rev) {
        assert(guid == Guid && !id && !rev);
        ++imports;
        return true;
    }
}
namespace DecorGroup {
    bool Enabled() { return enabled; }
    bool Import(Player&, uint64 guid, std::string&, uint64 id, uint64 rev) {
        assert(guid == Guid && ((!id && !rev) || (id == Id && rev == Revision)));
        ++groupImports;
        return false; // A rejected group must not fall through to a single import.
    }
}
struct Commands {
    static bool CanInspect(ChatHandler*) { return inspect; }
    static bool SpawnPermission(ChatHandler*, WorldMode, bool) { return allowed; }
    static bool ExplainSpawnGroup(ChatHandler*, uint64 guid, bool) {
        assert(guid == Guid);
        if (grouped) ++hints;
        return grouped;
    }
    static bool ChangePersonalPlacement(ChatHandler*, uint64 id, uint64 rev, PersonalAction action, bool group) {
        assert(id == Id && rev == Revision);
        selected = action;
        groupedChange = group;
        ++changes;
        return true;
    }
    // COMMANDS
};
int main() {
    auto can = [](bool exportGo) { return Commands::GroupPermission(&chat, WorldMode::Personal, exportGo); };
    for (chat.permissions = 0; chat.permissions <= 7; ++chat.permissions) {
        assert(can(true) == ((chat.permissions & 3) == 3));
        assert(can(false) == ((chat.permissions & 4) == 4));
    }
    chat.permissions = 7;
    enabled = false; assert(!can(true) && !can(false)); enabled = true;
    allowed = false; assert(!can(true) && !can(false)); allowed = true;
    auto from = [](Optional<std::string_view> scope) { return Commands::HandleDecorFromGo(&chat, Guid, scope); };
    assert(!from("groups") && !from("1") && !from("group extra"));
    inspect = false; assert(from("group") && from({})); inspect = true;
    assert(Commands::HandleDecorFromGo(&chat, 0, "group"));
    assert(!groupImports && !imports);
    assert(from({}) && imports == 1 && !groupImports);
    grouped = true;
    assert(from({}) && hints == 1 && imports == 1 && !groupImports);
    assert(from("group") && groupImports == 1 && imports == 1);
    assert(Commands::ImportGroup(&chat, Guid, Id, Revision) && groupImports == 2 && imports == 1);
    auto convert = [](std::string_view form, Optional<std::string_view> scope) {
        return Commands::HandleDecorConvert(&chat, Id, form, Revision, scope);
    };
    assert(!convert("go","1") && !convert("go","groups") && !convert("group","go") && !changes);
    assert(convert("go",{}) && !groupedChange && selected == PersonalAction::ToGo);
    assert(convert("decor",{}) && !groupedChange && selected == PersonalAction::ToDecor);
    assert(convert("go","group") && groupedChange && selected == PersonalAction::ToGo);
    assert(convert("decor","group") && groupedChange && selected == PersonalAction::ToDecor && changes == 4);
}
"""


class GroupCommandTests(unittest.TestCase):
    def test_group_scope_never_reaches_single_fallback(self):
        source = SOURCE.read_text(encoding="utf-8")
        change = source.split("static bool ChangePersonalPlacement(", 1)[1].split("\n        }", 1)[0]
        self.assertIn("else if (group)\n                    return ImportGroup(handler, item->SpawnGuid, id, revision);", change)
        self.assertLess(change.index("item->Revision != revision"), change.index("return ImportGroup("))
        self.assertIn("group && (!linked || action != PersonalAction::ToGo", change)
        self.assertIn("linked && !group", change)
        self.assertIn("group ? DecorGroup::Export(player, id, revision, error) : Spawn::Export(", change)
        for action in ("convertgogroup", "convertdecorgroup", "fromgogroup"):
            self.assertIn(f'DecorActionLink("{action}"', source)

    @unittest.skipUnless(shutil.which("g++"), "Requires C++20")
    def test_command_routing_permissions_and_uint64(self):
        source = SOURCE.read_text(encoding="utf-8")
        methods = []
        for method in ("GroupPermission", "ImportSpawn", "ImportGroup", "HandleDecorFromGo", "HandleDecorConvert"):
            start = source.index(f"static bool {method}(")
            methods.append(source[start:source.index("\n        }", start)] + "\n}")
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / "probe.cpp"
            path.write_text(PROBE.replace("// COMMANDS", "\n".join(methods)), encoding="utf-8")
            subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                            "probe.cpp", "-o", "probe"], cwd=work, check=True)
            subprocess.run([Path(work) / "probe"], cwd=work, check=True)
