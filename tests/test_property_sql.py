"""Exercise the property migration and prepared SQL in memory with python tests/test_property_sql.py."""

import hashlib
import re
import sqlite3
import unittest
from pathlib import Path

if __package__:
    from . import housing_sql, test_property_market as market
else:
    import housing_sql, test_property_market as market


ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "src/server/database/Database/Implementation/CharacterDatabase.cpp").read_text(encoding="utf-8")
SCHEMA = housing_sql.read("characters", "property", "property_resume", "property_entry")
STATEMENTS = {
    name: ("".join(re.findall(r'"([^"]+)"', literals)), mode)
    for name, literals, mode in re.findall(
        r'PrepareStatement\((CHAR_\w+_(?:PROPERTY|CHARACTER_HOUSING)\w*),\s*((?:"[^"]+"\s*)+),\s*CONNECTION_(\w+)\)',
        SOURCE,
    )
}
OWNER, ACCOUNT = 2**32 + 42, 17
FIRST, SECOND = 41, 2**32 + 41


class PropertySQL(unittest.TestCase):
    def setUp(self):
        self.db = sqlite3.connect(":memory:")
        self.addCleanup(self.db.close)
        self.db.execute("PRAGMA foreign_keys = ON")
        self.db.create_function("UNIX_TIMESTAMP", 0, lambda: 1700000000)
        # Preserve the migration's primary, unique and foreign keys. Strip MySQL table options and secondary indexes.
        ddl = re.sub(r"\) ENGINE=[^;]+;", ");", SCHEMA)
        ddl = re.sub(r"UNIQUE KEY `\w+`", "UNIQUE", ddl)
        self.db.executescript(re.sub(r",\s+KEY `\w+` \([^)]+\)", "", ddl))

    def query(self, name, *args):
        sql, _ = STATEMENTS["CHAR_" + name]
        self.assertEqual(sql.count("?"), len(args), name)
        return self.db.execute(sql, args).fetchall()

    def test_resume_position_and_account_isolation(self):
        code = (ROOT / "src/server/game/RolePlay/RoleplayProperty.cpp").read_text(encoding="utf-8")
        def statement(start):
            part = code.split('"' + start, 1)[1].split('",', 1)[0]
            return (start + re.sub(r'"\s*"', '', part)).replace("{}", "?")
        save = statement("REPLACE INTO rps_property_resume")
        load = statement("SELECT propertyId,unitId,generation,interactionId,guest,mapId")
        for map_id, guest in ((2783, 0), (5001, 1)):
            position = (SECOND, FIRST, 7, 42, guest, map_id, -1012.5, -995.25, -1.75, 3.125, 0, 5, 6, 7)
            self.db.execute(save, (OWNER, ACCOUNT, *position))
            self.assertEqual(self.db.execute(load, (OWNER, ACCOUNT)).fetchall(), [position])
            self.assertEqual(self.db.execute(load, (OWNER, ACCOUNT + 1)).fetchall(), [])
        self.db.execute("DELETE FROM rps_property_resume WHERE guid=?", (OWNER,))
        self.assertEqual(self.db.execute(load, (OWNER, ACCOUNT)).fetchall(), [])

    def test_entry_override_isolation_reset_and_retirement(self):
        code = (ROOT / "src/server/game/RolePlay/RoleplayPropertyEntry.cpp").read_text(encoding="utf-8")
        def statement(start):
            part = code.split('"' + start, 1)[1].split('",', 1)[0].split('")', 1)[0]
            return (start + re.sub(r'"\s*"', '', part)).replace("{}", "?")
        load = statement("SELECT e.propertyId,e.posX,e.posY,e.posZ,e.orientation")
        reset = statement("DELETE FROM rps_property_entry")
        save = statement("INSERT INTO rps_property_entry")
        save = re.sub(r"VALUES\((\w+)\)", r"excluded.\1", save.replace(
            "ON DUPLICATE KEY UPDATE", "ON CONFLICT(propertyId) DO UPDATE SET"))
        for profile, key in enumerate((FIRST, SECOND), 1):
            self.query("INS_PROPERTY_REGISTRY", key, OWNER, ACCOUNT, profile, 5001)
            self.db.execute(save, (key, -1040, -1041, -2, 1))
        custom = (SECOND, -1001.25, -1005.5, 5.25, 3.125)
        self.db.execute(save, custom)
        self.db.execute(reset, (FIRST,))
        self.assertEqual(self.db.execute(load).fetchall(), [custom])
        self.db.execute("DELETE FROM rps_property WHERE propertyId=?", (SECOND,))
        self.assertEqual(self.db.execute(load).fetchall(), [(None,) * 5])
        with self.assertRaises(sqlite3.IntegrityError):
            self.db.execute(save, custom)

    def test_prepared_bindings(self):
        redirects = dict(re.findall(r"case (CHAR_\w+_CHARACTER_HOUSING\w*): return (CHAR_\w+_PROPERTY\w*);", SOURCE))
        scene_ops = {name for name in STATEMENTS if "_CHARACTER_HOUSING" in name
                     and not name.endswith(("_OWNER", "_IGNORED_NEIGHBORHOOD"))}
        self.assertEqual(set(redirects), scene_ops)
        self.assertIn("CHAR_SEL_CHARACTER_HOUSING", redirects)
        for native, target in redirects.items():
            with self.subTest(target=target):
                # Both variants share C++ binders, including the position of the storage key.
                sql, mode = STATEMENTS[native]
                sql = re.sub(r"\b(?:guid|ownerGuid)\b", "propertyId", sql)
                sql = re.sub(r"\bcharacter_housing\b", "rps_property_scene", sql)
                if target == "CHAR_INS_PROPERTY":
                    # RPS scenes bind their original creation time; native housing uses the database clock.
                    self.assertIn("UNIX_TIMESTAMP()", sql)
                    sql = sql.replace("UNIX_TIMESTAMP()", "?")
                self.assertEqual(STATEMENTS[target], (sql.replace("character_housing_", "rps_property_"), mode))
        for name, (sql, _) in STATEMENTS.items():
            if "_PROPERTY" in name:
                with self.subTest(statement=name):
                    self.db.execute("EXPLAIN " + sql, (0,) * sql.count("?"))

    def test_scene_creation_time_survives_full_save(self):
        created = 1798527978
        self.query("INS_PROPERTY_REGISTRY", FIRST, OWNER, ACCOUNT, 1, 5001)
        scene = (ACCOUNT, 0, 0, 1, 0, 0, 0, 2, 1, created, 3.5, 4.5, 5.5, 0.125, "Home", "Saved")
        self.query("INS_PROPERTY", FIRST, *scene)
        for now in (1798532179, 1798533000):
            self.db.create_function("UNIX_TIMESTAMP", 0, lambda: now)
            (loaded,) = self.query("SEL_PROPERTY", FIRST)
            self.query("DEL_PROPERTY", FIRST)
            self.query("INS_PROPERTY", FIRST, *loaded)
            self.assertEqual(self.query("SEL_PROPERTY", FIRST), [scene])

    def test_independent_houses(self):
        self.assertEqual(self.query("SEL_PROPERTY_REGISTRY"), [(0, 0, 0, 0, 0)])
        for key, profile, title in ((FIRST, 1, "First"), (SECOND, 2, "Second")):
            with self.db:
                self.query("INS_PROPERTY_REGISTRY", key, OWNER, ACCOUNT, profile, 2783)
                self.query("INS_PROPERTY", key, ACCOUNT, 0, 0, 1, 0, 0, 0, 2, 1, 1700000000, 3, 4, 5, 0, title, "")
                room = (71, profile, 0, -2, 5, 0, 1, 0, 3, 4, 5, 6, -1, 7, 0, 8, 1, 9, 10, 11, "0:7", "1:2:3")
                self.query("INS_PROPERTY_ROOMS", key, *room)
                self.query("INS_PROPERTY_CATALOG", key, 91, profile, 5, "reward")
                self.query("INS_PROPERTY_FIXTURES", key, 11, profile)
                decor = (81, 91, 1, 2, 3, 0, 0, 0, 1, 1, 0, 0, 0, 71, 0, 100, 5, "reward", 0, 0, 0)
                self.query("INS_PROPERTY_DECOR", key, *decor)
            self.assertEqual(self.query("SEL_PROPERTY_ROOMS", key), [room])
            self.assertEqual(self.query("SEL_PROPERTY_DECOR", key), [decor])
        self.assertCountEqual(self.query("SEL_PROPERTY_REGISTRY"), [
            (0, 0, 0, 0, 0), (FIRST, OWNER, ACCOUNT, 1, 2783), (SECOND, OWNER, ACCOUNT, 2, 2783)])
        with self.db:
            self.query("UPD_PROPERTY_NAME_DESC", "Changed", "Details", FIRST)
            self.query("UPD_PROPERTY_CATALOG_COUNT", 9, FIRST, 91)
            self.query("DEL_PROPERTY_DECOR_SINGLE", FIRST, 81)
            self.query("DEL_PROPERTY_ROOMS", FIRST)
        self.assertEqual(self.query("SEL_PROPERTY", FIRST)[0][-2:], ("Changed", "Details"))
        self.assertEqual(self.query("SEL_PROPERTY", SECOND)[0][-2:], ("Second", ""))
        self.assertEqual(self.query("SEL_PROPERTY_CATALOG", FIRST), [(91, 9, 5, "reward")])
        self.assertEqual(self.query("SEL_PROPERTY_CATALOG", SECOND), [(91, 2, 5, "reward")])
        self.assertEqual(self.query("SEL_PROPERTY_COUNTS", *([FIRST] * 4)), [(0, 0, 1, 1)])
        self.assertEqual(self.query("SEL_PROPERTY_COUNTS", *([SECOND] * 4)), [(1, 1, 1, 1)])
        self.assertEqual(self.query("SEL_PROPERTY_ROOMS", SECOND)[0][0:2], (71, 2))
        self.assertEqual(self.query("SEL_PROPERTY_FIXTURES", SECOND), [(11, 2)])

    def test_cached_property_save_preserves_unloaded_fixtures_for_expiry(self):
        housing = (ROOT / "src/server/game/Housing/Housing.cpp").read_text(encoding="utf-8")
        delete = housing.split("void DeleteHousingScene(", 1)[1].split("uint32 GetHookOwnerWmo(", 1)[0]
        save = housing.split("void Housing::SaveToDB(", 1)[1].split("void Housing::DeleteFromDB(", 1)[0]
        self.assertIn("if (!_propertyId && fixtures)", housing)
        self.assertIn("DeleteHousingScene(storageKey, _propertyId != 0, trans)", save)

        # Replay the prepared deletes for an empty interior with persisted exterior options.
        # Neither the autosave nor the final scene refresh before archival loads those options.
        operations = re.findall(r"CHAR_DEL_CHARACTER_HOUSING\w*", delete.split("}", 1)[0])
        skipped = re.findall(r"if \(property && index == (CHAR_DEL_CHARACTER_HOUSING\w*)\)\s*continue;", delete)
        self.assertIn("CHAR_DEL_CHARACTER_HOUSING_FIXTURES", operations)
        self.query("INS_PROPERTY_REGISTRY", FIRST, OWNER, ACCOUNT, 1, 2783)
        self.query("INS_PROPERTY_FIXTURES", FIRST, 11, 7)
        for title in ("autosave", "expiry"):
            for operation in operations:
                if operation not in skipped:
                    self.query(operation.replace("CHAR_DEL_CHARACTER_HOUSING", "DEL_PROPERTY"), FIRST)
            self.query("INS_PROPERTY", FIRST, ACCOUNT, 0, 0, 1, 0, 0, 0, 2, 1, 1700000000, 3, 4, 5, 0, title, "")
            self.assertEqual(self.query("SEL_PROPERTY_FIXTURES", FIRST), [(11, 7)])
        self.assertRegex(save, r"if \(!_propertyId\)\s*\{?\s*for \(auto const& \[pointId, fixture\] : _fixtures\)")

        self.db.execute("CREATE TABLE rps_property_archive_fixtures AS SELECT * FROM rps_property_fixtures WHERE 0")
        self.db.execute(market.statement("Transfer", "INSERT INTO rps_property_archive_", "fixtures", "fixtures", FIRST))
        self.db.execute(market.statement("Transfer", "DELETE FROM rps_property WHERE", FIRST, OWNER, ACCOUNT, 1))
        self.assertEqual(self.query("SEL_PROPERTY_FIXTURES", FIRST), [])
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_archive_fixtures").fetchall(), [(FIRST, 11, 7)])

    def test_account_profile_and_rollback(self):
        with self.db:
            self.query("INS_PROPERTY_REGISTRY", FIRST, OWNER, ACCOUNT, 1, 2783)
            self.query("INS_PROPERTY_CATALOG", FIRST, 91, 3, 0, "")
        before = self.query("SEL_PROPERTY_REGISTRY")
        with self.assertRaisesRegex(sqlite3.IntegrityError, r"rps_property\.bnetAccountId, rps_property\.profileId"), self.db:
            self.query("DEL_PROPERTY_CATALOG", FIRST)
            self.query("INS_PROPERTY_REGISTRY", SECOND, OWNER, ACCOUNT, 2, 5001)
            # A different character on this account tries to claim the first profile on another map.
            self.query("INS_PROPERTY_REGISTRY", SECOND + 1, OWNER + 1, ACCOUNT, 1, 5001)
        self.assertCountEqual(self.query("SEL_PROPERTY_REGISTRY"), before)
        self.assertEqual(self.query("SEL_PROPERTY_CATALOG", FIRST), [(91, 3, 0, "")])
        with self.db:
            self.query("INS_PROPERTY_REGISTRY", SECOND, OWNER + 1, ACCOUNT + 1, 1, 5001)

    def test_one_wmo_per_property(self):
        self.assertEqual(self.query("SEL_PROPERTY_WMO"), [(None,) * 6])
        shell = (400001, 12.25, -5.5, 8.0, 1.5)
        with self.assertRaises(sqlite3.IntegrityError), self.db:
            self.query("INS_PROPERTY_WMO", FIRST, *shell)
        with self.db:
            for key, profile in ((FIRST, 1), (SECOND, 2)):
                self.query("INS_PROPERTY_REGISTRY", key, OWNER, ACCOUNT, profile, 5001)
                self.query("INS_PROPERTY_WMO", key, *shell)
        with self.assertRaises(sqlite3.IntegrityError), self.db:
            self.query("INS_PROPERTY_WMO", FIRST, 400002, 0, 0, 0, 0)
        self.assertCountEqual(self.query("SEL_PROPERTY_WMO"), [(FIRST, *shell), (SECOND, *shell)])
        with self.db:
            self.query("DEL_PROPERTY_WMO", FIRST)
        self.assertEqual(self.query("SEL_PROPERTY_WMO"), [(SECOND, *shell)])


