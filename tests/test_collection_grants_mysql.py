"""Opt-in house grant transactions. Run like test_collection_home_mysql.py.

The same probe places the owner's copy, changes the grant, moves the copy as
the guest and returns it. Only the transaction sink and live sessions are absent.
"""

import subprocess
import unittest

if __package__:
    from . import test_collection_home_mysql as home
else:
    import test_collection_home_mysql as home


GUARD = home.GUARD
RECEIPT = "rps_collection_receipt"


def probe_source():
    source = (home.mysql.ROLEPLAY / "RoleplayCollectionGrantWrite.cpp").read_text(encoding="utf-8")
    _, start, sql = source.partition("// BEGIN GRANT SQL")
    sql, end, _ = sql.partition("// END GRANT SQL")
    if not start or not end:
        raise ValueError("Missing GrantWrite SQL block")
    handlers = r"""
        if (op == "grant" || op == "revoke") {
            GrantWrite::RequestData request{before, actor, std::stoull(argv[8]),
                std::stoull(argv[9]), op == "revoke", nonce};
            GrantWrite::Append(&tx, request);
            std::cout << "-- VERIFY\n" << GrantWrite::Verification(request) << ";\n";
            return 0;
        }
    """
    return home.probe_source(extra_definitions="namespace RpsCollection::GrantWrite {\n" + sql + "\n}\n",
                             extra_handlers=handlers)


