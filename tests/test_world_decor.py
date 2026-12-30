"""Run the world decor store's actual SQL against a private in-memory database."""

import re
import sqlite3
import struct
import unittest
from pathlib import Path
from unittest.mock import patch

if __package__:
    from . import housing_sql
else:
    import housing_sql


ROOT = Path(__file__).resolve().parents[1]
CPP = (ROOT / "src/server/game/RolePlay/RoleplayWorldDecorStore.cpp").read_text(encoding="utf-8")
LINKS = (ROOT / "src/server/game/RolePlay/RoleplayWorldDecorLinks.cpp").read_text(encoding="utf-8")
META = (ROOT / "src/server/game/RolePlay/RoleplayCollectionGroupMeta.cpp").read_text(encoding="utf-8")
DDL = housing_sql.read("characters", "world_decor")
GROUPING = housing_sql.read("characters", "world_decor_grouping")
DYES = housing_sql.read("characters", "world_decor_dyes").replace(" ENGINE=InnoDB", "")
OWNER, OTHER, DELETED = 2**32 + 11, 2**32 + 12, 2**32 + 13
ID = 2**47 - 1


def statement(prefix, source=CPP, *, read_dyes=None):
    """Keep the C++ binding order, including repeated arguments and nested SQL fragments."""
    literals = r'(?:"[^"\n]*"\s*)+'
    calls = re.finditer(rf'(?:tx->PAppend|Trinity::StringFormat|CharacterDatabase\.Query)\(\s*({literals})([^)]*)\)', source)
    for call in calls:
        sql = "".join(re.findall(r'"([^"]*)"', call[1]))
        if sql.startswith(prefix):
            # The optional dye projection contains commas inside a string literal.
            args = [arg.strip() for arg in re.findall(r'(?:[^",]|"[^"]*")+', call[2]) if arg.strip()]
            if len(args) != sql.count("{}"):
                raise ValueError(f"Unexpected binding list for {prefix}")
            bindings = []
            for arg in args:
                choice = re.fullmatch(r'readDyes\s*\?\s*"([^"]*)"\s*:\s*"([^"]*)"', arg)
                if choice and read_dyes is not None:
                    bindings.append(choice[1] if read_dyes else choice[2])
                elif arg in ("change", "condition"):
                    bindings.append(f"{{{arg}}}")
                elif re.fullmatch(r"\w+(?:\.\w+)*(?:\[\d+\])?", arg):
                    bindings.append(":" + arg.replace(".", "_").replace("[", "_").replace("]", ""))
                else:
                    raise ValueError(f"Unexpected binding {arg!r} for {prefix}")
            return sql.format(*bindings)
    raise ValueError(f"Missing store statement {prefix}")


INSERT = statement("INSERT INTO rps_world_decor (")
LOAD = statement("SELECT h.lastId", read_dyes=False)
LOAD_DYES = statement("SELECT h.lastId", read_dyes=True)
LOAD_RETURNS = statement("SELECT d.id,d.ownerGuid,d.decorEntry,d.revision,p.dye0,p.dye1,p.dye2")
DYE_REVISION = statement("UPDATE rps_world_decor SET revision=revision+1")
# SQLite's equivalent upsert uses the same primary key and column assignments.
DYE_WRITE = statement("INSERT INTO rps_world_decor_dye(").replace(
    "ON DUPLICATE KEY UPDATE", "ON CONFLICT(id) DO UPDATE SET")
DYE_WRITE = re.sub(r"VALUES\((dye[012])\)", r"excluded.\1", DYE_WRITE)
VERIFY = statement("SELECT d.nonce")
VERIFY_BRANCH = statement("SELECT r.*,").replace(":sql", VERIFY)
VERIFY_DETACH = statement("SELECT v.*, (SELECT COUNT(*) FROM rps_world_decor f WHERE (f.id").replace(":sql", VERIFY)
# SQLite can exercise the precondition but not the InnoDB lock.
CHECK_PARENT = statement("INSERT INTO rps_world_decor_guard").replace(" FOR UPDATE", "")
CHECK_DETACH = statement(
    "INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
    "WHERE EXISTS (SELECT 1 FROM rps_world_decor_link WHERE childId IN (").replace(" FOR UPDATE", "")
