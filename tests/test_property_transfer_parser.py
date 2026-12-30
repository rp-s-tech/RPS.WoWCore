"""Parse property SQL with the MySQL Shell grammar. Never connect or execute SQL."""

import json
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import housing_sql
else:
    import housing_sql


ROOT = Path(__file__).resolve().parents[1]
GAME = ROOT / "src/server/game/RolePlay"
LITERALS = r'(?:"[^"\n]*"\s*)+'
CALLS = re.compile(
    rf'(?:tx->P?Append|CharacterDatabase\.(?:P|Async)?Query|Trinity::StringFormat)\(\s*({LITERALS})',
)


def joined(source):
    return "".join(re.findall(r'"([^"\n]*)"', source))


def arguments(source, start, label):
    """Split C++ call arguments without splitting nested calls or ternary strings."""
    depth = 0
    args = []
    value_start = None
    for token in re.finditer(r'"(?:\\.|[^"\\])*"|[(),]', source[start:]):
        if token[0] == "(":
            depth += 1
        elif token[0] == ")" and depth:
            depth -= 1
        elif not depth and token[0] in (",", ")"):
            if value_start is not None:
                args.append(source[value_start:start + token.start()].strip())
            if token[0] == ")":
                return args
            value_start = start + token.end()
    raise ValueError(f"{label} unterminated C++ call")


def migrations():
    for db in ("auth", "characters", "world"):
        yield db + "/" + housing_sql.FILE, housing_sql.read(db)
    # The outer IF sees a string literal, so parse each PREPARE branch too.
    sql = housing_sql.read("characters", "property_addresses")
    branches = re.findall(r"'((?:ALTER TABLE|DO )[^']*)'", sql)
    if len(branches) != 2 * sql.count("PREPARE rps_address_change FROM"):
        raise ValueError("property_addresses missing a dynamic DDL branch")
    for i, branch in enumerate(branches):
        yield f"property_addresses branch {i}", branch


def wallet_variants(parts, sale_checks):
    """Expand actual scalar subqueries, including the reserved-scene path."""
    normal = dict(allowed=1, archive=0, placed=0, stored=0, starter=1)
    yield normal
    for predicate in sale_checks:
        yield dict(normal, allowed=predicate, placed=parts["placed"], stored=parts["stored"])
    yield dict(normal, starter=parts["starter"])
    for archive in (parts["unavailable"], parts["archive"], parts["archive_with_offers"]):
        yield dict(normal, archive=archive)
    yield dict(normal, archive=parts["reserved"], starter=parts["resume"])


def interior_variants(source, sql, args, filters):
    """Pending offers remain visible for recall only in the personal archive."""
    pending = re.search(rf'filter \+= ({LITERALS});', source)
    wrapper = re.search(rf'sql = ({LITERALS})\+ sql \+ ({LITERALS});', source)
    for filter_sql in filters:
        for furnishing in (False, True):
            condition = filter_sql + (joined(pending[1]) if furnishing and filter_sql else "")
            query = sql.format(*(condition if a == "filter" else 42 for a in args))
            yield joined(wrapper[1]) + query + joined(wrapper[2]) if furnishing else query


