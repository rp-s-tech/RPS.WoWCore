"""Check the diagnostics, permissions and command help on the isolated MySQL fixture."""

import unittest

if __package__:
    from . import test_collection_write_mysql as mysql
else:
    import test_collection_write_mysql as mysql


CHECK = (mysql.ROOT / "contrib/server_collection/check_world_pilot.sql").read_text(encoding="utf-8")


class WorldPilotCheck(mysql.IsolatedMySQL):
    def setUp(self):
        super().setUp()
        self.sql("""
            INSERT INTO rps_collection_pair VALUES (1,40,70,800,1);
            INSERT INTO rps_world_decor VALUES
                (55,101,202,0,42,3,70,1,2,3,0,0,0,1,1,5,11,0),
                (56,101,202,0,42,3,70,1,2,3,0,0,0,1,1,6,12,0),
                (57,101,202,0,42,3,70,1,2,3,0,0,0,1,1,7,13,1);
            INSERT INTO rps_world_decor_dye VALUES (55,13,0,29);
            INSERT INTO rps_collection_item
                (itemId,bnetAccountId,authorGuid,origin,form,goEntry,decorEntry,pairVersion,dye0,dye2,state,sourceKey)
                VALUES (7,10,101,0,0,40,70,1,13,29,1,'pilot:one');
            INSERT INTO rps_collection_placement
                (itemId,placerGuid,scopeType,scopeId,generation,phaseId,layerMask,objectType,objectId,
                 mapId,posX,posY,posZ,rotX,rotY,rotZ,rotW,scale)
                VALUES (7,202,0,0,0,42,3,0,55,0,1,2,3,0,0,0,1,1);
        """)

    def test_auth_and_help_apply_twice_on_real_table_shapes(self):
        def table(file, name):
            ddl = (mysql.ROOT / "sql/base" / file).read_text(encoding="utf-8")
            start = ddl.index(f"CREATE TABLE `{name}` (")
            return ddl[start:ddl.index(";", start) + 1]

        self.sql("\n".join((table("auth_database.sql", "rbac_permissions"),
                            table("auth_database.sql", "rbac_linked_permissions"),
                            table("dev/world_database.sql", "command"),
                            "INSERT INTO rbac_permissions VALUES "
                            "(195,'Role: Sec Level Player'),(196,'Role: Administrator Commands'),"
                            "(197,'Role: Gamemaster Commands'),(199,'Role: Player Commands');")))
        migrations = "\n".join(mysql.housing_sql.read(db) for db in ("auth", "world"))
        self.sql(migrations)
        self.sql(migrations)
        grants = [(195, 3115), (196, 3105), (196, 3108), (197, 3103), (197, 3104), (197, 3106),
                  (197, 3111), (197, 3112), (197, 3114), (197, 3116), (199, 3107), (199, 3110)]
        query = "SELECT * FROM rbac_linked_permissions ORDER BY id,linkedId;"
        self.assertEqual(self.sql(query), "\n".join(f"{r}\t{p}" for r, p in grants))
        self.assertEqual(self.sql("SELECT COUNT(*) FROM command WHERE help LIKE CONCAT('.',name,'%') AND "
                                  "((name IN ('gdecor editgo','gdecor endgo') AND INSTR(help,'3116')) OR "
                                  "(name IN ('rps home stock','rps home items','rps home place','rps home return') "
                                  "AND INSTR(help,'3067')));"), "6")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM command WHERE name IN ('gdecor duplicate','gdecor convert',"
                                  "'gdecor return') AND help LIKE CONCAT('.',name,' %') "
                                  "AND INSTR(help, '/nnplot off') AND INSTR(help, 'ревизию');"), "3")
        self.sql("DELETE FROM rbac_permissions WHERE id IN (3115,3116); "
                 "INSERT INTO rbac_permissions VALUES (3115,'Other'),(3116,'Occupied');")
        self.sql(migrations)
        self.assertEqual(self.sql("SELECT name FROM rbac_permissions WHERE id=3115;"), "Other")
        self.assertEqual(self.sql("SELECT name FROM rbac_permissions WHERE id=3116;"), "Occupied")
        self.assertEqual(self.sql(query), "\n".join(f"{r}\t{p}" for r, p in grants if p not in (3115, 3116)))

    def report(self):
        return self.sql("START TRANSACTION READ ONLY;\n" + CHECK + "\nROLLBACK;").splitlines()

    def test_projection_is_not_legacy_and_other_versions_do_not_replace_the_pin(self):
        self.assertEqual(self.report(), ["0\t0\t1\t1", "1"])
        self.sql("INSERT INTO rps_collection_pair VALUES (2,40,70,800,1)")
        self.assertCountEqual(self.report()[2:], ["ambiguous_go\t40\t2", "ambiguous_decor\t70\t2"])
        self.sql("UPDATE rps_collection_pair SET enabled=0 WHERE version=1")
        self.assertEqual(self.report()[2:], ["disabled_go_pair\t7\t55\t1\t40\t70"])
        self.sql("UPDATE rps_collection_pair SET decorEntry=71 WHERE version=1")
        self.assertEqual(self.report()[2:], ["invalid_go_projection\t7\t55\t1\t40\t70"])
        self.sql("UPDATE rps_collection_item SET pairVersion=0")
        self.assertEqual(self.report()[2:], ["invalid_go_projection\t7\t55\t0\t40\t70"])

    def test_go_scale_limits_include_both_endpoints_even_when_world_poses_match(self):
        for scale, blocked in ((0.05, True), (0.1, False), (3, False), (4, True)):
            with self.subTest(scale=scale):
                self.sql(f"""
                    UPDATE rps_collection_placement SET scale={scale} WHERE itemId=7;
                    UPDATE rps_world_decor SET scale={scale} WHERE id=55;
                """)
                issues = [line.split("\t")[:3] for line in self.report()[2:]]
                self.assertEqual(issues, [["go_scale_out_of_range", "7", "55"]] if blocked else [])

    def test_unbound_go_cannot_be_a_parent_or_child_but_decor_can(self):
        self.sql("INSERT INTO rps_world_decor_link VALUES (55,56,0,0,0,0,0,0,1)")
        self.assertEqual(self.report()[2:], ["linked_go_projection\t7\t55"])
        self.sql("UPDATE rps_world_decor_link SET childId=56, parentId=55 WHERE childId=55")
        self.assertEqual(self.report()[2:], ["linked_go_projection\t7\t55"])
        self.sql("""
            UPDATE rps_collection_item SET form=1 WHERE itemId=7;
            UPDATE rps_collection_placement SET objectType=1, scale=4 WHERE itemId=7;
            UPDATE rps_world_decor SET scale=4 WHERE id=55;
        """)
        self.assertEqual(self.report(), ["0\t1\t0\t1", "1"])

    def test_linked_go_needs_two_matching_bindings_in_the_same_scope(self):
        self.sql("""
            INSERT INTO rps_collection_item
                (itemId,bnetAccountId,authorGuid,origin,form,goEntry,decorEntry,pairVersion,state,sourceKey)
                VALUES (8,10,101,0,0,40,70,1,1,'pilot:two');
            INSERT INTO rps_collection_placement
                (itemId,placerGuid,scopeType,scopeId,generation,phaseId,layerMask,objectType,objectId,
                 mapId,posX,posY,posZ,rotX,rotY,rotZ,rotW,scale)
                VALUES (8,202,0,0,0,42,3,0,56,0,1,2,3,0,0,0,1,1);
            INSERT INTO rps_world_decor_link VALUES (56,55,0,0,0,0,0,0,1);
        """)
        def blocked():
            return sorted(row for row in self.report()[2:] if row.startswith("linked_go_projection"))

        rejected = ["linked_go_projection\t7\t55", "linked_go_projection\t8\t56"]
        # Simulate the legacy schema without persistent spawn bindings.
        self.sql("DROP TABLE rps_collection_spawn;")
        self.assertEqual(blocked(), rejected)
        self.sql(mysql.housing_sql.read("characters"))
        self.sql("INSERT INTO rps_collection_spawn VALUES (55,50000055,40)")
        self.assertEqual(blocked(), rejected)
        self.sql("INSERT INTO rps_collection_spawn VALUES (56,50000056,40)")
        self.assertEqual(self.report(), ["0\t0\t2\t1", "0"])
        for table, field, key in (("rps_collection_spawn", "goEntry", "decorId=56"),
                                  ("rps_collection_item", "bnetAccountId", "itemId=8"),
                                  ("rps_collection_placement", "placerGuid", "itemId=8"),
                                  ("rps_collection_placement", "layerMask", "itemId=8"),
                                  ("rps_collection_placement", "phaseId", "itemId=8")):
            with self.subTest(field=field):
                self.sql(f"UPDATE {table} SET {field}={field}+1 WHERE {key}")
                self.assertEqual(blocked(), rejected)
                self.sql(f"UPDATE {table} SET {field}={field}-1 WHERE {key}")
        self.assertEqual(self.report()[2:], [])

    def test_both_forms_cannot_claim_one_world_record(self):
        self.sql("""
            INSERT INTO rps_collection_item
                (itemId,bnetAccountId,authorGuid,origin,form,decorEntry,dye0,dye2,state,sourceKey)
                VALUES (8,10,101,0,1,70,13,29,1,'pilot:two');
            INSERT INTO rps_collection_placement
                (itemId,placerGuid,scopeType,scopeId,generation,phaseId,layerMask,objectType,objectId,
                 mapId,posX,posY,posZ,rotX,rotY,rotZ,rotW,scale)
                VALUES (8,202,0,0,0,42,3,1,55,0,1,2,3,0,0,0,1,1);
        """)
        self.assertEqual(self.report(), ["0\t1\t1\t1", "1", "duplicate_world_object\t55\t2"])

    def test_projection_retains_world_entry_owner_phase_dyes_and_pose(self):
        self.sql("""
            UPDATE rps_world_decor SET decorEntry=71, ownerGuid=203, phaseId=43, posZ=4 WHERE id=55;
            UPDATE rps_world_decor_dye SET dye2=0 WHERE id=55;
        """)
        self.assertEqual(self.report()[2:], ["world_record_mismatch\t7\t55\t0\t1\t1\t0\t1\t1\t1"])
        self.sql("UPDATE rps_world_decor SET removed=1 WHERE id=55")
        self.assertEqual(self.report()[2:], ["world_record_mismatch\t7\t55\t1\t1\t1\t0\t1\t1\t1"])

    def test_active_link_position_uses_normalized_rotation_and_world_float_precision(self):
        # A quarter turn about Z. Scale does not affect the offset. The small
        # X displacement rounds away at this distance from the map origin.
        self.sql("""
            UPDATE rps_world_decor SET posX=16384,rotZ=0.7074,rotW=0.7074,scale=2 WHERE id=56;
            UPDATE rps_world_decor SET removed=0,posX=16383.998046875,posY=12,posZ=5,
                rotZ=0.7074,rotW=0.7074 WHERE id=57;
            INSERT INTO rps_world_decor_link VALUES (57,56,10,-0.0009,2,0,0,0,1);
        """)
        self.assertEqual(self.report()[2:], [])
        self.sql("UPDATE rps_world_decor SET posY=12.001 WHERE id=57")
        issue = ["link_position_mismatch", "57", "56"]
        self.assertEqual(self.report()[2].split("\t")[:3], issue)
        self.sql("UPDATE rps_world_decor SET posX=16384.005859375,posY=12 WHERE id=57")
        row = self.report()[2].split("\t")
        self.assertEqual(row[:3], issue)
        self.assertAlmostEqual(float(row[3]), 0.005859375)
        self.sql("UPDATE rps_world_decor SET removed=1 WHERE id=56")
        self.assertEqual(self.report()[2:], [])


if __name__ == "__main__":
    unittest.main()