REMOVE_META = statement("DELETE FROM rps_collection_group_meta", META)
REMOVE_DYES = statement("DELETE FROM rps_world_decor_dye")
UPDATE = statement("UPDATE rps_world_decor SET {}")
RESTORE = statement("UPDATE rps_world_decor SET removed=0")
MOVE = UPDATE.format(change=statement("posX="), condition="")
TRANSFER = UPDATE.format(change=statement("ownerGuid="), condition=statement(" AND EXISTS"))
REMOVE = UPDATE.format(change=re.search(r'change = "(removed=[^"]+)";', CPP)[1], condition="")
LOAD_LINKS = statement("SELECT l.childId", LINKS)
LINK = statement("INSERT INTO rps_world_decor_link", LINKS)
UNLINK = statement("DELETE FROM rps_world_decor_link", LINKS)
GUARD = statement("INSERT INTO rps_world_decor_guard", LINKS)
PLACEMENT = dict(next_Id=ID, next_Owner=OWNER, next_Map=0, next_Phase=2**40 + 3, next_Layers=0x80000001,
                 next_Entry=103, next_X=-23.0, next_Y=56.5, next_Z=12, next_RotX=0, next_RotY=0,
                 next_RotZ=0, next_RotW=1, next_Scale=1.5, nonce=999)