def statements():
    """Render the SQL literals in the core with representative arguments."""
    yield from migrations()

    database = ROOT / "src/server/database/Database/Implementation/CharacterDatabase.cpp"
    prepared = rf'PrepareStatement\((CHAR_\w+_PROPERTY\w*),\s*({LITERALS}),\s*CONNECTION_\w+\)'
    for name, literals in re.findall(prepared, database.read_text(encoding="utf-8")):
        yield name, joined(literals).replace("?", "42")

    archive_checks = []
    wallet = {}
    projections = {"table": ("scene", "rooms", "decor", "catalog", "fixtures", "wmo"),
                   "CanArchiveSql(target.Id)": archive_checks}
    modules = ("Transfer", "Store", "Trade", "Grant", "Expiry", "Interiors", "Furnishing", "Handover", "Entry", "")
    for module in modules:
        source = (GAME / f"RoleplayProperty{module}.cpp").read_text(encoding="utf-8")
        if module == "Trade":
            names = source.split("Operation(RouteFlag action)", 1)[1].split("}", 1)[0]
            projections["Operation(quote.Action)"] = re.findall(r'case \w+:\s*return "(\w+)";', names)
        if module == "Transfer":
            function = source.split("std::string AvailableArchiveSql(", 1)[1]
            wallet["unavailable"] = re.search(r'return "([^"]+)";', function)[1]
        for call in CALLS.finditer(source):
            sql = joined(call.group(1))
            label = f"{module or 'Admission'}:{source.count(chr(10), 0, call.start()) + 1}"
            args = arguments(source, call.end(), label)
            if sql.count("{}") != len(args):
                raise ValueError(f"{label} argument count differs from placeholders")
            states = {"uint32(Market::Parked)": 4, "uint32(Market::Owned)": 3}
            sample = sql.format(*(states.get(arg, 42) for arg in args))

            if sql.startswith(" AND t.templateId="):
                projections["filter"] = ("", sample)
                continue
            if module == "Interiors" and "filter" in args:
                for query in interior_variants(source, sql, args, projections["filter"]):
                    yield label, query
                continue
            if module == "Furnishing" and sql.startswith("UPDATE rps_property_furnishing"):
                # Declining keeps the previous owner's archive intact.
                yield label, sql.format(*(0 if a == "targetPropertyId" else 42 for a in args))
            if sql.startswith(("NOT EXISTS", "EXISTS")):
                archive_checks.append(sample)
                continue
            if sql.startswith(" AND NOT EXISTS"):
                if module == "Transfer" and "rps_native_decor_stock" in sql:
                    # The stock and portable-interior schemas can be deployed
                    # independently. Cover both starter-only sale predicates.
                    archive_checks.extend([base + sample for base in archive_checks
                                           if base.startswith("NOT EXISTS (SELECT houseDecorId")])
                    continue
                base = (next(check for check in archive_checks if check.startswith("EXISTS (SELECT 1 FROM rps_property_scene"))
                        if module == "Trade" else archive_checks[-1])
                archive_checks.append(base + sample)
                continue
            if sql.startswith("templateId="):
                contract = re.search(r'fields \+= "([^"]+)"', source)[1]
                projections["fields"] = (sample, sample + contract + "1")
                continue
            if sql.startswith("SELECT t.propertyId FROM rps_property_transfer"):
                wallet["archive"] = sample
                suffix = re.search(rf'available \+= ({LITERALS});', source)
                wallet["archive_with_offers"] = sample + joined(suffix[1])
                yield label, wallet["archive_with_offers"]
            if sql.startswith("SELECT held.propertyId FROM rps_property_transfer"):
                wallet["reserved"] = sample
            if module == "Trade" and sql.startswith("SELECT interiorId FROM rps_property_interior"):
                wallet["resume"] = sql.format(wallet["reserved"])
                continue
            if sql.startswith("SELECT r.quoteId"):
                filters = source[call.end():].split("Reads.AddCallback", 1)[0]
                receipt, unit, order = map(joined, re.findall(LITERALS, filters))
                for by_receipt in ("", receipt + "42"):
                    for by_unit in ("", unit + "42"):
                        yield label, sample + by_receipt + by_unit + order
                continue
            if sql.startswith("SELECT balance,revision,"):
                for values in wallet_variants(wallet, archive_checks):
                    yield label, sql.format(*(values.get(a, 42) for a in args))
                continue
            if "quote.Action == Park ? 1 : 0" in args:
                # Parking accepts a purchase or resume receipt. Resuming requires a park receipt.
                for parking in (0, 1):
                    values = {'quote.Action == Resume ? "park" : "resume"': "resume" if parking else "park",
                              "quote.Action == Park ? 1 : 0": parking}
                    yield label, sql.format(*(values.get(a, 42) for a in args))
                continue

            if module == "Trade":
                assignment = re.search(r'\b(placed|stored|starter)\s*=\s*$', source[:call.start()])
                if assignment:
                    wallet[assignment[1]] = sample
            # The two table-name placeholders must name the same archive/live pair.
            key = next((name for name in projections if name in args), None)
            if key:
                for value in projections[key]:
                    yield label, sql.format(*(value if arg == key else 42 for arg in args))
            elif sql.startswith("SELECT u.unitId,") and args and "AddressSchema" in args[0]:
                for column in re.findall(r'"([^"]+)"', args[0]):
                    yield label, sql.format(column)
            else:
                yield label, sample