class GrantTransactions(home.HomeFixture):
    probe_source = staticmethod(probe_source)

    def setUp(self):
        super().setUp()
        self.sql("""
            CREATE TABLE characters (
                guid BIGINT UNSIGNED PRIMARY KEY,
                deleteDate INT UNSIGNED NULL
            ) ENGINE=InnoDB;
            INSERT INTO characters VALUES (202,NULL),(303,NULL),(404,NULL),(405,NULL),(406,1);
        """)
        home.mysql.CollectionWrite.seed(self)
        self.write("place", 11, 90)

    def grant(self, nonce, *, recipient=404, expires=0, revoke=False, revision=12, actor=202,
              item=7, standalone=False, conflict=None):
        args = ("revoke" if revoke else "grant", revision, nonce, actor, item, int(standalone), 0,
                recipient, expires)
        output = subprocess.check_output([self.probe, *map(str, args)], text=True)
        commands, marker, verify = output.partition("-- VERIFY\n")
        self.assertTrue(marker and commands and verify)
        # A grant may change only the named permission and its receipt.
        snapshot = """
            SELECT * FROM rps_property_decor ORDER BY propertyId,id;
            SELECT * FROM rps_collection_item ORDER BY itemId;
            SELECT * FROM rps_collection_placement ORDER BY itemId;
        """
        if conflict:
            snapshot += """
                SELECT * FROM rps_collection_grant ORDER BY itemId,characterGuid;
                SELECT * FROM rps_collection_receipt ORDER BY actorGuid,requestId;
            """
        before = self.sql(snapshot)
        self.sql("START TRANSACTION;\n" + commands + "\nCOMMIT;", conflict)
        self.assertEqual(self.sql(snapshot), before)
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_world_decor_guard"), "0")
        if not conflict:
            self.assertEqual(self.sql(verify), "1\t1")
        return verify

    def rights(self):
        return self.sql("""
            SELECT itemId,characterGuid,scopeType,scopeId,unitId,generation,actions,expiresAt,revision
              FROM rps_collection_grant ORDER BY itemId,characterGuid
        """).splitlines()

    def test_issue_renew_revoke_and_reissue_preserve_monotonic_revision(self):
        first = self.grant(91)
        self.assertEqual(self.rights(), ["7\t404\t1\t81\t11\t2\t1\t0\t1"])
        until = int(self.sql("SELECT UNIX_TIMESTAMP()")) + 3600
        renewed = self.grant(92, expires=until)
        self.assertEqual(self.rights(), [f"7\t404\t1\t81\t11\t2\t1\t{until}\t2"])
        self.assertEqual(self.sql(first), "1\t0")
        revoked = self.grant(93, revoke=True)
        self.assertEqual(self.rights(), ["7\t404\t1\t81\t11\t2\t1\t1\t3"])
        self.assertEqual(self.sql(renewed), "1\t0")
        self.grant(94)
        self.assertEqual(self.rights(), ["7\t404\t1\t81\t11\t2\t1\t0\t4"])
        self.assertEqual(self.sql(revoked), "1\t0")
        self.assertEqual(self.sql(first), "1\t0")
        self.assertEqual(self.sql("SELECT revision FROM rps_collection_item"), "12")

    def test_guest_move_then_revoke_blocks_late_edit_and_old_grant_after_reissue(self):
        self.grant(91)
        # The guest can independently use the owner's request number.
        self.write("room", 12, 91, actor=404, grant_revision=1)
        self.assertEqual(self.sql("SELECT roomGuid FROM rps_property_decor"), "902")
        self.grant(92, revoke=True, revision=13)
        self.write("move", 13, 92, actor=404, grant_revision=1, conflict=GUARD)
        self.write("move", 13, 92, actor=404, grant_revision=2, conflict=GUARD)
        self.grant(93, revision=13)
        self.write("move", 13, 92, actor=404, grant_revision=1, conflict=GUARD)
        self.write("move", 13, 92, actor=404, grant_revision=3)
        self.assertEqual(self.sql("SELECT placerGuid,posX,scale FROM rps_collection_placement"), "202\t9.5\t1.5")
        self.write("return_moved", 14, 94)
        self.assertEqual(self.rights(), [])
        self.assertEqual(self.sql("SELECT bnetAccountId,state,revision FROM rps_collection_item"), "10\t0\t15")

    def test_scope_and_recipient_do_not_leak_between_equal_object_ids(self):
        home.mysql.CollectionWrite.seed(self, 8)
        self.write("place", 11, 91, item=8, standalone=True)
        self.grant(92)
        self.write("move", 12, 93, actor=404, item=8, standalone=True, grant_revision=1, conflict=GUARD)
        self.grant(93, item=8, standalone=True)
        self.grant(94, recipient=405)
        self.grant(95, revoke=True)
        self.assertEqual(self.rights(), [
            "7\t404\t1\t81\t11\t2\t1\t1\t2",
            "7\t405\t1\t81\t11\t2\t1\t0\t1",
            "8\t404\t1\t82\t0\t0\t1\t0\t1",
        ])
        self.write("return", 12, 96)
        self.assertEqual(self.rights(), ["8\t404\t1\t82\t0\t0\t1\t0\t1"])

    def test_missing_deleted_self_and_expired_recipients(self):
        for invalid in (dict(recipient=0), dict(recipient=202), dict(recipient=406),
                        dict(recipient=999), dict(actor=303), dict(expires=2), dict(revoke=True)):
            with self.subTest(**invalid):
                self.grant(91, conflict=GUARD, **invalid)
        self.grant(91)
        self.sql("UPDATE characters SET deleteDate=1 WHERE guid=404")
        self.grant(92, conflict=GUARD)
        self.grant(93, revoke=True)
        self.assertEqual(self.rights(), ["7\t404\t1\t81\t11\t2\t1\t1\t2"])
        self.sql("UPDATE characters SET deleteDate=1 WHERE guid=202")
        self.grant(94, recipient=405, conflict=GUARD)

    def test_receipt_collision_rolls_back_first_grant_renewal_and_revoke(self):
        rejected = self.grant(90, conflict=RECEIPT)
        self.assertEqual(self.sql(rejected), "1\t0")
        first = self.grant(91)
        self.grant(91, conflict=RECEIPT)
        self.grant(91, recipient=405, conflict=RECEIPT)
        self.grant(91, revoke=True, conflict=RECEIPT)
        self.assertEqual(self.sql(first), "1\t1")
        self.assertEqual(self.rights(), ["7\t404\t1\t81\t11\t2\t1\t0\t1"])

    def test_expired_renewal_and_revision_overflow_cannot_replace_the_grant(self):
        nonce = 2**63 + 91
        first = self.grant(nonce)
        # A late deadline check follows the upsert and receipt. Failure must
        # leave the original, non-expiring permission and its receipt intact.
        expired = self.grant(nonce + 1, expires=1, conflict=GUARD)
        self.assertEqual(self.sql(expired), "0\t0")
        self.assertEqual(self.sql(first), "1\t1")
        self.sql("UPDATE rps_collection_grant SET revision=18446744073709551615")
        self.grant(nonce + 2, conflict=GUARD)
        self.grant(nonce + 3, revoke=True, conflict=GUARD)

    def test_stale_item_contract_or_scene_prevents_grant(self):
        rejected = self.grant(91, revision=11, conflict=GUARD)
        self.assertEqual(self.sql(rejected), "0\t0")
        for table, changed, original in (
            ("rps_property_unit", "ownerGuid=303", "ownerGuid=202"),
            ("rps_property_unit", "generation=3", "generation=2"),
            ("rps_property_unit", "contract=0,paidUntil=1", "contract=1,paidUntil=0"),
            ("rps_collection_item", "bnetAccountId=20", "bnetAccountId=10"),
            ("rps_collection_placement", "placerGuid=303", "placerGuid=202"),
            ("rps_property_decor", "sourceValue='other'", "sourceValue='RPS_COLLECTION'"),
            ("rps_property_decor", "roomGuid=999", "roomGuid=901"),
            ("rps_property_decor", "locked=1", "locked=0"),
        ):
            with self.subTest(table=table, changed=changed):
                self.sql(f"UPDATE {table} SET {changed}")
                self.grant(91, conflict=GUARD)
                self.sql(f"UPDATE {table} SET {original}")
        self.grant(91)
        self.write("return", 12, 92)
        self.grant(93, conflict=GUARD)
        self.assertEqual(self.rights(), [])


if __name__ == "__main__":
    unittest.main()
