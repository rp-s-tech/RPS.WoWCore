"""Run real native stock writers and prepared catalog queries on isolated InnoDB."""

from pathlib import Path
import subprocess
import tempfile
import unittest

if __package__:
    from . import test_native_decor_stock as stock
    from . import test_collection_write_mysql as fixtures
else:
    import test_native_decor_stock as stock
    import test_collection_write_mysql as fixtures


class NativeStockSQL(fixtures.IsolatedMySQL):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        driver = stock.compile_driver(Path(temp.name))
        output = subprocess.check_output([driver, "emit"], text=True, timeout=30)
        (cls.schema, cls.character, cls.property, cls.counts, cls.save, cls.save_character,
         cls.consume, cls.clear, tail) = output.split("\n--next\n")
        if tail:
            raise AssertionError(tail)

    def setUp(self):
        super().setUp()
        sql = fixtures.housing_sql.read("characters", "native_decor_stock")
        self.sql(sql)
        self.sql(sql)
        self.assertEqual(self.sql(self.schema), "2\t18\t2")
        housing = (fixtures.DDL / "Housing/2026_09_27_01_characters_housing.sql").read_text(encoding="utf-8-sig")
        start = housing.index("CREATE TABLE `character_housing_catalog`")
        self.sql(housing[start:housing.index(";", start) + 1])
        self.sql("""
            INSERT INTO character_housing_catalog VALUES(136,26708,4,0,''),(136,26711,1,0,'');
            SET FOREIGN_KEY_CHECKS=0;
            INSERT INTO rps_property_catalog(propertyId,houseDecorId,quantity,sourceType,sourceValue)
                VALUES(136,26708,4,0,''),(136,26711,1,0,'');
            SET FOREIGN_KEY_CHECKS=1;
        """)

    def prepared(self, query, target=136):
        if "?" not in query:
            return self.sql(query)
        arguments = ",".join(["@scope"] * query.count("?"))
        escaped = query.replace("'", "''")
        return self.sql(f"SET @scope={target}; PREPARE p FROM '{escaped}'; "
                        f"EXECUTE p USING {arguments}; DEALLOCATE PREPARE p;")

    def snapshot(self):
        rows = self.prepared(self.property).splitlines()
        self.assertEqual(len(rows), int(self.prepared(self.counts).split("\t")[-1]))
        return sorted(rows)

    def test_driver_column_aliases_and_types(self):
        # QueryResult and PreparedResultSet assert on duplicate aliases. A
        # derived table also rejects duplicate names, unlike a bare SELECT.
        for query in (self.schema, self.counts, self.character, self.property):
            with self.subTest(query=query[:60]):
                self.prepared("SELECT * FROM (" + query + ") projection LIMIT 0")
        for query in (self.character, self.property):
            fields = self.sql("CREATE TEMPORARY TABLE projection AS " + query.replace("?", "136")
                              + "; DESCRIBE projection;").splitlines()
            self.assertEqual([row.split("\t")[0] for row in fields],
                             ["houseDecorId", "quantity", "sourceType", "sourceValue",
                              "slotIndex", "dyeSlot0", "dyeSlot1", "dyeSlot2"])
            quantity = "decimal(54,0)" if query == self.character else "int unsigned"
            self.assertEqual([row.split("\t")[1] for row in fields if not row.startswith("sourceValue")],
                             ["int unsigned", quantity, "tinyint unsigned", "bigint unsigned",
                              "int unsigned", "int unsigned", "int unsigned"])

    def test_variant_does_not_increase_quantity_or_leak_to_other_scope(self):
        self.sql("START TRANSACTION;\n" + self.save + "COMMIT;")
        rows = self.snapshot()
        self.assertEqual(len(rows), 6)  # two totals, three variants, one sentinel
        self.assertIn("26708\t4\t0\t\tNULL\tNULL\tNULL\tNULL", rows)
        self.assertIn("26708\tNULL\t6\tA'copie\t7\t11\t0\t23", rows)
        self.assertIn("26708\tNULL\t5\t12345\t99999\t11\t13\t23", rows)
        self.assertEqual(len(self.prepared(self.character).splitlines()), 3)
        self.sql("START TRANSACTION;\n" + self.save_character + "COMMIT;")
        self.assertEqual(sorted(self.prepared(self.character).splitlines()), rows)
        self.sql("START TRANSACTION;\n" + self.clear + "COMMIT;")
        self.assertEqual(len(self.snapshot()), 3)
        self.assertEqual(sorted(self.prepared(self.character).splitlines()), rows)

    def test_disconnect_before_commit_and_repeated_save(self):
        self.sql("START TRANSACTION;\n" + self.save + "COMMIT;")
        baseline = self.snapshot()
        spend = ("UPDATE rps_property_catalog SET quantity=3 WHERE propertyId=136 AND houseDecorId=26708;\n"
                 + self.consume)
        self.sql("START TRANSACTION;\n" + spend)  # disconnect rolls both changes back
        self.assertEqual(self.snapshot(), baseline)
        self.sql("START TRANSACTION;\n" + spend + "COMMIT;")
        after = self.snapshot()
        self.assertEqual(len(after), 5)
        self.assertIn("26708\t3\t0\t\tNULL\tNULL\tNULL\tNULL", after)
        self.assertIn("26711\tNULL\t0\t\t1\t45\t0\t0", after)
        self.sql("START TRANSACTION;\n" + self.consume + "COMMIT;")
        self.assertEqual(self.snapshot(), after)

    def test_empty_sentinel_and_incomplete_schema(self):
        self.assertEqual(self.prepared(self.character, 137), "NULL\tNULL\tNULL\tNULL\t0\tNULL\tNULL\tNULL")
        self.assertEqual(self.prepared(self.property, 137), self.prepared(self.character, 137))
        self.assertEqual(self.prepared(self.counts, 137), "0\t0\t0\t1")
        self.sql("DROP TABLE rps_native_decor_archive_stock;")
        self.assertEqual(self.sql(self.schema), "1\t9\t1")
        self.sql("DROP TABLE rps_native_decor_stock;")
        self.assertEqual(self.sql(self.schema), "0\t0\t0")


if __name__ == "__main__":
    unittest.main()