class PropertyGrammar(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.samples = list(statements())

    def test_coverage(self):
        samples = self.samples
        for prefix in ("Transfer:", "Trade:", "Store:", "Admission:", "Interiors:", "Grant:", "Furnishing:", "auth/",
                       "CHAR_SEL_PROPERTY_REGISTRY", "CHAR_INS_PROPERTY_DECOR",
                       "characters/", "world/", "Entry:"):
            self.assertTrue(any(label.startswith(prefix) for label, _ in samples), prefix)
        ddl = dict(samples)["characters/" + housing_sql.FILE]
        for table in ("interior", "starter", "grant", "furnishing", "entry"):
            self.assertIn(f"CREATE TABLE IF NOT EXISTS `rps_property_{table}`", ddl)
        for marker in ("SET @rps_return_guid", "INSERT INTO rps_property_admission",
                       "EXISTS (SELECT 1 FROM rps_property_admission", "INSERT INTO rps_property_interior",
                       "INSERT INTO rps_property_starter", "INSERT INTO rps_property_grant ", "'expired'",
                       "'park'", "'resume'", "CAST((SELECT held.propertyId", "u.generation=held.generation+1",
                       "UPDATE rps_property_grant_week", "ALTER TABLE ", "c.revision AS changeRevision,u.contract AS contractType",
                       "INSERT INTO rps_property_furnishing(", "targetPropertyId=NULLIF(0,0)",
                       "UPDATE rps_property_furnishing SET activeUnitId=NULL WHERE activeUnitId=",
                       "SET @rps_recall_rows = ROW_COUNT()", "WHERE @rps_recall_rows<>1",
                       "targetPropertyId=NULLIF(42,0)", "JOIN rps_property_trade_receipt bought",
                       "WHERE NOT EXISTS (SELECT 1 FROM rps_property_furnishing f JOIN rps_property_transfer",
                       "u.status=4 AND u.generation=t.generation+1", "u.generation=held.generation+2",
                       "CAST((SELECT t.propertyId", "CAST((NOT EXISTS (SELECT houseDecorId"):
            self.assertTrue(any(marker in sql for _, sql in samples), marker)
        interiors = [sql for label, sql in samples if label.startswith("Interiors:") and "a.interiorId" in sql]
        self.assertEqual(len(interiors), 4)
        for sql in interiors:
            self.assertIn("reserved.status=4 AND reserved.generation=t.generation+1", sql)
            self.assertEqual("AND t.templateId=" in sql, "AND reserved.unitId IS NULL" in sql)
            self.assertEqual("f.activeUnitId IS NOT NULL" in sql,
                             "AND t.templateId=" in sql and "SELECT snapshots.*,f.targetPropertyId,f.activeUnitId" in sql)
        self.assertEqual({("AND t.templateId=" in sql, "SELECT snapshots.*,f.targetPropertyId,f.activeUnitId" in sql)
                          for sql in interiors},
                         {(False, False), (True, False), (False, True), (True, True)})
        self.assertTrue(any("CAST((SELECT t.propertyId" in sql and "f.activeUnitId IS NOT NULL" in sql
                            for _, sql in samples))
        branches = [sql for label, sql in samples if " branch " in label]
        self.assertGreaterEqual(sum(sql.startswith("ALTER TABLE") for sql in branches), 3)
        reserve = [sql for label, sql in samples if label.startswith("Trade:") and "CAST((SELECT held.propertyId" in sql]
        self.assertEqual(len(reserve), 1)
        self.assertEqual(reserve[0].count("SELECT held.propertyId FROM rps_property_transfer"), 2)
        self.assertIn("SELECT interiorId FROM rps_property_interior WHERE propertyId=(SELECT held.propertyId", reserve[0])
        history = [sql for label, sql in samples if label.startswith("Trade:") and "operation='buy'" in sql
                   and "COALESCE(w.revision,0)" in sql]
        self.assertEqual(len(history), 2)
        for operation, allow_buy in (("park", 0), ("resume", 1)):
            self.assertTrue(any(f"operation='{operation}' AND amount=0) OR ({allow_buy}=1 AND operation='buy'" in sql
                                for sql in history))
        sales = [sql for label, sql in samples if label.startswith("Trade:")
                 and ("CAST((NOT EXISTS" in sql or "CAST((EXISTS" in sql)]
        self.assertEqual(len(sales), 6)
        guarded = [sql for sql in sales if "rps_native_decor_stock" in sql]
        self.assertEqual(len(guarded), 2)
        self.assertEqual({"rps_property_interior" in sql for sql in guarded}, {False, True})
        self.assertTrue(all("scopeType=1 AND scopeId=42" in sql and
                            "sourceType<>3 OR OCTET_LENGTH(sourceValue)<>0" in sql for sql in guarded))
        self.assertTrue(any("rps_property_scene" in sql and "sourceType NOT IN (0,3)" in sql and
                            "rps_property_fixtures" in sql for sql in sales))
        self.assertTrue(any("CAST((EXISTS (SELECT 1 FROM rps_property_scene " in sql for sql in sales))
        self.assertTrue(any("GROUP BY houseDecorId" in sql and "AND NOT EXISTS" in sql and
                            "rps_property_interior" in sql for sql in sales))

    @unittest.skipUnless(shutil.which("mysqlsh"), "MySQL Shell is optional")
    def test_mysql_syntax(self):
        samples = self.samples
        # Only the local parser APIs are used. A missing table, a failed
        # constraint or an affected-row check needs a separate execution test.
        parser = """
let count = 0;
for (const [label, script] of samples) {
    const before = count;
    for (const sql of mysql.splitScript(script)) {
        if (sql.trim().startsWith("--"))
            continue;
        try {
            mysql.parseStatementAst(sql);
        } catch (e) {
            throw new Error(label + ": " + e.message.slice(0, 300));
        }
        ++count;
    }
    if (count === before)
        throw new Error(label + ": empty SQL sample");
}
print("Parsed " + count + " MySQL statements\\n");
"""
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "parse.js"
            path.write_text("const samples = " + json.dumps(samples) + ";\n" + parser, encoding="utf-8")
            run = subprocess.run(["mysqlsh", "--no-wizard", "--js", "-f", str(path)],
                                 capture_output=True, text=True, timeout=30)
        self.assertEqual(run.returncode, 0, run.stderr + run.stdout)
        self.assertRegex(run.stdout, r"Parsed [1-9]\d* MySQL statements")
        print(run.stdout.strip())


if __name__ == "__main__":
    unittest.main()
