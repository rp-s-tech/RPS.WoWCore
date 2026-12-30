"""Check the world collection switches and exercise the auth grant in memory."""

import re
import sqlite3
import unittest
from pathlib import Path

if __package__:
    from . import housing_sql
else:
    import housing_sql


ROOT = Path(__file__).resolve().parents[1]
MODE = (ROOT / "src/server/game/RolePlay/RoleplayCollectionMode.cpp").read_text(encoding="utf-8")
LIBRARY = "RPS: Server collection library"
CONVERT = "RPS: Server collection convert"
EDITGO = "Command: worlddecor editgo"
GM_ROLE = "Role: Gamemaster Commands"
PLAYER_ROLE = "Role: Sec Level Player"


def function_body(source, declaration):
    """Return one conventionally indented C++ body without line comments."""
    tail = source.split(declaration, 1)[1]
    opening = re.search(r"^([ \t]*)\{", tail, re.MULTILINE)
    body = tail[opening.end():].split("\n" + opening[1] + "}", 1)[0]
    return " ".join(re.sub(r"//[^\n]*", "", body).split())


class ServerCollectionMode(unittest.TestCase):
    def test_startup_defaults_and_legacy_exclusion(self):
        config = (ROOT / "src/server/worldserver/worldserver.conf.dist").read_text(encoding="utf-8")
        for suffix in ("Enable", "Staff", "Convert", "Homes", "HousingCatalog", "GuestMove", "GuestEditor",
                       "GuestEditorLocks", "PermanentGO"):
            key = f"Roleplay.ServerCollection.{suffix}"
            self.assertEqual(re.findall(rf"^{re.escape(key)}\s*=\s*(\w+)", config, re.MULTILINE), ["0"])
            self.assertIn(f'GetBoolDefault("{key}", false, true)', MODE)
        self.assertIn("return Enabled() && Settings().Staff;", MODE)
        self.assertIn("return Enabled() && Settings().Convert;", MODE)
        self.assertIn("bool HomesEnabled() { return Enabled() && Settings().Homes; }", MODE)
        self.assertIn("bool PermanentGoEnabled() { return Enabled() && Settings().PermanentGO; }", MODE)
        self.assertIn("return !Enabled();", MODE)

    def test_home_options_are_independent_and_require_homes(self):
        header = (ROOT / "src/server/game/RolePlay/RoleplayCollectionMode.h").read_text(encoding="utf-8")
        # Match the positional startup initializer to its fields to detect swapped flags.
        fields = re.findall(r"bool (\w+);", function_body(MODE, "struct Options"))
        keys = re.findall(r'GetBoolDefault\("Roleplay.ServerCollection\.(\w+)"', function_body(MODE, "Options const& Settings("))
        self.assertEqual(len(fields), len(keys))
        for option in ("HousingCatalog", "GuestMove", "GuestEditor", "GuestEditorLocks"):
            self.assertEqual(keys[fields.index(option)], option)
            self.assertIn(f"TC_GAME_API bool {option}Enabled();", header)
        for option in ("HousingCatalog", "GuestMove"):
            self.assertIn(f"bool {option}Enabled() {{ return HomesEnabled() && Settings().{option}; }}", MODE)

    def test_guest_editor_requires_guest_move_without_catalog(self):
        self.assertIn("static Options const options{", function_body(MODE, "Options const& Settings("))
        self.assertIn("bool GuestEditorEnabled() { return GuestMoveEnabled() && Settings().GuestEditor; }", MODE)
        self.assertIn("bool GuestEditorLocksEnabled() { return GuestEditorEnabled() && Settings().GuestEditorLocks; }", MODE)

    def test_source_and_permission_contract(self):
        rbac = (ROOT / "src/server/game/Accounts/RBAC.h").read_text(encoding="utf-8")
        ids = dict(re.findall(r"\b(RBAC_PERM_\w+)\s*=\s*(\d+)", rbac))
        self.assertEqual(ids["RBAC_PERM_COMMAND_WORLDSETTINGS"], "3067")
        self.assertEqual(ids["RBAC_PERM_COMMAND_GM"], "371")
        self.assertNotIn("3114", ids.values())
        self.assertEqual(ids["RBAC_PERM_COMMAND_WORLDDECOR_CONVERT"], "3115")
        self.assertEqual(list(ids.values()).count("3115"), 1)
        self.assertEqual(ids["RBAC_PERM_COMMAND_WORLDDECOR_EDITGO"], "3116")
        self.assertEqual(list(ids.values()).count("3116"), 1)
        self.assertIn("LibraryPermission = 3114;", MODE)
        check = function_body(MODE, "bool HasNamedPermission(")
        self.assertIn("if (!permissions || !permissions->HasPermission(id)) return false;", check)
        self.assertIn("sAccountMgr->GetRBACPermission(id)", check)
        self.assertIn("return permission && permission->GetName() == name;", check)
        resolve = MODE.split("WorldMode ResolveWorldMode(", 1)[1].split("\n    }", 1)[0]
        self.assertIn("session->GetRBACData()", resolve)
        self.assertNotIn("session->HasPermission(", resolve)
        before, staff = resolve.split("if (!player.IsGameMaster())")
        self.assertRegex(before, r"if \(!IsWorldThread\(\)\)\s+return WorldMode::Denied;")
        self.assertIn("!session->GetBattlenetAccountId()", before)
        self.assertIn("!permissions->HasPermission(rbac::RBAC_PERM_COMMAND_WORLDSETTINGS)", before)
        self.assertRegex(before, r"if \(!Enabled\(\)\)\s+return WorldMode::Legacy;")
        self.assertRegex(staff, r"^\s*return WorldMode::Personal;")
        self.assertEqual(resolve.count("WorldMode::Personal"), 1)
        self.assertEqual(resolve.count("WorldMode::Legacy"), 1)
        for guard in ("!LibraryEnabled()", "session->GetSecurity() < SEC_GAMEMASTER",
                      "permissions->GetSecurityLevel() < SEC_GAMEMASTER",
                      "!permissions->HasPermission(rbac::RBAC_PERM_COMMAND_GM)",
                      f'!HasNamedPermission(permissions, LibraryPermission, "{LIBRARY}")'):
            self.assertIn(guard, staff)

    def test_library_access_and_general_inspection_remain_independent(self):
        source = (ROOT / "src/server/game/Entities/Player/Player.cpp").read_text(encoding="utf-8")
        inspect = function_body(source, "bool Player::CanInspectWorldObjects(")
        self.assertIn("(IsGameMaster() || IsGMWorldEnabled()) && HasWorldInspectionPermission(*this)", inspect)
        gate = function_body(source, "bool HasWorldInspectionPermission(")
        for permission in ("GM", "WORLDSETTINGS", "WORLDDECOR_BUILD"):
            self.assertIn(f"!permissions->HasPermission(rbac::RBAC_PERM_COMMAND_{permission})", gate)
        self.assertIn('permission->GetName() == "Command: worlddecor build"', gate)
        self.assertNotIn("ResolveWorldMode(", gate)
        self.assertNotIn("WORLDDECOR_BUILD", function_body(MODE, "WorldMode ResolveWorldMode("))

    def test_explicit_form_change_requires_permission_and_gates_staff_in_both_directions(self):
        convert = function_body(MODE, "bool CanConvert(")
        permission = "rbac::RBAC_PERM_COMMAND_WORLDDECOR_CONVERT"
        self.assertIn("WorldMode const mode = ResolveWorldMode(player);", convert)
        self.assertIn("if (mode != WorldMode::Personal && (mode != WorldMode::Service || !ConversionEnabled() "
                      "|| !RpsWorldDecor::Models::Enabled())) return false;", convert)
        self.assertIn(f'return HasNamedPermission(player.GetSession()->GetRBACData(), {permission}, "{CONVERT}");', convert)
        self.assertNotIn(permission, function_body(MODE, "WorldMode ResolveWorldMode("))

    def test_personal_import_remains_available_when_exports_are_disabled(self):
        rp = ROOT / "src/server/game/RolePlay"
        registry = (rp / "RoleplayCollectionSpawnRegistry.cpp").read_text(encoding="utf-8")
        load = function_body(registry, "bool ReadBindings(")
        self.assertIn("if (valid && rows && requested && PermanentGoEnabled()) { Ready = CheckWriter(); "
                      "if (Ready) GroupMeta::Load();", load)
        spawn = (rp / "RoleplayCollectionSpawn.cpp").read_text(encoding="utf-8")
        self.assertNotIn("ConversionEnabled()", function_body(spawn, "bool BridgeEnabled("))
        check = function_body(spawn, "bool Check(")
        self.assertIn("if (toGo && !ConversionEnabled())", check)
        self.assertIn("if (!(toGo ? access.ToGo : access.FromGo))", check)
        self.assertIn("if (!id && ResolveWorldMode(player) != WorldMode::Service)",
                      function_body(spawn, "bool PrepareImport("))

    def test_permanent_go_needs_service_and_its_own_permission(self):
        editgo = function_body(MODE, "bool CanEditPermanentGo(")
        permission = "rbac::RBAC_PERM_COMMAND_WORLDDECOR_EDITGO"
        self.assertIn("if (!PermanentGoEnabled() || ResolveWorldMode(player) != WorldMode::Service) return false;", editgo)
        self.assertIn(f'return HasNamedPermission(player.GetSession()->GetRBACData(), {permission}, "{EDITGO}");', editgo)
        self.assertNotIn(permission, function_body(MODE, "WorldMode ResolveWorldMode("))
        self.assertNotIn("HomesEnabled()", editgo)

    def test_gm_change_retires_the_plot_before_flags_change(self):
        game = ROOT / "src/server/game"
        player = (game / "Entities/Player/Player.cpp").read_text(encoding="utf-8")
        # A switch and its inverse can occur between WORLD updates.
        gm = function_body(player, "void Player::SetGameMaster(")
        self.assertTrue(gm.startswith("if (!RpsCollection::PrepareGameMasterChange(*this, on)) return;"))
        invisible = function_body(player, "void Player::SetGMVisible(")
        self.assertIn("else { if (!RpsCollection::PrepareGameMasterChange(*this, true)) return;", invisible)
        self.assertIn("SetGameMaster(true);", invisible)
        change = function_body(MODE, "bool PrepareGameMasterChange(")
        self.assertIn("if (player.IsGameMaster() == on || !Enabled() || player.IsLoading()) return true;", change)
        self.assertIn("return !RpsWorldDecor::Plot::HasProjection(player);", change)
        self.assertIn("if (RpsWorldDecor::Active(player)) { GameObjectSettingsAdapter::SetModeActive(&player, false);", change)
        adapter = (game / "RolePlay/GameObjectSettingsAdapter.cpp").read_text(encoding="utf-8")
        toggle = function_body(adapter, "void SetModeActive(")
        self.assertIn("RemoveAurasDueToSpell(SPELL_WORLD_SETTINGS_MODE)", toggle)
        self.assertIn("RpsWorldDecor::Stop(*player)", toggle)
        self.assertIn("sGameObjectSettingsMgr.ClearSelection(", toggle)

    def test_gm_change_revokes_offers_independently_of_the_world_plot(self):
        change = function_body(MODE, "bool PrepareGameMasterChange(")
        # MAP must avoid the WORLD-only view and keep unrelated switches working.
        _, guarded = change.split("if (!IsWorldThread()) {")
        on_map, on_world = guarded.split("return !RpsWorldDecor::Plot::HasProjection(player); }")
        # A guest can edit with the owner's catalog disabled. MAP must refuse
        # a real switch without looking up or closing WORLD-owned sessions.
        self.assertTrue(on_map.strip().startswith("if (GuestEditorEnabled() && player.IsPropertyGuest()) return false;"))
        self.assertNotIn("GuestEditor::", on_map)
        self.assertIn("if (HousingCatalogEnabled() && player.GetActivePropertyId()) {", on_map)
        self.assertIn("Housing const* house = player.GetHousing();", on_map)
        self.assertIn("if (house && (house->GetEditorMode() == HOUSING_EDITOR_MODE_BASIC_DECOR "
                      "|| house->GetEditorMode() == HOUSING_EDITOR_MODE_EXPERT_DECOR)) return false;", on_map)
        self.assertNotIn("Catalog::", on_map)
        # Retire guest access and catalog offers independently before touching
        # the plot. Preserve pending replies for submitted native writes.
        self.assertTrue(on_world.strip().startswith("if (GuestEditorEnabled()) GuestEditor::Leave(player); "
                                                   "if (HousingCatalogEnabled()) Catalog::Close(player); "
                                                   "if (RpsWorldDecor::Active(player))"))
        self.assertEqual(change.count("GuestEditor::Leave(player)"), 1)
        self.assertNotIn("EndEditor(", change)

    def test_map_command_rejects_before_visual_aura_or_success(self):
        source = (ROOT / "src/server/scripts/Commands/cs_gm.cpp").read_text(encoding="utf-8")
        guard = function_body(source, "bool AllowGameMasterChange(")
        self.assertIn("!RpsCollection::Enabled() || RpsCollection::IsWorldThread()", guard)
        self.assertIn("RpsCollection::PrepareGameMasterChange(*handler->GetPlayer(), on)", guard)
        self.assertIn("редактор дома или участок", guard)
        self.assertIn("handler->SetSentErrorMessage(true); return false;", guard)
        for action, on, first_effect in (
            ("On", "true", "SetGameMaster(true)"),
            ("Off", "false", "SetGameMaster(false)"),
            ("Visible", "true", "AddAura(VISUAL_AURA"),
        ):
            body = function_body(source, f"bool HandleGM{action}Command(")
            reject = f"if (!AllowGameMasterChange(handler, {on})) return false;"
            self.assertLess(body.index(reject), body.index(first_effect))

    def test_login_cleanup_and_lua_storage_switch(self):
        scripts = ROOT / "src/server/scripts/Custom/NobleNext/WorldSettings/custom_worldsettings_scripts.cpp"
        hooks = scripts.read_text(encoding="utf-8")
        self.assertIn("GameObjectSettingsAdapter::SetModeActive(player, false);", function_body(hooks, "void OnLogin("))
        self.assertIn("RpsWorldDecor::Logout(*player);", function_body(hooks, "void OnLogout("))
        lua = (ROOT / "src/server/game/LuaEngine/methods/TrinityCore/PlayerMethods.h").read_text(encoding="utf-8")
        self.assertIn('"CollectionUsesServerStorage", &LuaPlayer::CollectionUsesServerStorage', lua)
        self.assertEqual(function_body(lua, "int CollectionUsesServerStorage("), "E->Push(RpsCollection::Enabled()); return 1;")


