"""Exercise the prepared race-change SQL against isolated rows, never a game DB."""

import re
import sqlite3
import unittest
from pathlib import Path


SERVER = Path(__file__).resolve().parents[1] / "src/server"
SQL_SOURCE = (SERVER / "database/Database/Implementation/CharacterDatabase.cpp").read_text(encoding="utf-8")


def statement(name):
    match = re.search(
        rf'PrepareStatement\({name},\s*((?:"[^"]+"\s*)+),\s*CONNECTION_ASYNC\)',
        SQL_SOURCE,
    )
    if not match:
        raise AssertionError(f"Missing asynchronous statement {name}")
    return "".join(re.findall(r'"([^"]+)"', match[1]))


class CharacterChangeSQL(unittest.TestCase):
    def test_confirm_or_roll_back_one_character(self):
        db = sqlite3.connect(":memory:")
        self.addCleanup(db.close)
        db.execute("CREATE TABLE characters (guid INTEGER PRIMARY KEY, account, online, deleteDate, "
                   "name, level, map, class, race, gender, at_login, extra_flags, knownTitles)")
        db.execute("CREATE TABLE group_member (guid, memberGuid)")
        guid = 2**32 + 42
        race_pending, reset_talents, resurrect, race_changed = 0x80, 0x04, 0x100, 0x200
        before = (race_pending | reset_talents, "Original", 1, 0, 2)
        after = (resurrect | reset_talents, "Changed", 3, 1, 2 | race_changed)
        for key in (42, guid):
            db.execute("INSERT INTO characters VALUES (?, 11, 0, NULL, 'Original', 10, 0, 1, 1, 0, ?, 2, '')",
                       (key, before[0]))
        db.commit()
        read = statement("CHAR_SEL_CHAR_RACE_OR_FACTION_CHANGE_INFOS")

        def snapshot(key):
            row = db.execute(read, (key, 11)).fetchone()
            return (row[0], *row[6:])

        self.assertIsNone(db.execute(read, (guid, 12)).fetchone())
        for commit in (False, True):
            with self.subTest(commit=commit):
                db.execute("BEGIN")
                db.execute(statement("CHAR_UPD_ADD_AT_LOGIN_FLAG"), (resurrect, guid))
                db.execute(statement("CHAR_UPD_NAME_BY_GUID"), ("Changed", guid))
                db.execute(statement("CHAR_UPD_REM_AT_LOGIN_FLAG"), (race_pending, guid))
                # The corresponding C++ test checks the actual bound types and order.
                db.execute(statement("CHAR_UPD_CHAR_RACE"), (3, 1, race_changed, guid))
                self.assertEqual(snapshot(guid), after)
                self.assertEqual(snapshot(42), before)
                if commit:
                    db.commit()
                else:
                    db.rollback()
                self.assertEqual(snapshot(guid), after if commit else before)


if __name__ == "__main__":
    unittest.main()
