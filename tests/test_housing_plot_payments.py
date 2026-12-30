"""Run native plot payment handlers against a local player and packet recorder."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


GAME = Path(__file__).resolve().parents[1] / "src/server/game"


def source(path, signature, end="\n}"):
    text = (GAME / path).read_text(encoding="utf-8")
    start = text.index(signature)
    return text[start:text.index(end, start) + len(end)]


def probe():
    return "\n".join((
        r"""
        #include <cassert>
        #include <cstdint>
        #include <vector>
        #include <functional>
        #include <memory>
        #include <chrono>
        #include <cmath>
        #include <optional>
        #include <unordered_map>
        #include <algorithm>
        #include <string>
        #define ASSERT assert
        #define TC_LOG_DEBUG(...) ((void)0)
        using uint32 = uint32_t;
        using uint8 = uint8_t;
        using uint64 = uint64_t;
        using int64 = int64_t;
        """,
        source("Housing/HousingDefines.h", "enum HousingResult :", "\n};"),
        source("Entities/Player/Player.h", "inline constexpr uint64 MAX_MONEY_AMOUNT", ";"),
        r"""
        struct ObjectGuid {
            int id = 0;
            int GetCounter() const { return id; }
            void Clear() { id = 0; }
            bool IsEmpty() const { return !id; }
            bool operator==(ObjectGuid const&) const = default;
        };
        template<> struct std::hash<ObjectGuid> {
            size_t operator()(ObjectGuid guid) const { return std::hash<int>{}(guid.id); }
        };
        namespace WorldPackets::Housing {
            struct HousingSvcsRelinquishHouse { ObjectGuid HouseGuid; };
            struct HousingSvcsRelinquishHouseResponse {
                uint8 Result = 0;
                ObjectGuid HouseGuid, NeighborhoodGuid;
                auto Write() { return this; }
            };
            struct HousingSvcRequestPlayerReloadData { auto Write() { return this; } };
        }
        namespace WorldPackets::Bank { struct AccountBankWithdrawMoney { int Banker; uint64 Money; }; }
        struct Position {
            float x=0,y=0,z=0,o=0;
            float GetPositionX() const { return x; }
            float GetPositionY() const { return y; }
            float GetPositionZ() const { return z; }
            float GetOrientation() const { return o; }
        };
        struct WorldSession;
        struct Player;
        constexpr int CHAR_UPD_CHAR_MONEY = 1, CHAR_UPD_NEIGHBORHOOD_MEMBER_PLOT = 2, INVALID_PLOT_INDEX = 255;
        constexpr int CHAR_INS_NEIGHBORHOOD_MEMBER = 3, CHAR_DEL_NEIGHBORHOOD_INVITE = 4, CHAR_DEL_NEIGHBORHOOD_MEMBER = 5;
        constexpr int NEIGHBORHOOD_ROLE_RESIDENT = 0, MAX_NEIGHBORHOOD_PLOTS = 55;
        struct CharacterDatabasePreparedStatement {
            int type = 0;
            uint64 value[10]{};
            float coord[8]{};
            void setFloat(int i, float v) { coord[i] = v; }
            void setUInt32(int i, uint32 v) { value[i] = v; }
            void setUInt64(int i, uint64 v) { value[i] = v; }
            void setUInt8(int i, uint8 v) { value[i] = v; }
        };
        struct Transaction {
            uint64 gold = 0;
            std::vector<CharacterDatabasePreparedStatement> writes;
            bool requireSession = false;
            bool locked = false;
            void PAppend(char const* sql, uint32 target, uint64 owner) {
                assert(std::string(sql).starts_with("UPDATE character_housing SET plotIndex=") && target == 2 && owner == 3);
            }
            void PAppend(char const* sql, int payer, uint64, uint64 before) {
                assert(std::string(sql).starts_with("DO (SELECT guard.n") && payer == 3 && before <= MAX_MONEY_AMOUNT);
            }
            void RequireSession() { requireSession = true; }
            void PAppend(char const* sql, int payer) {
                assert(std::string(sql).starts_with("DO (SELECT guid FROM characters WHERE guid=") && payer == 3);
                locked = true;
            }
            bool cleared = false, removed = false;
            void Append(CharacterDatabasePreparedStatement* stmt) {
                writes.push_back(*stmt);
                if (stmt->type == CHAR_UPD_CHAR_MONEY) {
                    assert(stmt->value[1] == 3);
                    gold = stmt->value[0];
                } else if (stmt->type == CHAR_UPD_NEIGHBORHOOD_MEMBER_PLOT && stmt->value[0] == 255) {
                    assert(stmt->value[0] == 255 && stmt->value[1] == 12 && stmt->value[2] == 4);
                    cleared = true;
                } else if (stmt->type == CHAR_DEL_NEIGHBORHOOD_MEMBER) {
                    assert(stmt->value[0] == 12 && stmt->value[1] == 4);
                    cleared = true;
                }
            }
        };
        using CharacterDatabaseTransaction = std::shared_ptr<Transaction>;
        using QueryResult = struct FakeResult*;
        struct Field { uint64 id = 255; uint64 GetUInt64() const { return id; } };
        struct FakeResult {
            Field values[2];
            Field* Fetch() { return values; }
            void set(uint64 a, uint64 b) { values[0].id = a; values[1].id = b; }
        } row;
        struct TransactionCallback {
            std::function<void(bool)> done;
            void AfterComplete(std::function<void(bool)> fn) { done = std::move(fn); }
        };
        struct QueryCallback {
            std::function<void(QueryResult)> done;
            QueryCallback WithCallback(std::function<void(QueryResult)> fn) { return {std::move(fn)}; }
        };
        namespace Trinity {
            std::string StringFormat(char const*, int n, int owner, int n2, int member) {
                assert(n == n2 && n == 12 && owner == member);
                return std::to_string(owner);
            }
        }
        bool ack = true, readOK = true, barrier = false, fenced = true;
        int reads = 0, submissions = 0;
        template<class Callback>
        struct AsyncCallbackProcessor {
            Callback job;
            Callback& AddCallback(Callback value) { job = std::move(value); return job; }
            void ProcessReadyCallbacks() {
                if (auto fn = std::move(job.done)) {
                    if constexpr (std::is_same_v<Callback, TransactionCallback>) fn(barrier ? fenced : ack);
                    else fn(readOK ? &row : nullptr);
                }
            }
        };
        using QueryCallbackProcessor = AsyncCallbackProcessor<QueryCallback>;
        struct Database {
            CharacterDatabasePreparedStatement stmt;
            CharacterDatabaseTransaction tx;
            CharacterDatabaseTransaction BeginTransaction() { return tx = std::make_shared<Transaction>(); }
            auto GetPreparedStatement(int type) { stmt.type = type; return &stmt; }
            TransactionCallback AsyncCommitTransaction(CharacterDatabaseTransaction const& submitted) {
                assert(tx == submitted && tx->requireSession);
                barrier = tx->locked && tx->writes.empty();
                if (!barrier) {
                    assert(++submissions == 1);
                    assert((tx->removed && tx->cleared) || tx->gold == 0);
                }
                return {};
            }
            QueryCallback AsyncQuery(std::string const& key) {
                assert((key == "4" || key == "3") && barrier && fenced);
                ++reads;
                return {};
            }
        } CharacterDatabase;
        constexpr int CHAR_UPD_CHARACTER_HOUSING_POSITION = 7, CHAR_UPD_CHARACTER_HOUSING_DECOR_POSITION = 8;
        struct Housing {
            struct PlotMove {
                uint8 Target = 0;
                std::optional<Position> HousePosition;
                Position FromFrame, ToFrame;
            };
            struct PlacedDecor {
                ObjectGuid RoomGuid;
                float PosX=0, PosY=0, PosZ=0, RotationX=0, RotationY=0, RotationZ=0, RotationW=1, Scale=1;
                uint32 dye = 81;
            };
            ObjectGuid _ownerGuid{3}, _neighborhoodGuid{12};
            int _plotIndex = 1;
            bool _hasCustomPosition = false;
            float _housePosX=0, _housePosY=0, _housePosZ=0, _houseFacing=0;
            std::unordered_map<int, PlacedDecor> _placedDecor;
            uint64 GetStorageKey() const { return 3; }
            uint64 GetDecorDbId(int key) const { return key; }
            auto PrepareHousingStatement(int type) { return CharacterDatabase.GetPreparedStatement(type); }
            void RelocateToPlot(PlotMove const&, CharacterDatabaseTransaction const& tx = {});
            static bool PaymentPending(ObjectGuid);
            bool NativeMutationBlocked() const { return false; }
            static void UpdatePayments();
            static void CommitPayment(CharacterDatabaseTransaction const&, ObjectGuid, ObjectGuid,
                                      ObjectGuid, uint8, uint8, std::function<void(Player*, bool)>);
            static void DeleteFromDB(int owner, CharacterDatabaseTransaction const& tx) {
                assert(owner == 4);
                tx->removed = true;
            }
            ObjectGuid GetHouseGuid() const { return {7}; }
            ObjectGuid GetNeighborhoodGuid() const { return {12}; }
            ObjectGuid GetOwnerGuid() const { return {4}; }
            uint8 GetPlotIndex() const { return 1; }
        };
        constexpr int CONFIG_HOUSING_ENABLE_DELETE_HOUSE = 1, EQUIP_ERR_TOO_MUCH_GOLD = 2;
        struct World { bool getBoolConfig(int) const { return true; } } world, *sWorld = &world;
        struct ScriptMgr {
            int adjustment = 0;
            void OnPlayerMoneyChanged(void*, int64& sum) { sum += adjustment; }
            void OnPlayerMoneyLimit(void*, int64) {}
        } scripts, *sScriptMgr = &scripts;
        struct Player {
            Housing house;
            WorldSession* session = nullptr;
            WorldSession* GetSession() { return session; }
            ObjectGuid GetGUID() const { return {3}; }
            ObjectGuid _pendingPlotOwner;
            uint64 _reservedPlotMoney = 0;
            uint64 _lastQueuedMoney = 0, _pendingWalletAfterCommit = 0;
            bool _pendingPlotRefund = false;
            uint8 _pendingPaidPlot = 0;
            bool BeginPlotPayment(ObjectGuid, uint64, bool, uint8);
            void FinishPlotPayment(bool);
            bool IsPlotPaymentPending() const { return !_pendingPlotOwner.IsEmpty(); }
            bool IsPayingForPlot(ObjectGuid owner) const { return _pendingPlotOwner == owner; }
            void AppendPlotPayment(CharacterDatabaseTransaction const&);
            bool owns = true;
            int exits = 0, destroys = 0, reloads = 0, errors = 0;
            uint64 money = 0;
            uint64 bank = 10;
            uint64 GetAccountBankCoinage() const { return bank; }
            void ModifyAccountBankCoinage(int64 delta) { bank += delta; }
            uint64 GetMoney() const { return money; }
            void SetMoney(uint64 value) { money = value; }
            bool CanReceiveMoney(uint64) const;
            bool ModifyMoney(int64, bool sendError = true);
            void SendEquipError(int, void*, void*) { ++errors; }
        };
        """,
        source("Entities/Player/Player.cpp", "bool Player::CanReceiveMoney("),
        source("Entities/Player/Player.cpp", "bool Player::ModifyMoney("),
        source("Entities/Player/Player.cpp", "bool Player::BeginPlotPayment("),
        source("Entities/Player/Player.cpp", "void Player::FinishPlotPayment("),
        source("Entities/Player/Player.cpp", "void Player::AppendPlotPayment("),
        r"""
        struct NeighborhoodPlotData { int PlotIndex; uint64 Cost; };
        struct Neighborhood {
            struct PlotInfo { ObjectGuid OwnerGuid{4}, HouseGuid{7}; } plot;
            struct Member { ObjectGuid PlayerGuid; uint8 PlotIndex = 255; int Role = 0; uint32 JoinTime = 0; };
            struct PendingInvite { ObjectGuid InviteeGuid; };
            struct Slot {
                ObjectGuid OwnerGuid;
                uint8 PlotIndex = 255;
                bool IsOccupied() const { return PlotIndex != 255; }
                Slot& operator=(PlotInfo const&) { PlotIndex = 255; OwnerGuid = {}; return *this; }
            } _plots[MAX_NEIGHBORHOOD_PLOTS];
            ObjectGuid _guid{12}, hold;
            std::vector<Member> _members;
            std::vector<PendingInvite> _pendingInvites;
            Member const* GetMember(ObjectGuid guid) const {
                for (auto& m : _members) if (m.PlayerGuid == guid) return &m;
                return nullptr;
            }
            ObjectGuid GetPlotReserverOther(uint8, ObjectGuid viewer) const { return viewer == hold ? ObjectGuid{} : hold; }
            void ClearReservation(ObjectGuid) { hold.Clear(); }
            bool HasPendingInvite(ObjectGuid) const { return !_pendingInvites.empty(); }
            HousingResult PurchasePlot(ObjectGuid, uint8, CharacterDatabaseTransaction const&, uint32);
            void FinishPlotPurchase(ObjectGuid, uint8, uint32, bool);
            HousingResult MoveHouse(ObjectGuid, uint8, uint8, CharacterDatabaseTransaction const&);
            void FinishHouseMove(ObjectGuid, uint8, uint8, bool);
            int GetNeighborhoodMapID() const { return 2; }
            void UpdatePlotHousePosition(ObjectGuid owner, std::optional<Position> const& p) {
                assert(owner.id == 3 && p && p->x == 100);
            }
            bool founder = false;
            int releases = 0, evictions = 0;
            bool IsOwner(ObjectGuid) const { return founder; }
            void ReleasePlot(ObjectGuid, bool recorded) { assert(founder && recorded); ++releases; }
            void EvictPlayer(ObjectGuid, bool recorded) { assert(!founder && recorded); ++evictions; }
            PlotInfo const* GetPlotInfo(uint8 index) const { return index == 1 ? &plot : nullptr; }
        };
        struct NeighborhoodMgr {
            Neighborhood neighborhood;
            Neighborhood* GetNeighborhood(ObjectGuid guid) { return guid.id == 12 ? &neighborhood : nullptr; }
        } sNeighborhoodMgr;
        struct HousingMgr {
            NeighborhoodPlotData plot{1, 10000000};
            bool IsOwnerChanging(ObjectGuid) const { return false; }
            void UpdateOwnerChanges() {}
            std::vector<NeighborhoodPlotData const*> GetPlotsForMap(int map) const {
                assert(map == 2);
                return {&plot};
            }
        } sHousingMgr;
        struct WorldSession {
            Player player;
            Player* _player = &player;
            bool CanUseBank(int) const { return true; }
            void HandleAccountBankWithdrawMoney(WorldPackets::Bank::AccountBankWithdrawMoney const&);
            std::vector<uint8> results;
            Player* GetPlayer() { return &player; }
            Housing* GetNeighborhoodHouse(Player* p) { return p->owns ? &p->house : nullptr; }
            void ForceExitHousingEditorModes(ObjectGuid) { ++player.exits; }
            static ObjectGuid DestroyPlayerHousing(Player* p, ObjectGuid guid) {
                assert(guid.id == 7);
                assert(p->owns);
                ++p->destroys;
                p->owns = false;
                return p->house.GetHouseGuid();
            }
            void SendPacket(WorldPackets::Housing::HousingSvcsRelinquishHouseResponse* pkt) {
                results.push_back(pkt->Result);
            }
            void SendPacket(WorldPackets::Housing::HousingSvcRequestPlayerReloadData*) { ++player.reloads; }
            void ClearHousingHouseContext(ObjectGuid) {}
            void HandleHousingSvcsRelinquishHouse(WorldPackets::Housing::HousingSvcsRelinquishHouse const&);
        };
        """,
        r"""
        namespace ObjectAccessor {
            Player* online;
            Player* FindConnectedPlayer(ObjectGuid id) { assert(id.id == 3); return online; }
        }
        """,
        source("Housing/Housing.cpp", "namespace\n{\n    struct PlotPayment"),
        source("Housing/Housing.cpp", "bool Housing::PaymentPending("),
        source("Housing/Housing.h", "inline Position HousingWorldToRoomLocal("),
        source("Housing/Housing.cpp", "void Housing::RelocateToPlot("),
        source("Housing/Housing.cpp", "void Housing::CommitPayment("),
        source("Housing/Housing.cpp", "void Housing::UpdatePayments("),
        source("Handlers/HousingHandler.cpp", "void WorldSession::HandleHousingSvcsRelinquishHouse("),
        source("Handlers/BankHandler.cpp", "void WorldSession::HandleAccountBankWithdrawMoney("),
        source("Housing/Neighborhood.cpp", "HousingResult Neighborhood::PurchasePlot("),
        source("Housing/Neighborhood.cpp", "void Neighborhood::FinishPlotPurchase("),
        source("Housing/Neighborhood.cpp", "HousingResult Neighborhood::MoveHouse("),
        source("Housing/Neighborhood.cpp", "void Neighborhood::FinishHouseMove("),
        source("Housing/HousingDefines.h", "static constexpr uint64 HOUSE_MOVE_COST_COPPER", ";"),
        r"""
        int main(int argc, char** argv) {
            assert(argc == 2);
            WorldSession session;
            Player& p = session.player;
            p.session = &session;
            ObjectAccessor::online = &p;
            auto& plot = sHousingMgr.plot;
            WorldPackets::Housing::HousingSvcsRelinquishHouse req{{7}};
            p.money = MAX_MONEY_AMOUNT - plot.Cost;
            switch (*argv[1]) {
                case 'a': sNeighborhoodMgr.neighborhood.founder = true; break;
                case 'l': break;
                case 'k': ack = false; row.set(1, 1); break;
                case 'r': ack = false; fenced = false; break;
                case 's': ack = false; row.set(1, 255); break;
                case 't': case 'u': {
                    auto& district = sNeighborhoodMgr.neighborhood;
                    ObjectGuid buyer{3};
                    district._members.push_back({buyer,1});
                    district._plots[1].OwnerGuid = buyer;
                    district._plots[1].PlotIndex = 1;
                    auto tx = CharacterDatabase.BeginTransaction();
                    assert(HOUSE_MOVE_COST_COPPER == 5000000);
                    p.money = HOUSE_MOVE_COST_COPPER - 1;
                    assert(!p.BeginPlotPayment(buyer, HOUSE_MOVE_COST_COPPER, false, 2));
                    ++p.money;
                    assert(district.MoveHouse(buyer, 1, 1, tx) == HOUSING_RESULT_PLOT_NOT_VACANT);
                    assert(district.MoveHouse(buyer, 1, 2, tx) == HOUSING_RESULT_SUCCESS);
                    assert(district.MoveHouse(buyer, 1, 2, tx) == HOUSING_RESULT_PLOT_NOT_VACANT);
                    assert(district.GetMember(buyer)->PlotIndex == 1 && district._plots[1].IsOccupied());
                    assert(p.BeginPlotPayment(buyer, HOUSE_MOVE_COST_COPPER, false, 2));
                    p.AppendPlotPayment(tx);
                    assert(p.money == 0 && !tx->gold && tx->writes.size() == 2);
                    bool const ok = *argv[1] == 't';
                    bool done = false;
                    ack = false;
                    row.set(ok ? 2 : 1, ok ? 2 : 1);
                    Housing::CommitPayment(tx, buyer, buyer, {12}, 1, 2, [&](Player* player, bool complete) {
                        assert(!done && player == &p && complete == ok);
                        district.FinishHouseMove(buyer, 1, 2, complete);
                        done = true;
                    });
                    Housing::UpdatePayments();
                    assert(!done && !reads && barrier);
                    Housing::UpdatePayments();
                    assert(!done && reads == 1);
                    Housing::UpdatePayments();
                    assert(done && p.money == (ok ? 0 : HOUSE_MOVE_COST_COPPER));
                    assert(district.GetMember(buyer)->PlotIndex == (ok ? 2 : 1));
                    assert(district._plots[1].IsOccupied() == !ok && district._plots[2].IsOccupied() == ok);
                    return 0;
                }
                case 'n': ack = false; break;
                case 'o': ack = false; readOK = false; break;
                case 'v': {
                    auto tx = CharacterDatabase.BeginTransaction();
                    Housing& h = p.house;
                    Housing::PlotMove move{2, Position{100,200,30,1}, Position{10,20,3,0}, Position{100,200,30,1.57079633f}};
                    h._placedDecor[17] = {{},12,21,6};
                    h._placedDecor[18] = {{9},7,9,10};
                    h.RelocateToPlot(move, tx);
                    assert(h._plotIndex == 1 && h._placedDecor[17].PosX == 12 && tx->writes.size() == 2);
                    assert(tx->writes[0].type == CHAR_UPD_CHARACTER_HOUSING_POSITION && tx->writes[0].coord[0] == 100);
                    auto const& stored = tx->writes[1];
                    assert(stored.type == CHAR_UPD_CHARACTER_HOUSING_DECOR_POSITION && stored.value[8] == 3 && stored.value[9] == 17);
                    assert(stored.coord[0] == 99 && stored.coord[1] == 202 && stored.coord[2] == 33);
                    assert(std::abs(stored.coord[5] - .70710678f) < .00001f);
                    h.RelocateToPlot(move);
                    assert(h._plotIndex == 2 && h._housePosX == 100 && h._houseFacing == 1);
                    assert(h._placedDecor[17].PosX == stored.coord[0] && h._placedDecor[17].RotationZ == stored.coord[5]);
                    assert(h._placedDecor[17].dye == 81 && h._placedDecor[18].PosX == 7 && h._placedDecor[18].RoomGuid.id == 9);
                    return 0;
                }
                case 'm':
                    p.money = 10000000;
                    assert(p.BeginPlotPayment({3}, 10000000, false, 1));
                    assert(!p.money && !p.BeginPlotPayment({3}, 1, false, 1));
                    assert(p.ModifyMoney(5));
                    p.FinishPlotPayment(false);
                    assert(p.money == 10000005);
                    assert(p.CanReceiveMoney(MAX_MONEY_AMOUNT - p.money));
                    assert(!p.CanReceiveMoney(MAX_MONEY_AMOUNT - p.money + 1));
                    assert(p.BeginPlotPayment({3}, 10000000, false, 1));
                    p.FinishPlotPayment(true);
                    assert(p.money == 5 && !p.BeginPlotPayment({3}, 6, false, 1));
                    return 0;
                case 'p': {
                    Neighborhood district;
                    ObjectGuid buyer{4}, rival{9};
                    district._pendingInvites.push_back({buyer});
                    district.hold = buyer;
                    auto tx = CharacterDatabase.BeginTransaction();
                    assert(district.PurchasePlot(rival, 1, tx, 99) == HOUSING_RESULT_PLOT_RESERVED);
                    assert(district.PurchasePlot(buyer, 1, tx, 99) == HOUSING_RESULT_SUCCESS);
                    assert(district.PurchasePlot(rival, 1, tx, 99) == HOUSING_RESULT_PLOT_NOT_VACANT);
                    assert(tx->writes.size() == 2 && tx->writes[0].type == CHAR_INS_NEIGHBORHOOD_MEMBER);
                    assert(tx->writes[0].value[1] == 4 && tx->writes[0].value[4] == 1);
                    assert(tx->writes[1].type == CHAR_DEL_NEIGHBORHOOD_INVITE);
                    assert(!district.GetMember(buyer) && district.HasPendingInvite(buyer));
                    district.FinishPlotPurchase(buyer, 1, 99, false);
                    assert(!district.GetMember(buyer) && district.HasPendingInvite(buyer));
                    tx = CharacterDatabase.BeginTransaction();
                    assert(district.PurchasePlot(buyer, 1, tx, 100) == HOUSING_RESULT_SUCCESS);
                    district.FinishPlotPurchase(buyer, 1, 100, true);
                    assert(district.GetMember(buyer)->PlotIndex == 1 && district.hold.IsEmpty());
                    assert(!district.HasPendingInvite(buyer));
                    assert(district.PurchasePlot(buyer, 2, tx, 101) == HOUSING_RESULT_PLOT_NOT_VACANT);
                    return 0;
                }
                case 'q': {
                    assert(p.BeginPlotPayment({4}, plot.Cost, true, 1));
                    session.HandleAccountBankWithdrawMoney({1,1});
                    assert(p.bank == 10 && p.money == MAX_MONEY_AMOUNT - plot.Cost && p.errors == 1);
                    p.FinishPlotPayment(false);
                    session.HandleAccountBankWithdrawMoney({1,1});
                    assert(p.bank == 9 && p.money == MAX_MONEY_AMOUNT - plot.Cost + 1);
                    return 0;
                }
                case 'b': ++p.money; break;
                case 'c': plot.Cost = 0; p.money = MAX_MONEY_AMOUNT; break;
                case 'd': plot.PlotIndex = 0; break;
                case 'e': req.HouseGuid = {}; break;
                case 'f': req.HouseGuid = {9}; break;
                case 'g': scripts.adjustment = -1; break;
                case 'h': scripts.adjustment = 1; break;
                case 'i': plot.Cost = UINT64_MAX; break;
                case 'j': sNeighborhoodMgr.neighborhood.plot.OwnerGuid = {9}; break;
                default: return 1;
            }
            auto const before = p.money;
            session.HandleHousingSvcsRelinquishHouse(req);
            if (Housing::PaymentPending({4})) {
                assert(session.results.empty() && p.money == before && p.owns && !p.exits && !p.destroys);
                assert(!plot.Cost || CharacterDatabase.tx->gold == before + plot.Cost);
                session.HandleHousingSvcsRelinquishHouse(req);
                assert(session.results.size() == 1 && session.results.front() == HOUSING_RESULT_TRANSACTION_FAILURE);
                session.results.clear();
                assert(p.CanReceiveMoney(0) && !p.CanReceiveMoney(1) && !p.CanReceiveMoney(UINT64_MAX));
                assert(!p.ModifyMoney(1));
                if (*argv[1] == 'l')
                    assert(p.ModifyMoney(-8));
                Housing::UpdatePayments();
                if (!ack) {
                    assert(Housing::PaymentPending({4}) && session.results.empty());
                    assert(barrier && !reads);
                    Housing::UpdatePayments();
                    if (!fenced) {
                        assert(!reads && p.owns && p.money == before && Housing::PaymentPending({4}));
                        fenced = true;
                        PlotPayments.at({4}).CheckAt = {};
                        Housing::UpdatePayments();
                        Housing::UpdatePayments();
                    }
                    Housing::UpdatePayments();
                    if (!readOK || *argv[1] == 's') {
                        row.set(255,255);
                        assert(p.owns && p.money == before && Housing::PaymentPending({4}) && session.results.empty());
                        readOK = true;
                        PlotPayments.at({4}).CheckAt = {};
                        Housing::UpdatePayments();
                        Housing::UpdatePayments();
                    }
                }
                assert(!Housing::PaymentPending({4}) && !p.IsPlotPaymentPending());
                if (*argv[1] == 'l') {
                    assert(p.money == MAX_MONEY_AMOUNT - 8 && !p.owns && p.destroys == 1);
                    return 0;
                }
            }
            assert(session.results.size() == 1);
            if (*argv[1] == 'a' || *argv[1] == 'c' || *argv[1] == 'n' || *argv[1] == 'o' || *argv[1] == 'r' || *argv[1] == 's') {
                assert(session.results.front() == HOUSING_RESULT_SUCCESS);
                assert(!p.owns && p.money == MAX_MONEY_AMOUNT);
                auto& district = sNeighborhoodMgr.neighborhood;
                assert(district.releases == int(district.founder) && district.evictions == int(!district.founder));
                session.HandleHousingSvcsRelinquishHouse(req);
                assert(session.results.size() == 2 && session.results.back() == HOUSING_RESULT_HOUSE_NOT_FOUND);
                assert(p.exits == 1 && p.destroys == 1 && p.reloads == 1 && p.money == MAX_MONEY_AMOUNT);
            } else {
                assert(session.results.front() != HOUSING_RESULT_SUCCESS);
                assert(p.owns && p.money == before && !p.exits && !p.destroys && !p.reloads);
                assert(!sNeighborhoodMgr.neighborhood.releases && !sNeighborhoodMgr.neighborhood.evictions);
            }
        }
        """,
    ))


@unittest.skipUnless(shutil.which("g++"), "requires a C++20 compiler")
class PlotPayments(unittest.TestCase):
    def test_refund(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "plot_payments"
            subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-x", "c++",
                            "-", "-o", str(exe)], text=True, input=probe(), check=True, cwd=tmp)
            for key, case in zip("abcdefghijklmnopqrstuv", ("exact cap and repeat", "one copper over", "free plot",
                    "missing price", "empty GUID", "other GUID", "short credit", "rejected credit",
                    "invalid DB2 price", "stale plot", "transaction rollback", "unrelated spending",
                    "successful and failed purchase", "lost acknowledgement", "readback retry",
                    "plot contention and invite rollback", "bank capacity", "rejected barrier",
                    "stale membership", "move confirmed after lost reply", "move rollback",
                    "yard transform and interior isolation")):
                with self.subTest(case=case):
                    subprocess.run([str(exe), key], check=True, cwd=tmp)


if __name__ == "__main__":
    unittest.main()