class GrantChecks:
    def setUp(self):
        # Keep the migration's predicates intact against a case-insensitive auth schema.
        self.sql = housing_sql.sqlite_auth()
        self.db = sqlite3.connect(":memory:")
        self.addCleanup(self.db.close)
        self.db.executescript("""
            PRAGMA foreign_keys = ON;
            CREATE TABLE rbac_permissions(id INT PRIMARY KEY, name TEXT COLLATE NOCASE);
            CREATE TABLE rbac_linked_permissions(
                id INT REFERENCES rbac_permissions(id), linkedId INT REFERENCES rbac_permissions(id),
                PRIMARY KEY(id, linkedId));
        """)
        self.db.execute("INSERT INTO rbac_permissions VALUES (?, ?)", self.role)

    def test_install_and_repeat(self):
        self.db.executescript(self.sql)
        self.db.executescript(self.sql)
        self.assertCountEqual(self.db.execute("SELECT * FROM rbac_permissions WHERE id IN (?, ?)",
                                         (self.role[0], self.permission[0])), [self.role, self.permission])
        self.assertEqual(self.db.execute("SELECT * FROM rbac_linked_permissions WHERE linkedId=?",
                                         (self.permission[0],)).fetchall(),
                         [(self.role[0], self.permission[0])])

    def test_conflicting_permission_keeps_existing_name_and_grants(self):
        permission, name = self.permission
        self.db.execute("INSERT INTO rbac_permissions VALUES (?, ?), (199, 'Other')", (permission, name.upper()))
        self.db.execute("INSERT INTO rbac_linked_permissions VALUES (199, ?)", (permission,))
        self.db.executescript(self.sql)
        self.assertEqual(self.db.execute("SELECT name FROM rbac_permissions WHERE id=?", (permission,)).fetchone(),
                         (name.upper(),))
        self.assertEqual(self.db.execute("SELECT * FROM rbac_linked_permissions WHERE linkedId=?",
                                         (self.permission[0],)).fetchall(), [(199, permission)])

    def test_conflicting_role_gets_no_grant(self):
        self.db.execute("UPDATE rbac_permissions SET name=? WHERE id=?", (self.role[1].lower(), self.role[0]))
        self.db.executescript(self.sql)
        self.assertEqual(self.db.execute("SELECT * FROM rbac_linked_permissions WHERE linkedId=?",
                                         (self.permission[0],)).fetchall(), [])


    def test_base_role_and_id(self):
        role_id, name = self.role
        prefix = (f"({role_id},'", f"({self.permission[0]},'") + self.inheritance
        with (ROOT / "sql/base/auth_database.sql").open(encoding="utf-8") as source:
            lines = {line.strip().rstrip(",;") for line in source if line.startswith(prefix)}
        self.assertEqual(lines, {*self.inheritance, f"({role_id},'{name}')"})


class ServerCollectionLibraryGrant(GrantChecks, unittest.TestCase):
    role = (197, GM_ROLE)
    permission = (3114, LIBRARY)
    inheritance = ("(2,193,-1)", "(193,197)")


class ServerCollectionConvertGrant(GrantChecks, unittest.TestCase):
    role = (195, PLAYER_ROLE)
    permission = (3115, CONVERT)
    inheritance = ("(0,195,-1)",)


class ServerCollectionEditGoGrant(GrantChecks, unittest.TestCase):
    role = (197, GM_ROLE)
    permission = (3116, EDITGO)
    inheritance = ("(2,193,-1)", "(193,197)")


if __name__ == "__main__":
    unittest.main()