class WorldDecorSQL(unittest.TestCase):
    def open_store(self):
        db = sqlite3.connect(":memory:")
        self.addCleanup(db.close)
        db.execute("PRAGMA foreign_keys=ON")
        db.create_function("ROW_COUNT", 0, lambda: db.execute("SELECT changes()").fetchone()[0])
        return db

    def setUp(self):
        self.db = self.open_store()
        # Retain primary key and CHECKs. SQLite lacks inline secondary keys and engine options.
        ddl = re.sub(r"^\s*KEY `[^\n]+,", "", DDL + "\n" + GROUPING, flags=re.MULTILINE).replace(" ENGINE=InnoDB", "")
        self.db.executescript(ddl)
        self.db.execute("CREATE TABLE characters(guid INTEGER PRIMARY KEY, deleteDate INTEGER, "
                        "account INTEGER, deleteInfos_Account INTEGER)")
        self.db.executemany("INSERT INTO characters VALUES(?, ?, ?, ?)",
                            [(OWNER, None, 10, None), (OTHER, None, 20, None), (DELETED, 1, 0, 20)])
        self.db.execute(INSERT, PLACEMENT)
        self.db.commit()

    def change(self, query, owner=OWNER, revision=1, target=OTHER, nonce=1000, decor_id=ID, x=58.25, scale=0.25):
        args = dict(PLACEMENT, old_Id=decor_id, old_Owner=owner, old_Revision=revision,
                    next_Owner=target, next_GameAccountId=20, nonce=nonce, next_X=x, next_Scale=scale)
        return self.db.execute(query, args).rowcount

    def restore(self, revision=2, owner=OWNER, entry=103, nonce=1001, decor_id=ID):
        args = dict(PLACEMENT, next_Id=decor_id, next_Owner=owner, next_Entry=entry, next_Revision=revision, nonce=nonce,
                    next_Map=1, next_Phase=2**40 + 7, next_Layers=0x80000002,
                    next_X=1.5, next_Y=-17.5, next_Z=118.25, next_Scale=0.5,
                    next_RotX=0.2, next_RotY=-0.4, next_RotZ=0.4, next_RotW=0.8)
        return self.db.execute(RESTORE, args).rowcount

    def receipt(self, decor_id=ID):
        return self.db.execute(VERIFY, {"id": decor_id}).fetchone()

    def guard(self):
        self.db.execute(GUARD, {"expected": 1})

    def dye(self, colors, owner=OWNER, revision=1, nonce=1000, decor_id=ID):
        self.db.execute(DYE_REVISION, dict(nonce=nonce, id=decor_id, owner=owner, revision=revision))
        self.guard()
        self.db.execute(DYE_WRITE, dict(id=decor_id, colors_0=colors[0], colors_1=colors[1], colors_2=colors[2]))

    def returned_copies(self):
        rows = self.db.execute(LOAD_RETURNS).fetchall()
        if rows == [(None,) * 7]:
            return []
        self.assertTrue(rows)
        self.assertTrue(all(None not in row for row in rows))
        return rows

    def branch_receipt(self, *children):
        ids = {f"child{i}": child for i, child in enumerate(children)}
        sql = VERIFY_BRANCH.replace(":ids", ",".join(":" + key for key in ids))
        return self.db.execute(sql, dict(ids, id=ID, write_Nonce=1000)).fetchone()

    def link(self, child, parent, x=2.0):
        self.db.execute(LINK, dict(childId=child, after_ParentId=parent, after_X=x, after_Y=0, after_Z=0,
                                   after_RotX=0, after_RotY=0, after_RotZ=0, after_RotW=1))

    def unlink(self, child, parent):
        self.db.execute(UNLINK, dict(childId=child, oldParentId=parent))
        self.guard()

    def chain(self, size=3):
        with self.db:
            for i in range(1, size):
                self.db.execute(INSERT, dict(PLACEMENT, next_Id=ID - i, next_X=PLACEMENT["next_X"] + 2 * i))
                self.link(ID - i, ID - i + 1)

    def detach_scene(self):
        self.chain(4)
        meta = housing_sql.read("characters", "collection_group_meta").split(" ENGINE=InnoDB")[0]
        self.db.executescript(DYES + "\n" + meta)
        with self.db:
            self.db.execute("INSERT INTO rps_collection_group_meta SELECT id, ownerGuid, decorEntry, "
                            "0.5, 1.5, '' FROM rps_world_decor")
            self.db.execute("INSERT INTO rps_world_decor_dye SELECT id, 11, 0, 7 FROM rps_world_decor")

    def detach(self, target, parent, followers):
        # Replay the world SQL for an explicit snapshot. All rows started at revision 1.
        with self.db:
            self.change(REMOVE, decor_id=target)
            self.guard()
            if parent:
                self.unlink(target, parent)
            for child, support in followers:
                self.change(MOVE, decor_id=child, x=PLACEMENT["next_X"] + 2 * (ID - child), scale=PLACEMENT["next_Scale"])
                self.guard()
                self.unlink(child, support)
            ids = str(target) + "".join(f",{child}" for child, _ in followers)
            self.db.execute(CHECK_DETACH.replace(":ids", ids).replace(":parents", str(target) if parent else ids))
            self.db.execute(REMOVE_META, {"decorId": target})
            self.db.execute(REMOVE_DYES, {"id": target})

    def assert_detach_rejected(self, target, parent, followers):
        before = list(self.db.iterdump())
        with self.assertRaisesRegex(sqlite3.IntegrityError, "rps_world_decor_guard"):
            self.detach(target, parent, followers)
        self.assertEqual(list(self.db.iterdump()), before)

    def test_attachment_checks_current_parent_before_writing(self):
        parent = dict(parent_Id=ID, parent_Owner=OWNER, parent_Revision=1, parent_Map=0,
                      parent_Phase=PLACEMENT["next_Phase"], parent_Layers=PLACEMENT["next_Layers"])
        with self.db:
            self.db.execute(CHECK_PARENT, parent)
        for field in parent:
            with self.subTest(field=field), self.assertRaisesRegex(sqlite3.IntegrityError, "rps_world_decor_guard"), self.db:
                self.db.execute(CHECK_PARENT, {**parent, field: parent[field] + 1})
        with self.db:
            self.change(REMOVE)
        with self.assertRaisesRegex(sqlite3.IntegrityError, "rps_world_decor_guard"), self.db:
            self.db.execute(CHECK_PARENT, dict(parent, parent_Revision=2))

    def test_optional_dye_schema_keeps_undyed_placements_and_empty_sentinel(self):
        original = self.db.execute(LOAD).fetchone()
        self.db.executescript(DYES)
        self.assertEqual(self.db.execute(LOAD_DYES).fetchall(), [original + (None,) * 3])
        with self.assertRaisesRegex(sqlite3.IntegrityError, "FOREIGN KEY"), self.db:
            self.db.execute(DYE_WRITE, dict(id=ID - 1, colors_0=11, colors_1=22, colors_2=33))
        self.assertEqual(self.change(REMOVE), 1)
        self.assertEqual(self.db.execute(LOAD_DYES).fetchall(), [(ID,) + (None,) * 22])

    def test_dye_update_only_changes_requested_instance_and_preserves_links(self):
        self.chain()
        self.db.executescript(DYES)
        links = self.db.execute(LOAD_LINKS).fetchall()
        before = {row[1]: row for row in self.db.execute(LOAD)}
        for revision, colors in enumerate(((11, 22, 33), (44, 0, 55), (0, 0, 0)), 1):
            with self.db:
                self.dye(colors, decor_id=ID - 1, revision=revision, nonce=1000 + revision)
            self.assertCountEqual(self.db.execute(LOAD_LINKS).fetchall(), links)
            expected = {key: row + (None,) * 3 for key, row in before.items()}
            child = before[ID - 1]
            expected[ID - 1] = child[:15] + (revision + 1, 1000 + revision) + child[17:] + colors
            self.assertCountEqual(self.db.execute(LOAD_DYES).fetchall(), expected.values())

    def test_return_scan_skips_legacy_removals_cleared_colors_and_active_decor(self):
        with self.db:
            self.assertEqual(self.change(REMOVE), 1)
        self.db.executescript(DYES)
        self.assertEqual(self.returned_copies(), [])
        with self.db:
            for decor_id in (ID - 1, ID - 2):
                self.db.execute(INSERT, dict(PLACEMENT, next_Id=decor_id))
                self.dye((21, 22, 23), decor_id=decor_id)
            self.dye((0, 0, 0), decor_id=ID - 1, revision=2, nonce=1001)
            self.assertEqual(self.change(REMOVE, decor_id=ID - 1, revision=3, nonce=1002), 1)
        self.assertEqual(self.returned_copies(), [])
        self.assertEqual(self.db.execute(LOAD_DYES).fetchone()[20:], (21, 22, 23))

    def test_reload_and_restore_exact_dyed_copy_among_identical_models(self):
        self.db.executescript(DYES)
        copies = [(ID, OWNER, 103, 3, 11, 0, 0), (ID - 1, OWNER, 103, 3, 0, 17, 0),
                  (ID - 2, OTHER, 103, 3, 0, 0, 19), (ID - 3, OWNER, 104, 3, 11, 0, 0)]
        with self.db:
            for decor_id, owner, entry, _, *colors in copies:
                if decor_id != ID:
                    self.db.execute(INSERT, dict(PLACEMENT, next_Id=decor_id, next_Owner=owner, next_Entry=entry))
                self.dye(colors, owner=owner, decor_id=decor_id)
                self.assertEqual(self.change(REMOVE, owner=owner, decor_id=decor_id, revision=2, nonce=1001), 1)
        # A fresh connection sees only the committed tables, no prior session state.
        reader = self.open_store()
        self.db.backup(reader)
        self.db = reader
        self.assertCountEqual(self.returned_copies(), copies)
        self.assertEqual(self.restore(revision=3, decor_id=ID - 2), 0)
        self.assertEqual(self.restore(revision=3, decor_id=ID - 3), 0)
        self.assertEqual(self.restore(revision=2, decor_id=ID - 1), 0)
        self.assertCountEqual(self.returned_copies(), copies)
        self.assertEqual(self.restore(revision=3, decor_id=ID - 1, nonce=1002), 1)
        self.db.rollback()
        self.assertCountEqual(self.returned_copies(), copies)
        with self.db:
            self.assertEqual(self.restore(revision=3, decor_id=ID - 1, nonce=1003), 1)
            self.assertEqual(self.restore(revision=3, decor_id=ID - 1, nonce=1004), 0)
        self.assertCountEqual(self.returned_copies(), [copies[0], copies[2], copies[3]])
        self.assertEqual([(r[1], r[2], r[3], r[6], r[15], *r[20:]) for r in self.db.execute(LOAD_DYES)],
                         [(ID - 1, OWNER, 1, 103, 4, 0, 17, 0)])

    def test_moving_and_transferring_a_dyed_copy_changes_only_its_return_owner(self):
        self.db.executescript(DYES)
        with self.db:
            self.dye((5, 6, 7))
            self.assertEqual(self.change(MOVE, revision=2, nonce=1001), 1)
            self.assertEqual(self.change(TRANSFER, revision=3, nonce=1002), 1)
            self.assertEqual(self.change(REMOVE, owner=OTHER, revision=4, nonce=1003), 1)
        self.assertEqual(self.returned_copies(), [(ID, OTHER, 103, 5, 5, 6, 7)])
        self.assertEqual(self.restore(revision=5, owner=OWNER, nonce=1004), 0)
        self.assertEqual(self.restore(revision=5, owner=OTHER, nonce=1005), 1)
        self.assertEqual(self.returned_copies(), [])
        self.assertEqual(self.receipt(), (1005, 6, OTHER, 0))
        self.assertEqual(self.db.execute(LOAD_DYES).fetchone()[17:], (OWNER, 20, None, 5, 6, 7))

    def test_dye_guard_and_rollback_preserve_colors_across_removal_and_restore(self):
        self.db.executescript(DYES)
        colors = (4, 8, 15)
        with self.db:
            self.dye(colors)
        for owner, revision in ((OTHER, 2), (OWNER, 1)):
            with self.subTest(owner=owner, revision=revision), self.assertRaisesRegex(
                    sqlite3.IntegrityError, "rps_world_decor_guard"), self.db:
                self.dye((1, 2, 3), owner, revision, 1001)
        self.dye((1, 2, 3), revision=2, nonce=1001)
        self.db.rollback()
        self.assertEqual(self.receipt(), (1000, 2, OWNER, 0))
        self.assertEqual(self.db.execute(LOAD_DYES).fetchone()[20:], colors)
        with self.db:
            self.assertEqual(self.change(REMOVE, revision=2, nonce=1002), 1)
        with self.assertRaisesRegex(sqlite3.IntegrityError, "rps_world_decor_guard"), self.db:
            self.dye((1, 2, 3), revision=3, nonce=1003)
        self.assertEqual(self.restore(revision=3, nonce=1004), 1)
        self.assertEqual(self.receipt(), (1004, 4, OWNER, 0))
        self.assertEqual(self.db.execute(LOAD_DYES).fetchone()[20:], colors)

    def test_link_schema_empty_sentinel_one_parent_and_exact_replacement(self):
        self.assertEqual(self.db.execute(LOAD_LINKS).fetchall(), [(None,) * 9])
        self.chain()
        for child, parent in ((ID - 1, ID - 2), (ID, ID), (ID, ID - 3), (ID - 3, ID)):
            with self.subTest(child=child, parent=parent), self.assertRaises(sqlite3.IntegrityError), self.db:
                self.link(child, parent)
        offset = 4.0 + 2**-33
        with self.db:
            self.unlink(ID - 2, ID - 1)
            self.link(ID - 2, ID, offset)
        with self.assertRaisesRegex(sqlite3.IntegrityError, "rps_world_decor_guard"), self.db:
            self.unlink(ID - 2, ID - 1)
        self.assertCountEqual(self.db.execute(LOAD_LINKS).fetchall(),
                              [(ID - 1, ID, 2.0, 0, 0, 0, 0, 0, 1), (ID - 2, ID, offset, 0, 0, 0, 0, 0, 1)])

    def test_move_chain_updates_all_poses_and_keeps_relative_links(self):
        self.chain()
        links = self.db.execute(LOAD_LINKS).fetchall()
        with self.db:
            for i in range(3):
                self.change(MOVE, decor_id=ID - i, x=10 + 2 * i, scale=1.5)
                self.guard()
        self.assertCountEqual(self.db.execute(LOAD_LINKS).fetchall(), links)
        rows = {row[1]: row for row in self.db.execute(LOAD)}
        for i in range(3):
            self.assertEqual(rows[ID - i][7:10], (10 + 2 * i, 56.5, 12))
            self.assertEqual(self.receipt(ID - i), (1000, 2, OWNER, 0))
        self.assertEqual(self.db.execute("SELECT COUNT(*) FROM rps_world_decor_guard").fetchone(), (0,))
        self.assertEqual(self.branch_receipt(ID - 1, ID - 2), (1000, 2, OWNER, 0, 2))
        self.change(MOVE, decor_id=ID - 2, revision=2, nonce=1234)
        self.assertEqual(self.branch_receipt(ID - 1, ID - 2), (1000, 2, OWNER, 0, 1))

    def test_resize_updates_contact_distance_only_and_late_conflict_rolls_it_back(self):
        self.chain()

        def resize(last_revision):
            with self.db:
                self.change(MOVE, x=-23, scale=2.25)
                self.guard()
                self.change(MOVE, decor_id=ID - 1, x=-20, scale=1.5)
                self.guard()
                self.unlink(ID - 1, ID)
                self.link(ID - 1, ID, 3.0)
                self.change(MOVE, decor_id=ID - 2, x=-18, scale=1.5, revision=last_revision)
                self.guard()

        before = self.db.execute(LOAD).fetchall()
        links = self.db.execute(LOAD_LINKS).fetchall()
        with self.assertRaisesRegex(sqlite3.IntegrityError, "rps_world_decor_guard"):
            resize(99)
        self.assertCountEqual(self.db.execute(LOAD).fetchall(), before)
        self.assertCountEqual(self.db.execute(LOAD_LINKS).fetchall(), links)
        resize(1)
        self.assertEqual(self.branch_receipt(ID - 1, ID - 2), (1000, 2, OWNER, 0, 2))
        self.assertCountEqual([(r[1], r[7], r[14]) for r in self.db.execute(LOAD)],
                              [(ID, -23, 2.25), (ID - 1, -20, 1.5), (ID - 2, -18, 1.5)])
        self.assertCountEqual([(r[0], r[1], r[2]) for r in self.db.execute(LOAD_LINKS)],
                              [(ID - 1, ID, 3.0), (ID - 2, ID - 1, 2.0)])

    def test_remove_parent_detaches_only_direct_child_and_returns_one_copy(self):
        self.chain()
        with self.db:
            self.change(REMOVE)
            self.guard()
            self.change(MOVE, decor_id=ID - 1, x=-21, scale=1.5)
            self.guard()
            self.unlink(ID - 1, ID)
        self.assertEqual(self.branch_receipt(ID - 1), (1000, 2, OWNER, 1, 1))
        self.assertCountEqual([(r[1], r[7], r[14], r[15]) for r in self.db.execute(LOAD)],
                              [(ID - 1, -21, 1.5, 2), (ID - 2, -19, 1.5, 1)])
        self.assertEqual(self.db.execute(LOAD_LINKS).fetchall(), [(ID - 2, ID - 1, 2, 0, 0, 0, 0, 0, 1)])
        self.assertEqual(self.restore(), 1)
        self.assertEqual(self.restore(), 0)
        self.assertEqual(self.receipt(), (1001, 3, OWNER, 0))

    def test_detach_middle_preserves_child_subtree_pose_and_metadata_on_replay(self):
        self.detach_scene()
        before = {row[1]: row for row in self.db.execute(LOAD_DYES)}
        target, child, leaf = ID - 1, ID - 2, ID - 3
        self.detach(target, ID, [(child, target)])
        self.assertEqual(self.receipt(target), (1000, 2, OWNER, 1))
        self.assertEqual(self.db.execute(LOAD_LINKS).fetchall(), [(leaf, child, 2, 0, 0, 0, 0, 0, 1)])
        del before[target]
        before[child] = before[child][:15] + (2, 1000) + before[child][17:]
        self.assertCountEqual(self.db.execute(LOAD_DYES), before.values())
        for table, key in (("rps_collection_group_meta", "decorId"), ("rps_world_decor_dye", "id")):
            self.assertCountEqual([row[0] for row in self.db.execute(f"SELECT {key} FROM {table}")], before)
        self.assert_detach_rejected(target, ID, [(child, target)])

    def test_detach_late_revision_conflict_restores_previous_links(self):
        self.detach_scene()
        with self.db:
            self.change(MOVE, decor_id=ID - 3, nonce=1111)
        self.assert_detach_rejected(ID, None, [(ID - 1, ID), (ID - 2, ID - 1), (ID - 3, ID - 2)])

    def test_detach_rejects_unexpected_parent_and_new_children(self):
        self.detach_scene()
        extra = ID - 4
        with self.db:
            self.db.execute(INSERT, dict(PLACEMENT, next_Id=extra))
        snapshot = self.db
        tree = [(ID - 1, ID), (ID - 2, ID - 1), (ID - 3, ID - 2)]
        for child, support, target, parent, followers in (
            (ID, extra, ID, None, tree),                         # new parent above the root
            (extra, ID - 3, ID, None, tree),                     # new branch below a former leaf
            (extra, ID - 1, ID - 1, ID, [(ID - 2, ID - 1)]),    # new child of the removed middle
            (extra, ID - 3, ID - 3, ID - 2, []),                 # stale leaf-only plan
        ):
            with self.subTest(child=child, support=support, target=target):
                self.db = self.open_store()
                snapshot.backup(self.db)
                with self.db:
                    self.link(child, support)
                self.assert_detach_rejected(target, parent, followers)

    def test_dissolve_root_verifies_live_descendants_at_exact_revisions(self):
        self.detach_scene()
        self.detach(ID, None, [(ID - 1, ID), (ID - 2, ID - 1), (ID - 3, ID - 2)])
        self.assertEqual(self.db.execute(LOAD_LINKS).fetchall(), [(None,) * 9])
        versions = ",".join(f"({ID - i},2)" for i in range(1, 4))
        query = VERIFY_DETACH.replace(":versions", versions)
        args = dict(id=ID, write_Next_Owner=OWNER, removed=0, write_Nonce=1000)
        self.assertEqual(self.db.execute(query, args).fetchone(), (1000, 2, OWNER, 1, 3))
        # Even a matching nonce cannot confirm the wrong revision.
        self.change(MOVE, revision=2, decor_id=ID - 3, nonce=1000)
        self.assertEqual(self.db.execute(query, args).fetchone()[-1], 2)

    def test_stale_middle_revision_rolls_back_first_write_and_link(self):
        self.chain()
        with self.db:
            # Move the branch off its support after another edit changed its first child.
            self.db.execute(INSERT, dict(PLACEMENT, next_Id=ID - 3, next_X=-25))
            self.link(ID, ID - 3)
            self.change(MOVE, decor_id=ID - 1, x=-21, scale=1.5, nonce=1010)
        before = self.db.execute(LOAD).fetchall()
        links = self.db.execute(LOAD_LINKS).fetchall()
        with self.assertRaisesRegex(sqlite3.IntegrityError, "rps_world_decor_guard"), self.db:
            self.assertEqual(self.change(MOVE), 1)
            self.guard()
            self.unlink(ID, ID - 3)
            self.assertEqual(self.change(MOVE, decor_id=ID - 1), 0)
            self.guard()
            self.change(MOVE, decor_id=ID - 2)
        self.assertCountEqual(self.db.execute(LOAD).fetchall(), before)
        self.assertCountEqual(self.db.execute(LOAD_LINKS).fetchall(), links)
        self.assertEqual(self.receipt(ID - 1), (1010, 2, OWNER, 0))

    def test_failed_attachment_preserves_removed_copy_for_retry(self):
        with self.db:
            self.change(REMOVE)
            self.guard()
        with self.assertRaisesRegex(sqlite3.IntegrityError, "FOREIGN KEY"), self.db:
            self.assertEqual(self.restore(), 1)
            self.guard()
            self.link(ID, ID - 1)
        self.assertEqual(self.receipt(), (1000, 2, OWNER, 1))
        self.assertEqual(self.db.execute(LOAD_LINKS).fetchall(), [(None,) * 9])
        self.assertEqual(self.restore(nonce=1002), 1)
        self.assertEqual(self.restore(nonce=1003), 0)
        self.assertEqual(self.receipt(), (1002, 3, OWNER, 0))

    def test_owner_and_revision_required_for_every_change(self):
        before = self.db.execute(LOAD).fetchall()
        for action in (MOVE, REMOVE, TRANSFER):
            with self.subTest(sql=action):
                self.assertEqual(self.change(action, owner=OTHER, target=OWNER), 0)
                self.assertEqual(self.change(action, revision=0), 0)
        self.assertEqual(self.db.execute(LOAD).fetchall(), before)
        self.assertEqual(self.change(MOVE), 1)
        self.assertEqual(self.change(MOVE, nonce=1001), 0)
        self.assertEqual(self.receipt(), (1000, 2, OWNER, 0))
        row = self.db.execute(LOAD).fetchone()
        self.assertEqual(row[:10], (ID, ID, OWNER, 0, 2**40 + 3, 0x80000001, 103, 58.25, 56.5, 12))
        self.assertEqual(row[14:], (0.25, 2, 1000, OWNER, 10, None))

    def test_transfer_preserves_author_and_revokes_old_owner(self):
        self.assertEqual(self.change(TRANSFER), 1)
        self.assertEqual(self.receipt(), (1000, 2, OTHER, 0))
        for action in (MOVE, REMOVE, TRANSFER):
            self.assertEqual(self.change(action, revision=2), 0)
        self.assertEqual(self.change(MOVE, owner=OTHER, revision=2, nonce=1001), 1)
        self.assertEqual(self.db.execute(LOAD).fetchone()[14:], (0.25, 3, 1001, OWNER, 20, None))
        self.assertEqual(self.change(REMOVE, owner=OTHER, revision=3, nonce=1002), 1)
        self.assertEqual(self.receipt(), (1002, 4, OTHER, 1))

    def test_transfer_requires_live_recipient_and_allows_deleted_source(self):
        for target in (DELETED, 123456):
            self.assertEqual(self.change(TRANSFER, target=target), 0)
        self.assertEqual(self.receipt(), (999, 1, OWNER, 0))
        self.db.execute("UPDATE characters SET deleteDate=1 WHERE guid=?", (OWNER,))
        self.assertEqual(self.change(TRANSFER), 1)
        self.assertEqual(self.db.execute(LOAD).fetchone()[17], OWNER)

    def test_transfer_rejects_recipient_account_change_during_lookup(self):
        self.db.execute("UPDATE characters SET account=30 WHERE guid=?", (OTHER,))
        self.assertEqual(self.change(TRANSFER), 0)
        self.assertEqual(self.receipt(), (999, 1, OWNER, 0))

    def test_reload_preserves_deleted_and_orphan_placements_for_transfer(self):
        self.db.execute("UPDATE characters SET deleteDate=1, deleteInfos_Account=account, account=0 WHERE guid=?", (OWNER,))
        self.assertEqual(self.db.execute(LOAD).fetchone()[17:], (OWNER, 0, 10))
        self.db.execute("DELETE FROM characters WHERE guid=?", (OWNER,))
        self.assertEqual(self.db.execute(LOAD).fetchone()[17:], (OWNER, None, None))
        self.assertEqual(self.change(TRANSFER), 1)
        self.assertEqual(self.db.execute(LOAD).fetchone()[17:], (OWNER, 20, None))

    def test_load_preserves_float32_pose_when_text_protocol_rounds_float_columns(self):
        # Emulate MariaDB's short FLOAT output only for directly selected FLOAT
        # columns. Expressions are evaluated at full precision before transport.
        pose = (-8441.3544921875, 358.271240234375, 135.6635284423828,
                0.183012702, -0.183012702, 0.683012702, 0.683012702, 1.2156486511230469)
        original = struct.pack("8f", *pose)
        self.db.execute("UPDATE rps_world_decor SET posX=?,posY=?,posZ=?,rotX=?,rotY=?,rotZ=?,rotW=?,scale=?",
                        struct.unpack("8f", original))
        self.db.commit()
        reader = sqlite3.connect(":memory:", detect_types=sqlite3.PARSE_DECLTYPES)
        self.addCleanup(reader.close)
        self.db.backup(reader)
        with patch.dict(sqlite3.converters, {"FLOAT": lambda b: float(format(float(b), ".6g"))}):
            rounded = reader.execute("SELECT posX FROM rps_world_decor").fetchone()[0]
            self.assertGreater(abs(rounded - pose[0]), 0.002)
            self.assertEqual(struct.pack("8f", *reader.execute(LOAD).fetchone()[7:15]), original)

    def test_removed_id_stays_reserved_across_reload(self):
        self.assertEqual(self.change(REMOVE), 1)
        for action in (MOVE, REMOVE, TRANSFER):
            self.assertEqual(self.change(action, revision=2), 0)
        self.assertEqual(self.receipt(), (1000, 2, OWNER, 1))
        self.assertEqual(self.db.execute(LOAD).fetchall(), [(ID,) + (None,) * 19])
        with self.assertRaises(sqlite3.IntegrityError):
            self.db.execute(INSERT, dict(PLACEMENT, next_Owner=OTHER))

    def test_repeated_remove_and_restore_preserves_identity_and_uses_new_transform(self):
        self.assertEqual(self.change(REMOVE), 1)
        self.assertEqual(self.restore(), 1)
        self.assertEqual(self.receipt(), (1001, 3, OWNER, 0))
        self.assertEqual(self.db.execute(LOAD).fetchall(), [
            (ID, ID, OWNER, 1, 2**40 + 7, 0x80000002, 103, 1.5, -17.5, 118.25,
             0.2, -0.4, 0.4, 0.8, 0.5, 3, 1001, OWNER, 10, None)])
        self.assertEqual(self.change(REMOVE, revision=3, nonce=1002), 1)
        self.assertEqual(self.restore(revision=2), 0)
        self.assertEqual(self.receipt(), (1002, 4, OWNER, 1))
        self.assertEqual(self.restore(revision=4, nonce=1003), 1)
        self.assertEqual(self.receipt(), (1003, 5, OWNER, 0))

    def test_restore_requires_removed_state_owner_entry_and_exact_revision(self):
        self.assertEqual(self.restore(revision=1), 0)
        self.assertEqual(self.change(REMOVE), 1)
        for invalid in (dict(owner=OTHER), dict(entry=104), dict(revision=1), dict(revision=3)):
            with self.subTest(**invalid):
                self.assertEqual(self.restore(**invalid), 0)
                self.assertEqual(self.receipt(), (1000, 2, OWNER, 1))
        self.assertEqual(self.restore(), 1)
        self.assertEqual(self.restore(nonce=1002), 0)
        self.assertEqual(self.restore(revision=3, nonce=1002), 0)
        self.assertEqual(self.receipt(), (1001, 3, OWNER, 0))

    def test_restore_only_reactivates_requested_copy_of_same_template(self):
        sibling = ID - 1
        self.db.execute(INSERT, dict(PLACEMENT, next_Id=sibling))
        self.assertEqual(self.change(REMOVE, decor_id=sibling, nonce=998), 1)
        self.assertEqual(self.change(REMOVE), 1)
        self.assertEqual(self.restore(), 1)
        self.assertEqual(self.receipt(sibling), (998, 2, OWNER, 1))
        self.assertEqual([row[1] for row in self.db.execute(LOAD)], [ID])

    def test_restore_after_transfer_requires_current_owner_and_keeps_creator(self):
        self.assertEqual(self.change(TRANSFER), 1)
        self.assertEqual(self.change(REMOVE, owner=OTHER, revision=2, nonce=1001), 1)
        self.assertEqual(self.restore(revision=3, owner=OWNER, nonce=1002), 0)
        self.assertEqual(self.restore(revision=3, owner=OTHER, nonce=1002), 1)
        self.assertEqual(self.receipt(), (1002, 4, OTHER, 0))
        self.assertEqual(self.db.execute(LOAD).fetchone()[17:], (OWNER, 20, None))

    def test_restore_rollback_keeps_tombstone_available_for_retry(self):
        self.assertEqual(self.change(REMOVE), 1)
        self.db.commit()
        self.assertEqual(self.restore(), 1)
        self.db.rollback()
        self.assertEqual(self.receipt(), (1000, 2, OWNER, 1))
        self.assertEqual(self.restore(nonce=1002), 1)
        self.assertEqual(self.receipt(), (1002, 3, OWNER, 0))

    def test_rollback_does_not_confirm_a_write(self):
        self.assertEqual(self.change(TRANSFER), 1)
        self.db.rollback()
        self.assertEqual(self.receipt(), (999, 1, OWNER, 0))
        self.assertEqual(self.db.execute(VERIFY, {"id": 7}).fetchone(), (None,) * 4)

    def test_id_range_and_invalid_context(self):
        for values in ({"next_Id": ID + 1}, {"next_Id": 0}, {"next_Id": 1, "next_Layers": 0},
                       {"next_Id": 1, "next_Owner": 0}, {"next_Id": 1, "next_Entry": 0}):
            with self.subTest(values=values), self.assertRaises(sqlite3.IntegrityError):
                self.db.execute(INSERT, dict(PLACEMENT, **values))


if __name__ == "__main__":
    unittest.main()
