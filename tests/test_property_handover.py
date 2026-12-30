"""Exercise the address and two payments of a direct handover in one SQLite transaction."""

import sqlite3
import unittest

if __package__:
    from . import test_property_market as market
else:
    import test_property_market as market


SELLER, BUYER = market.OWNER, market.GUEST
UNIT = 1_000_000_000
SOURCE = (2, market.SPAWN, 123, 0)
NOW = 1_700_000_000
UNTIL = NOW + 14 * 86400


class PropertyHandover(unittest.TestCase):
    def setUp(self):
        db = self.db = sqlite3.connect(":memory:")
        self.addCleanup(db.close)
        db.execute("PRAGMA foreign_keys=ON")
        db.create_function("UNIX_TIMESTAMP", 0, lambda: NOW)
        db.create_function("IF", 3, lambda cond, a, b: a if cond else b)
        db.executescript(market.sqlite_ddl())
        market.upgrade_addresses(db)
        with db:
            db.execute("INSERT INTO rps_property VALUES(1,901,15,1,5001,1),(61,?,17,1,5001,3)", (SELLER,))
            db.execute("INSERT INTO rps_property_unit(unitId,templateId,propertyId,ownerGuid,mapId,generation,"
                       "revision,status,name,price,rent,refund,paidUntil,accessMask) "
                       "VALUES(?,1,61,?,5001,3,7,3,'Дом',15,1,8,?,1)", (UNIT, SELLER, NOW + 86400))
            db.execute("INSERT INTO rps_property_key VALUES(?,3,777,0)", (UNIT,))
            # The physical entrance may be separate from the broker.
            db.execute("INSERT INTO rps_property_route(unitId,kind,spawnId,entry,mapId,flags,sortOrder) "
                       "VALUES(?,?,?,?,?,20,0),(?,1,555,124,0,1,0)", (UNIT, *SOURCE, UNIT))
            db.execute("INSERT INTO rps_property_trade_wallet VALUES(?,9,4),(?,24,5)", (SELLER, BUYER))
            self.receipt(100, SELLER, 17, 6, 3, 61, "buy", 15, 24, 9, NOW + 86400)

    def sql(self, module, marker, *args):
        return self.db.execute(market.statement(module, marker, *args))

    def receipt(self, quote, owner, account, revision, generation, scene, operation, amount, before, after, paid_until):
        self.sql("Trade", "INSERT INTO rps_property_trade_receipt ", quote, owner, account, UNIT, revision,
                 generation, scene, 1, *SOURCE, operation, amount, before, after, paid_until)

    def wallet(self, owner, before, after, revision):
        self.sql("Trade", "UPDATE rps_property_trade_wallet SET balance=", after, owner, before, revision)
        self.sql("Trade", market.GUARD + "ROW_COUNT")

    def handover(self, *, fault=None, buyer_quote=102):
        with self.db:
            fields = market.statement("Store", "templateId={},propertyId={}", 1, 62, BUYER, 5001, 4, 9, 3,
                                      "Дом".encode().hex(), 15, 1, 8, 14, 28, 7, UNTIL, 0)
            self.sql("Store", "UPDATE rps_property_unit SET ", fields + ",contract=0", UNIT, 7, 3)
            self.sql("Store", market.GUARD + "ROW_COUNT")
            self.sql("Store", "DELETE FROM rps_property_key", UNIT)

            # AppendPayment locks the lower GUID first. The seller receives
            # the contract refund, the new tenant pays the published price.
            self.wallet(SELLER, 9, 17, 4)
            self.sql("Trade", market.GUARD + "NOT EXISTS", 61, UNIT, SELLER, 17, 3, 8)
            self.receipt(101, SELLER, 17, 8, 3, 61, "sell", 8, 9, 17, 0)
            self.wallet(BUYER, 24, 9, 5)
            self.receipt(buyer_quote, BUYER, 18, 9, 4, 62, "buy", 15, 24, 9, UNTIL)

            # Only the live registry is needed by Store. Archive, placement
            # and inventory transfer have their own furnishing test suite.
            self.sql("Transfer", "DELETE FROM rps_property WHERE", 61, SELLER, 17, 1)
            market.require_one_transfer(self.db)
            self.sql("Transfer", "INSERT INTO rps_property_transfer(", 18, 1, UNIT, 1, 62, BUYER, 5001, 3)
            market.require_one_transfer(self.db)
            self.sql("Transfer", "INSERT INTO rps_property(", 62)
            market.require_one_transfer(self.db)
            if fault:
                self.db.execute(fault)
            self.sql("Store", market.GUARD + "(SELECT COUNT(*) FROM rps_property_trade_receipt sold",
                     UNIT, 8, 3, SELLER, 61, 9, 4, BUYER, 62, UNTIL, 20, 20, 1)
            self.sql("Store", market.GUARD + "NOT EXISTS", UNIT, 9, 4, 1, 62)
            self.sql("Store", "INSERT INTO rps_property_change ", UNIT, 9, 4, BUYER, b"handover".hex(), 73)

    def snapshot(self):
        tables = ("rps_property", "rps_property_unit", "rps_property_key", "rps_property_route",
                  "rps_property_trade_wallet", "rps_property_trade_receipt", "rps_property_transfer",
                  "rps_property_change")
        return {name: self.db.execute(f"SELECT * FROM {name} ORDER BY rowid").fetchall() for name in tables}

    def assert_rejected(self, reason="rps_property_guard", **kwargs):
        before = self.snapshot()
        with self.assertRaisesRegex(sqlite3.IntegrityError, reason):
            self.handover(**kwargs)
        self.assertEqual(self.snapshot(), before)

    def test_feature_gates_and_transaction_contract(self):
        config = market.read(market.SERVER / "worldserver/worldserver.conf.dist")
        self.assertRegex(config, r"(?m)^Roleplay\.Properties\.Handover\.Enable\s*=\s*0$")
        feature = market.read(market.GAME / "RolePlay/RoleplayPropertyHandover.cpp")
        self.assertIn('GetBoolDefault("Roleplay.Properties.Handover.Enable", false', feature)
        self.assertIn("AllowHandover && TradeEnabled() && InteriorsEnabled()", feature)
        self.assertIn("requested && InteriorsEnabled() && Furnishing::Installed()", feature)
        visibility = feature.split("bool HasOffer(", 1)[1].split("void AddTradeOptions(", 1)[0]
        self.assertIn("sale->Source != source || sale->Peer != player.GetGUID().GetCounter()", visibility)
        self.assertIn("sale->PeerAccount != player.GetSession()->GetBattlenetAccountId()", visibility)
        self.assertIn("return seller && Beside(player, *seller);", visibility)
        card = feature.split("void AddTradeOptions(", 1)[1].split("namespace Handover", 1)[0]
        self.assertIn('fields["offerExpires"] = std::to_string(std::min(sale->Expires, unit.PaidUntil))', card)
        replay = feature.split("bool Offered(", 1)[1].split("std::string Prepare(", 1)[0]
        self.assertIn("!CurrentSeller(*unit, sale", replay)
        self.assertIn('{ "offerExpires", std::to_string(std::min(sale.Expires, unit->PaidUntil)) }', replay)
        self.assertIn('{ "peer", sale.PeerName }', replay)
        trade = market.read(market.GAME / "RolePlay/RoleplayPropertyTrade.cpp")
        self.assertIn("quote.Expires = std::min({quote.Expires, sale->Expires, unit->PaidUntil})", trade)
        self.assertIn("quote.Revision + (quote.OfferId ? 2 : 1)", trade)
        self.assertRegex(trade, r"if \(sale.Id && sale.Owner < quote.Owner\)\s*AppendPayment\(tx, sale, previous\);"
                                r"\s*AppendPayment\(tx, quote, scene\);")
        self.assertRegex(trade, r"if \(sale.Owner > quote.Owner\)\s*AppendPayment\(tx, sale, previous\);")
        store = market.read(market.GAME / "RolePlay/RoleplayPropertyStore.cpp")
        self.assertIn("handover ? 2u : 1u", store)
        self.assertIn("desired.Revision += step", store)
        self.assertIn("revision == current.PreviousRevision", store)
        self.assertIn("old->Status != Owned || desired.Status != Owned || old->Contract || desired.Contract", store)
        self.assertIn("desired.Owner != actor || old->Owner == desired.Owner", store)
        self.assertIn("RequireHandoverReceipts(tx, *old, desired)", store)

    def test_two_receipts_one_change_and_no_replay(self):
        self.assertEqual(self.sql("Store", "SELECT c.nonce", UNIT, 9, UNIT).fetchone(), (None, 7, 3))
        self.handover()
        self.assertEqual(self.sql("Store", "SELECT c.nonce", UNIT, 9, UNIT).fetchone(), (73, 9, 4))
        self.assertEqual(self.db.execute("SELECT revision,actorGuid FROM rps_property_change").fetchall(), [(9, BUYER)])
        self.assertEqual(self.db.execute("SELECT propertyId,ownerGuid,generation,revision,status,paidUntil,accessMask "
                                         "FROM rps_property_unit").fetchone(), (62, BUYER, 4, 9, 3, UNTIL, 0))
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_key").fetchall(), [])
        self.assertCountEqual(self.db.execute("SELECT * FROM rps_property_trade_wallet"),
                              [(SELLER, 17, 5), (BUYER, 9, 6)])
        self.assertEqual(self.db.execute("SELECT operation,revision,generation,ownerGuid,amount,balanceBefore,balanceAfter "
                                         "FROM rps_property_trade_receipt WHERE quoteId>100 ORDER BY revision").fetchall(),
                         [("sell", 8, 3, SELLER, 8, 9, 17), ("buy", 9, 4, BUYER, 15, 24, 9)])
        # A retry looks up a quote using both the character and the account.
        for owner, account, expected in ((SELLER, 17, [100, 101]), (BUYER, 18, [102]),
                                         (SELLER, 18, [None]), (BUYER, 17, [None])):
            rows = self.sql("Trade", "SELECT r.quoteId,r.operation", "NULL", "NULL", owner, account)
            self.assertCountEqual([row[0] for row in rows], expected)
        self.assert_rejected()

    def test_stale_balance_or_wallet_revision_rolls_back_both_payments(self):
        for owner in (SELLER, BUYER):
            for field in ("balance", "revision"):
                with self.subTest(owner=owner, field=field):
                    with self.db:
                        self.db.execute(f"UPDATE rps_property_trade_wallet SET {field}={field}+1 WHERE ownerGuid=?", (owner,))
                    self.assert_rejected()
                    with self.db:
                        self.db.execute(f"UPDATE rps_property_trade_wallet SET {field}={field}-1 WHERE ownerGuid=?", (owner,))

    def test_missing_purchase_proof_or_duplicate_quote_aborts_every_write(self):
        self.assert_rejected("trade_receipt.quoteId", buyer_quote=101)
        with self.db:
            self.db.execute("DELETE FROM rps_property_trade_receipt WHERE quoteId=100")
        self.assert_rejected()

    def test_both_receipts_must_use_the_same_registered_exchange_route(self):
        with self.db:
            self.db.execute("INSERT INTO rps_property_route VALUES(?,2,556,0,123,20,0)", (UNIT,))
        for fault in (
            "UPDATE rps_property_trade_receipt SET spawnId=556 WHERE quoteId=102",
            "UPDATE rps_property_trade_receipt SET kind=1 WHERE quoteId=101",
            "UPDATE rps_property_trade_receipt SET entry=456 WHERE quoteId=102",
            "UPDATE rps_property_trade_receipt SET mapId=1 WHERE quoteId=101",
            "UPDATE rps_property_trade_receipt SET spawnId=999 WHERE quoteId>100",
            "UPDATE rps_property_route SET flags=CASE WHEN spawnId=556 THEN 4 ELSE 16 END WHERE kind=2",
            "DELETE FROM rps_property_route WHERE kind=1",
        ):
            with self.subTest(fault=fault):
                self.assert_rejected(fault=fault)

    def test_missing_or_mismatched_receipt_rolls_back_the_whole_pair(self):
        for quote in (101, 102):
            with self.subTest(missing=quote):
                self.assert_rejected(fault=f"DELETE FROM rps_property_trade_receipt WHERE quoteId={quote}")
            for assignment in ("unitId=2", "revision=11", "generation=8", "propertyId=70",
                               "ownerGuid=777", "operation='renew'"):
                with self.subTest(quote=quote, assignment=assignment):
                    self.assert_rejected(fault=f"UPDATE rps_property_trade_receipt SET {assignment} WHERE quoteId={quote}")
        self.assert_rejected(fault="UPDATE rps_property_trade_receipt SET paidUntil=0 WHERE quoteId=102")


if __name__ == "__main__":
    unittest.main()