class PropertyCommandHelp(unittest.TestCase):
    scripts = ROOT / "src/server/scripts/Custom/NobleNext"
    # Native gobject commands have a partial, conditional help backfill.
    backfill = ("activate", "add", "add temp", "delete", "info", "move", "near", "target", "turn",
                "set phase", "set scale", "set state", "visibility", "spawngroup", "despawngroup", "tele", "teleport")

    def registrations(self):
        for source in ("Properties/custom_property_commands.cpp", "WorldSettings/custom_worldsettings_commands.cpp",
                       "WorldSettings/custom_worlddecor_build_commands.cpp", "Collection/custom_collection_commands.cpp"):
            code = (self.scripts / source).read_text(encoding="utf-8")
            # The collection table uses a parent and an empty default handler. The other tables use full names.
            if source.startswith("Collection/"):
                self.assertRegex(code, r'\{\s*"collection"\s*,\s*collectionTable\s*\}')
                code = code.split("ChatCommandTable collectionTable", 1)[1].split("};", 1)[0]
            for name, handler, permission in re.findall(
                    r'\{\s*"([^"]*)"\s*,\s*([\w:]+)\s*,\s*([\w:]+)\s*,\s*Console::(?:Yes|No)\s*\}', code):
                if source.startswith("Collection/"):
                    name = ("collection " + name).rstrip()
                yield name, handler, permission

    def decor_rows(self, sql):
        # Both invokers use the same canonical text. Restrict the alias update to the explicit allowlist.
        self.assertNotRegex(sql, r"(?im)^\s*(?:DELETE|REPLACE|TRUNCATE|DROP)\b")
        self.assertEqual(sql.count("ON DUPLICATE KEY UPDATE `help` = VALUES(`help`)"), 2)
        canonical, aliases = sql.split("SELECT CONCAT('worlddecor', SUBSTRING(c.`name`, 7)), c.`help`")
        rows = re.findall(r"^\('([^']+)', '((?:''|[^'])+)'\),?$", canonical, re.M)
        self.assertTrue(rows)
        texts = dict(rows)
        self.assertEqual(len(texts), len(rows))
        allowlist = aliases.split("WHERE c.`name` IN (", 1)[1].split(")", 1)[0]
        self.assertCountEqual(re.findall(r"'([^']+)'", allowlist), texts.keys())
        for name, text in rows:
            self.assertRegex(name, r"^gdecor(?: [a-z]+)?$")
            lines = text.replace("''", "'").split(r"\n")
            self.assertGreater(len(lines), 1, name)
            self.assertTrue(lines[0] == "." + name or lines[0].startswith("." + name + " "), name)
            for line in lines:
                self.assertTrue(line.strip() and line.isprintable(), name)
                self.assertNotRegex(line, r"[|\\]", name)
                self.assertLessEqual(len(line.encode("utf-8")), 255, name)
        return texts

    def gdecor_help(self):
        texts = self.decor_rows(housing_sql.read("world", "gdecor_command_help"))
        self.assertTrue({"gdecor trade", "gdecor filter", "gdecor pickgo"} <= texts.keys())
        return texts | {"worlddecor" + name[6:]: text for name, text in texts.items()}

    def test_selection_and_trade_help_covers_the_registered_actions(self):
        commands = self.gdecor_help()
        for root in ("gdecor", "worlddecor"):
            for name in ("filter", "pickgo", "trade"):
                self.assertEqual(commands[root + " " + name], commands["gdecor " + name])
            self.assertIn(".worldsettings", commands[root + " filter"])
            self.assertIn("WMO", commands[root + " pickgo"])
            trade = commands[root + " trade"]
            for verb in ("list", "item", "give", "shop", "buy", "sell", "accept", "cancel"):
                self.assertIn(".gdecor trade " + verb + " ", trade)
            for token in ("15 м", "5%", "60 секунд", "Battle.net", "/nntrade", "3067"):
                self.assertIn(token, trade)

    def test_group_blueprint_help_covers_personal_stock_and_confirmed_operations(self):
        help_text = self.gdecor_help()
        for root in ("gdecor", "worlddecor"):
            for suffix in ("", " help"):
                self.assertIn(".gdecor help bp", help_text[root + suffix])
            bp = help_text[root + " bp"]
            for verb in ("list", "save decor", "save go", "tree plan", "check plan", "copy decor", "copy go",
                         "store", "spawn", "erase", "confirm"):
                self.assertIn(".gdecor bp " + verb + " ", bp)
            for token in ("D123", "GUID спавна", "60 секунд", "одноразовый код", ".gm on", ".gm off",
                          "3114", "3115", "3116", ".worldsettings", "/nnplot off", "/nngroup", "трёх цветов"):
                self.assertIn(token, bp)

    def test_group_exchange_help_is_explicit_and_preserves_single_examples(self):
        help_text = self.gdecor_help()
        header = (ROOT / "src/server/game/Accounts/RBAC.h").read_text(encoding="utf-8")
        permissions = dict(re.findall(r"RBAC_PERM_COMMAND_GOBJECT_GROUP_(CREATE|ADD|DELETE)\s*=\s*(\d+)", header))
        for root in ("gdecor", "worlddecor"):
            for suffix in ("", " help", " target", " info", " group"):
                self.assertIn(".gdecor help convert", help_text[root + suffix])
            self.assertIn(".gobject group info", help_text[root + " group"])
            convert = help_text[root + " convert"]
            reverse = help_text[root + " fromgo"]
            for text in (convert, reverse):
                self.assertIn("любого участника", text)
                self.assertIn("вся группа останется без изменений", text)
                self.assertIn(permissions["DELETE"], text)
                self.assertIn("100 м", text)
                self.assertIn("2–129", text)
            for action in ("CREATE", "ADD"):
                self.assertIn(permissions[action], convert)
            for text, example in ((convert, r"\.gdecor convert \d+ go \d+"),
                                  (convert, r"\.gdecor convert \d+ decor \d+"),
                                  (reverse, r"\.gdecor fromgo \d+")):
                self.assertRegex(text, example + r" group\b")
                self.assertRegex(text, example + r"\b(?! group)")
            self.assertIn("исходные связи", reverse)
            self.assertIn("к её корню", reverse)

    def test_spawn_help_separates_placement_and_spawn_ids(self):
        help_text = self.gdecor_help()
        header = (ROOT / "src/server/game/Accounts/RBAC.h").read_text(encoding="utf-8")
        for root in ("gdecor", "worlddecor"):
            for suffix in ("", " help"):
                self.assertIn("fromgo", help_text[root + suffix])
            convert = help_text[root + " convert"]
            reverse = help_text[root + " fromgo"]
            for text in (convert, reverse):
                for token in ("GUID спавна", ".worldsettings", "/nnplot off", ".gm on", ".gm off", "3114", "3116"):
                    self.assertIn(token, text)
            for command, text in (("add", convert), ("delete", convert), ("delete", reverse)):
                permission = re.search(rf"RBAC_PERM_COMMAND_GOBJECT_{command.upper()}\s*=\s*(\d+)", header)[1]
                self.assertIn(f".gobject {command} ({permission})", text)
            self.assertRegex(convert, r"\.gdecor convert \d+ go \d+")
            self.assertRegex(convert, r"\.gdecor convert \d+ decor \d+")
            self.assertRegex(reverse, r"\.gdecor fromgo \d+")
            self.assertIn(".gobject target", reverse)
            self.assertIn(".gobject move", help_text[root + " bring"])
            for suffix in (" store", " return", " editgo"):
                self.assertIn(".gdecor fromgo", help_text[root + suffix])

    def test_world_help_matches_registered_commands(self):
        names = [name for name, _, _ in self.registrations()]
        effective = {}
        for section in ("property_command_help", "collection_command_help", "gobject_command_help"):
            sql = housing_sql.read("world", section)
            rows = re.findall(r"\(\s*'([^']+)'\s*,\s*'((?:''|[^'])+)'\s*\)", sql)
            updates = dict(rows)
            self.assertTrue(rows, section)
            self.assertEqual(len(updates), len(rows), section)
            self.assertFalse(effective.keys() & updates.keys(), section)
            effective.update(updates)
            for name, text in rows:
                syntax, sep, body = text.partition(r"\n")
                self.assertTrue(syntax == "." + name or syntax.startswith("." + name + " "), name)
                self.assertTrue(sep and body.strip(), name)
        self.assertIn("rps home grant", names)
        decor = self.gdecor_help()
        self.assertCountEqual(decor, [name for name in names if name.split()[0] in ("gdecor", "worlddecor")])
        self.assertFalse(effective.keys() & decor.keys())
        effective.update(decor)
        for name, args in (("gdecor help", " [подкоманда]"), ("gdecor duplicate", " <ID> <revision>"),
                           ("gdecor convert", " <ID> <форма> <revision> [group]"), ("gdecor return", " <ID> <revision>"),
                           ("gdecor bring", " <ID> <revision>"), ("gdecor fromgo", " <GUID спавна> [group]"),
                           ("gdecor editgo", " <GUID спавна>"), ("gdecor endgo", ""),
                           ("gdecor pickgo", " <GUID спавна>"), ("gdecor filter", " [0–3]"),
                           ("gdecor trade", " list [страница]"),
                           ("rps home stock", " [страница]"), ("rps home items", " [страница]"),
                           ("rps home place", " <itemId>"), ("rps home return", " <itemId>"),
                           ("rps home allowmove", " <itemId> <GUID персонажа> [минуты]"),
                           ("rps home denymove", " <itemId> <GUID персонажа>"),
                           ("rps home moves", " [страница]"), ("rps home move", " <itemId>"),
                           ("rps home edit", " [requestId]")):
            self.assertEqual(effective[name].partition(r"\n")[0], "." + name + args)
            for line in effective[name].split(r"\n"):
                self.assertLessEqual(len(line.encode("utf-8")), 255, name)
        self.assertEqual(len(names), len(set(names)))
        self.assertCountEqual(effective.keys(), names + ["gobject " + cmd for cmd in self.backfill])

    def test_help_upsert_preserves_custom_go_and_refreshes_allowed_aliases(self):
        # Exercise the actual alias allowlist and stock-text predicate on both installs.
        sql = housing_sql.read("world", "property_command_help", "collection_command_help",
                               "gdecor_command_help", "gobject_command_help")
        sql = sql.replace("ON DUPLICATE KEY UPDATE", "ON CONFLICT(name) DO UPDATE SET")
        sql = sql.replace("VALUES(`help`)", "excluded.`help`").replace(r"\n", "\n")
        db = sqlite3.connect(":memory:")
        self.addCleanup(db.close)
        db.create_function("IF", 3, lambda condition, yes, no: yes if condition else no)
        db.create_function("CONCAT", 2, lambda a, b: a + b)
        db.create_function("SHA2", 2, lambda text, bits: hashlib.new(f"sha{bits}", text.encode()).hexdigest())
        db.executescript("""
            CREATE TABLE command(name TEXT PRIMARY KEY, help TEXT NOT NULL);
            INSERT INTO command VALUES ('gobject move', 'custom'), ('gobject add', ''),
                ('gdecor extra', 'untouched'), ('worlddecor bp', 'old'),
                ('gdecor trade', 'old'), ('worlddecor filter', 'old'), ('worlddecor pickgo', 'old');
        """)
        db.executescript(sql)
        commands = dict(db.execute("SELECT name,help FROM command"))
        names = [name for name, _, _ in self.registrations()]
        self.assertCountEqual(commands, names + ["gobject " + cmd for cmd in self.backfill] + ["gdecor extra"])
        self.assertEqual(commands["gobject move"], "custom")
        self.assertTrue(commands["gobject add"].startswith(".gobject add "))
        self.assertEqual(commands["gdecor extra"], "untouched")
        self.assertNotIn("worlddecor extra", commands)
        for name, text in self.gdecor_help().items():
            self.assertEqual(commands[name], text.replace("''", "'").replace(r"\n", "\n"), name)
        db.executescript(sql)
        self.assertEqual(dict(db.execute("SELECT name,help FROM command")), commands)

    def test_command_permissions(self):
        header = (ROOT / "src/server/game/Accounts/RBAC.h").read_text(encoding="utf-8")
        constants = {name: int(value) for name, value in re.findall(r"(RBAC_PERM_COMMAND_\w+)\s*=\s*(\d+)", header)}
        personal_home = {"rps home " + cmd for cmd in ("stock", "items", "place", "return",
                                                       "allowmove", "denymove", "moves", "move", "edit")}
        actual = {name: constants[permission.removeprefix("rbac::")] for name, _, permission in self.registrations()
                  if not name.startswith("rps home") or name in personal_home}
        expected = {"worldsettings": 3067, "collection": 3068}
        decor = self.gdecor_help()
        for root in ("gdecor", "worlddecor"):
            expected[root] = 3067
            expected[root + " transfer"] = 3111
            expected[root + " convert"] = 3115
            expected[root + " fromgo"] = 3115
            expected.update((root + " " + cmd, 3067) for cmd in ("help", "bp", "edit", "pickgo", "filter", "trade",
                                                                  "near", "target", "info", "stock",
                                                                  "match", "group", "attach", "detach", "return", "bring"))
            expected.update((root + " " + cmd, 3112) for cmd in ("add", "duplicate", "store", "move", "turn", "scale"))
            expected.update((root + " " + cmd, 3116) for cmd in ("editgo", "endgo"))
        for name, help_text in decor.items():
            self.assertRegex(help_text, rf"\b{expected[name]}\b", name)
        expected.update((name, 3067) for name in personal_home)
        expected.update(("collection " + cmd, 3069) for cmd in ("add", "remove", "list", "meshprobe"))
        self.assertEqual(actual, expected)

    def test_gdecor_aliases_share_handlers_and_help_dispatch(self):
        handlers = {name: handler for name, handler, _ in self.registrations()}
        primary = {name.removeprefix("gdecor"): fn for name, fn in handlers.items() if name.startswith("gdecor")}
        aliases = {name.removeprefix("worlddecor"): fn for name, fn in handlers.items() if name.startswith("worlddecor")}
        self.assertEqual(primary, aliases)
        settings = (self.scripts / "WorldSettings/custom_worldsettings_commands.cpp").read_text(encoding="utf-8")
        topic = settings.split("static bool " + primary[" help"] + "(", 1)[1].split("\n        }", 1)[0]
        self.assertIn("return " + primary[""] + "(handler)", topic)
        self.assertIn('SendCommandHelpFor(*handler, "gdecor "', topic)

    def test_world_decor_gm_guards(self):
        world = self.scripts / "WorldSettings"
        build = (world / "custom_worlddecor_build_commands.cpp").read_text(encoding="utf-8")
        guard = build.split("static Player* Builder(", 1)[1].split("\n        }", 1)[0]
        self.assertIn('permission->GetName() != "Command: worlddecor build"', guard)
        self.assertIn("GetSecurity() < SEC_GAMEMASTER", guard)
        self.assertIn("!handler->HasPermission(rbac::RBAC_PERM_COMMAND_WORLDDECOR_BUILD)", guard)
        self.assertIn("!handler->HasPermission(rbac::RBAC_PERM_COMMAND_WORLDSETTINGS)", guard)
        for entry in ("HandleAdd", "HandleDuplicate", "Change"):
            body = build.split("static bool " + entry + "(", 1)[1].split("\n        }", 1)[0]
            self.assertIn("Builder(handler)", body, entry)
        for action in ("Move", "Turn", "Scale", "Store"):
            body = build.split("static bool Handle" + action + "(", 1)[1].split("\n        }", 1)[0]
            self.assertIn("Change(handler, id, Action::" + action, body, action)
        settings = (world / "custom_worldsettings_commands.cpp").read_text(encoding="utf-8")
        transfer = settings.split("static bool HandleDecorTransfer(", 1)[1].split("\n        }", 1)[0]
        self.assertIn("GetSecurity() < SEC_GAMEMASTER", transfer)
        self.assertIn("!handler->HasPermission(rbac::RBAC_PERM_COMMAND_WORLDDECOR_TRANSFER)", transfer)

    def test_duplicate_checks_current_placement_and_uses_fresh_stock(self):
        source = (self.scripts / "WorldSettings/custom_worlddecor_build_commands.cpp").read_text(encoding="utf-8")
        duplicate = source.split("static bool HandleDuplicate(", 1)[1].split("\n        }", 1)[0]
        guards, args = duplicate.split("return Place(", 1)
        for check in ("InScope(*player, context, *source)", "Store::CanUsePlacement(*player, *source)",
                      "Render::VisibleTo(*player, *source)", "Store::Pending(id)", "source->Revision != revision"):
            self.assertIn(check, guards)
        self.assertIn("source->Entry, {}, source", args)
        place = source.split("static bool Place(", 1)[1].split("\n        }", 1)[0]
        self.assertIn("TakeForCommand(*player, entry, storedId.value_or(0), decor)", place)
        copied = re.findall(r"row\.(\w+)\s*=\s*source->(\w+)", place)
        self.assertCountEqual(copied, [(field, field) for field in ("RotX", "RotY", "RotZ", "RotW", "Scale")])

    def test_rejected_placement_commands_cannot_disclose_unselectable_decor(self):
        source = (self.scripts / "WorldSettings/custom_worldsettings_commands.cpp").read_text(encoding="utf-8")

        def body(name):
            return source.split("static bool " + name + "(", 1)[1].split("\n        }", 1)[0]

        guard = "!RpsWorldDecor::Selectable(player, *item)"
        self.assertIn(guard, body("InspectDecor"))
        self.assertIn("!RpsWorldDecor::Selectable(*player, *item)", body("HandleDecorNear"))
        change = body("ChangePersonalPlacement")
        placement = change.split("ImportSpawn(handler, item->SpawnGuid, id, revision)", 1)[1]
        checks, details = placement.split("auto const children = Decor::Children(id);", 1)
        self.assertIn(guard, checks)
        self.assertIn("return true;", checks.split(guard, 1)[1])
        self.assertNotIn("item->Revision", checks)
        self.assertIn("item->Revision, Source(*item)", details)

    def test_personal_placement_commands_share_revision_and_scope_checks(self):
        source = (self.scripts / "WorldSettings/custom_worldsettings_commands.cpp").read_text(encoding="utf-8")
        for name in ("Convert", "Return", "Bring"):
            command = source.split("static bool HandleDecor" + name + "(", 1)[1].split("\n        }", 1)[0]
            self.assertIn("ChangePersonalPlacement(handler, id, revision,", command)
        change = source.split("static bool ChangePersonalPlacement(", 1)[1].split("\n        }", 1)[0]
        checks, enqueue = change.split("auto done = PersonalCompletion", 1)
        for guard in ("WorldMode::Personal", "RpsWorldDecor::SessionId(player)", "RpsWorldDecor::Editing(player)",
                      "OwnPlacement(player, *item, context)", "Decor::CanUsePlacement(player, *item)",
                      "Render::VisibleTo(player, *item)", "item->Revision != revision", "Decor::Pending(id)",
                      "item->ParentId", "Decor::Children(id)", "PersonalAction::Bring && !item->GameObjectEntry"):
            self.assertIn(guard, checks)
        self.assertIn("convert && !RpsCollection::CanConvert(player)", checks)
        self.assertIn("!convert && (mode != WorldMode::Personal || item->Service)", checks)
        self.assertIn("mode != (item->Service ? WorldMode::Service : WorldMode::Personal)", checks)
        self.assertIn("action == PersonalAction::ToGo && !RpsCollection::ConversionEnabled()", checks)
        for write in ("Decor::Convert(owner, id, revision, false,", "Decor::Remove(owner, id, revision,", "Decor::Move(owner, next,"):
            self.assertIn(write, enqueue)
        self.assertIn("!item->GameObjectEntry && OwnPlacement", source)
        self.assertIn("!live->GameObjectEntry && OwnPlacement", source)

    def test_spawn_commands_use_one_import_path_and_keep_revision_checks(self):
        source = (self.scripts / "WorldSettings/custom_worldsettings_commands.cpp").read_text(encoding="utf-8")

        def body(name):
            return source.split("static bool " + name + "(", 1)[1].split("\n        }", 1)[0]

        self.assertIn("ImportSpawn(handler, guid)", body("HandleDecorFromGo"))
        self.assertIn("Spawn::Import(*handler->GetPlayer(), guid, error, expectedId, expectedRevision)",
                      body("ImportSpawn"))
        change = body("ChangePersonalPlacement")
        # A bound spawn may have moved. Its visible pose belongs to .gobject, not the old scene row.
        bound, placement = change.split("Render::VisibleTo(player, *item)", 1)
        checks, _ = bound.split("ImportSpawn(handler, item->SpawnGuid, id, revision)", 1)
        for guard in ("OwnSpawn(player, *item)", "action != PersonalAction::ToDecor", "item->Revision != revision"):
            self.assertIn(guard, checks)
        self.assertIn("Spawn::Export(player, id, revision, error)", placement)

    def test_permanent_go_editor_is_separate_from_collection_stock(self):
        source = (self.scripts / "WorldSettings/custom_worldsettings_commands.cpp").read_text(encoding="utf-8")
        guard = source.split("static Player* GoEditor(", 1)[1].split("\n        }", 1)[0]
        self.assertIn("RpsCollection::CanEditPermanentGo(*player)", guard)
        for name, operation in (("EditGo", "Open"), ("EndGo", "Close")):
            body = source.split("static bool HandleDecor" + name + "(", 1)[1].split("\n        }", 1)[0]
            self.assertLess(body.index("GoEditor(handler)"), body.index("RpsCollection::GoEdit::" + operation + "("))
            self.assertNotIn("Decor::Remove(", body)
            self.assertNotIn("Decor::Create(", body)
            if name == "EditGo":
                self.assertIn("RpsWorldDecor::SessionId(*player)", body)
                self.assertIn("RpsWorldDecor::CanEdit(*player", body)

    def test_home_collection_commands_require_owner_and_reply_to_current_login(self):
        source = (self.scripts / "Properties/custom_property_commands.cpp").read_text(encoding="utf-8")
        owner = source.split("static Player* HomeOwner(", 1)[1].split("\n        }", 1)[0]
        for check in ("RpsCollection::HomesEnabled()", "RpsCollection::WorldMode::Personal",
                      "home->Owner != player->GetGUID().GetCounter()", "HasValidPropertyVisit()",
                      "IsPropertyGuest()", "IsPropertyPreview()"):
            self.assertIn(check, owner)
        for handler, operations in (("ListItems", ("List",)), ("ChangeItem", ("Place", "ReturnItem"))):
            body = source.split("static bool " + handler + "(", 1)[1].split("\n        }", 1)[0]
            for operation in operations:
                self.assertLess(body.index("HomeOwner(handler)"), body.index("RpsCollection::Home::" + operation + "("))
        callback = source.split("static bool ChangeItem(", 1)[1].split("auto done = ", 1)[1].split("};", 1)[0]
        for check in ("ObjectAccessor::FindConnectedPlayer(guid)", "current->GetInGameTime() != login",
                      "current->GetActivePropertyId() != home", "current->GetSession()->GetBattlenetAccountId() != account"):
            self.assertLess(callback.index(check), callback.index("ChatHandler chat"))
        self.assertIn("if (!committed)", callback)

    def test_guest_move_commands_keep_grants_owner_only(self):
        source = (self.scripts / "Properties/custom_property_commands.cpp").read_text(encoding="utf-8")

        def body(name):
            return source.split("static bool " + name + "(", 1)[1].split("\n        }", 1)[0]

        grant = body("ChangeMoveGrant")
        self.assertIn("RpsCollection::GuestMoveEnabled()", grant)
        self.assertIn("HomeOwner(handler)", grant)
        self.assertIn("minutes.value_or(60)", body("AllowMove"))
        self.assertIn("ChangeMoveGrant(handler, item, recipient, {})", body("DenyMove"))
        self.assertIn("!*minutes || *minutes > 10080", grant)
        for operation in ("Allow", "Deny"):
            self.assertIn("RpsCollection::Guest::" + operation + "(", grant)
        guest = source.split("static Player* GuestMover(", 1)[1].split("\n        }", 1)[0]
        self.assertIn("RpsCollection::GuestMoveEnabled()", guest)
        self.assertIn("RpsCollection::WorldMode::Personal", guest)
        self.assertNotIn("HomeOwner(", guest)
        for command, operation in (("Moves", "List"), ("Move", "Move")):
            action = body(command)
            self.assertNotIn("HomeOwner(", action)
            self.assertIn("GuestMover(handler)", action)
            self.assertIn("RpsCollection::Guest::" + operation + "(", action)
        self.assertIn("page.value_or(1)", body("Moves"))
        self.assertIn("RpsCollection::HousingCatalogEnabled()", body("Help"))
        self.assertIn("RpsCollection::GuestMoveEnabled()", body("Help"))

    def test_guest_editor_preserves_request_id_and_separate_visit_permission(self):
        source = (self.scripts / "Properties/custom_property_commands.cpp").read_text(encoding="utf-8")
        self.assertRegex(source, r'\{\s*"rps home edit",\s*GuestEdit,\s*rbac::RBAC_PERM_COMMAND_WORLDSETTINGS,\s*Console::No')
        self.assertRegex(source, r'if \(verb == "edit"\)\s+return RpsCollection::GuestEditorEnabled\(\)')
        action = source.split("static bool GuestEdit(", 1)[1].split("\n        }", 1)[0]
        self.assertIn("Optional<uint32> requestId", action)
        self.assertIn("RpsCollection::GuestEditor::Request(*player, requestId.value_or(0))", action)
        # All denials must pass through Request so the addon's pending request can finish.
        self.assertNotIn("GuestMover(", action)
        self.assertNotIn("HomeOwner(", action)
        self.assertNotIn("SendSysMessage", action)

        market = (ROOT / "src/server/game/RolePlay/RoleplayPropertyMarket.cpp").read_text(encoding="utf-8")
        visit = market.split('if (op == "visit")', 1)[1].split("};", 1)[0]
        self.assertIn('{ "canEdit", CanEdit(player, visit->PropertyId) ? "1" : "0" }', visit)
        self.assertRegex(visit, r'"canMove",\s*visit->Guest && !visit->Preview &&\s*'
                                r'RpsCollection::GuestEditor::Allowed\(player\) \? "1" : "0"')

    def test_world_decor_role_grants_and_id_conflicts(self):
        # Preserve the actual SELECT predicates. Even a case-only mismatch must not grant an unrelated permission.
        auth = ROOT / "sql/custom/auth"
        sql = "\n".join((auth / name).read_text(encoding="utf-8") for name in (
            "2026_11_12_00_worldsettings_rbac.sql", "2026_12_04_00_collection_rbac.sql"))
        sql = sql.replace("SET NAMES utf8mb4;", "").replace("INSERT IGNORE", "INSERT OR IGNORE")
        sql = sql.replace("ON DUPLICATE KEY UPDATE `name` = VALUES(`name`)", "ON CONFLICT(id) DO UPDATE SET name=excluded.name")
        sql += "\n" + housing_sql.sqlite_auth()
        db = sqlite3.connect(":memory:")
        self.addCleanup(db.close)
        db.executescript("""
            PRAGMA foreign_keys = ON;
            CREATE TABLE rbac_permissions(id INT PRIMARY KEY, name TEXT COLLATE NOCASE);
            CREATE TABLE rbac_linked_permissions(
                id INT REFERENCES rbac_permissions(id), linkedId INT REFERENCES rbac_permissions(id),
                PRIMARY KEY(id,linkedId));
            INSERT INTO rbac_permissions VALUES
                (195,'Role: Sec Level Player'), (196,'Role: Administrator Commands'),
                (197,'Role: Gamemaster Commands'), (199,'Role: Player Commands'),
                (3111,'unrelated'), (3112,'Command: worlddecor BUILD');
        """)
        db.executescript(sql)
        base = [(195, 3067), (195, 3068), (197, 3069),
                (197, 3103), (197, 3104), (196, 3105), (197, 3106), (199, 3107),
                (196, 3108), (199, 3110), (197, 3114), (195, 3115), (197, 3116)]
        self.assertCountEqual(db.execute("SELECT * FROM rbac_linked_permissions"), base)
        self.assertCountEqual(db.execute("SELECT * FROM rbac_permissions WHERE id IN (3111,3112)"),
                              [(3111, "unrelated"), (3112, "Command: worlddecor BUILD")])
        db.execute("DELETE FROM rbac_permissions WHERE id IN (3111,3112)")
        db.executescript(sql)
        db.executescript(sql)
        self.assertCountEqual(db.execute("SELECT * FROM rbac_permissions WHERE id IN (3111,3112)"),
                              [(3111, "Command: worlddecor transfer"), (3112, "Command: worlddecor build")])
        self.assertCountEqual(db.execute("SELECT * FROM rbac_linked_permissions"), base + [(197, 3111), (197, 3112)])


if __name__ == "__main__":
    unittest.main()
