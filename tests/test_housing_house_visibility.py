"""Exercise the actual Housing/3 visibility and purchase branches with a packet recorder."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


GAME = Path(__file__).resolve().parents[1] / "src/server/game"
PLAYER = "Entities/Player/Player.cpp"
ENTITY = "Entities/Housing/HousingPlayerHouseEntity.cpp"
COMPILER = shutil.which("cl.exe") or shutil.which("g++") or shutil.which("clang++")


def section(path, signature, end="\n}"):
    source = (GAME / path).read_text(encoding="utf-8")
    start = source.index(signature)
    return source[start:source.index(end, start)] + ("}" if end == "\n}" else "")


def probe():
    return "\n".join((
        r"""
        #include <cassert>
        #include <map>
        #include <set>
        #include <string>
        struct ObjectGuid {
            int id;
            bool IsEmpty() const { return id == 0; }
            auto operator<=>(ObjectGuid const&) const = default;
            static ObjectGuid const Empty;
        };
        ObjectGuid const ObjectGuid::Empty{};
        struct Player;
        struct WorldSession;
        struct WorldPacket {};
        struct UpdateData {
            explicit UpdateData(int = 0) {}
            void BuildPacket(WorldPacket*) {}
        };
        using UpdateDataMapType = std::map<Player*, UpdateData>;
        namespace RpsProperty {
            bool enabled = true;
            bool Enabled() { return enabled; }
        }
        namespace RpsWorldDecor {
            namespace View { bool Ready(Player&) { return false; } }
            bool BuildStorage(Player&, UpdateData&) { return false; }
        }
        struct BaseEntity {
            ObjectGuid guid{};
            mutable std::string sent;
            int cleared = 0;
            ObjectGuid GetGUID() const { return guid; }
            void BuildUpdateChangesMask() {}
            void ClearUpdateMask(bool) { ++cleared; }
            void BuildCreateUpdateBlockForPlayer(UpdateData*, Player*) { sent += 'C'; }
            void BuildValuesUpdateBlockForPlayer(UpdateData*, Player*) const { sent += 'V'; }
            void BuildFieldsUpdate(Player*, UpdateDataMapType&) const;
        };
        struct HousingPlayerHouseEntity : BaseEntity {
            WorldSession* _session;
            void BuildUpdate(UpdateDataMapType&);
            void SendCreateToPlayer(Player*);
        };
        struct WorldSession {
            Player* player = nullptr;
            BaseEntity account, mirror;
            HousingPlayerHouseEntity house;
            WorldSession() { account.guid = {1}; mirror.guid = {4}; house.guid = {3}; house._session = this; }
            Player* GetPlayer() const { return player; }
            bool HasHousingPlayerHouseEntity() const { return true; }
            bool HasHousingNeighborhoodMirrorEntity() const { return true; }
            auto& GetHousingPlayerHouseEntity() { return house; }
            auto& GetHousingNeighborhoodMirrorEntity() { return mirror; }
            auto& GetBattlenetAccount() { return account; }
            bool CanSeeHousingPlayerHouseEntity() const;
            void BuildHousingAccountEntitiesUpdate(UpdateData*, Player*, bool);
        };
        struct Housing {
            ObjectGuid guid{3};
            ObjectGuid GetOwnerGuid() const { return {136}; }
            ObjectGuid GetHouseGuid() const { return guid; }
            int GetPlotIndex() const { return 53; }
        };
        struct Neighborhood {
            struct PlotInfo { ObjectGuid HouseGuid{}; } plot;
            int GetGuid() const { return 2; }
            PlotInfo const* GetPlotInfo(int index) const { return index == 53 ? &plot : nullptr; }
        };
        struct Map {
            virtual ~Map() = default;
            virtual bool IsNeighborhood() const { return false; }
            Map* GetEntry() { return this; }
            void SendInitTransports(Player*) {}
            void SendInitSelf(Player*);
            void Enter(Player*, bool initPlayer = true);
        };
        struct HousingMap : Map {
            Neighborhood neighborhood;
            bool IsNeighborhood() const override { return true; }
            Neighborhood const* GetNeighborhood() const { return &neighborhood; }
        };
        struct Player : BaseEntity {
            WorldSession session;
            Map* map = nullptr;
            Housing* house = nullptr;
            bool pending = false;
            std::set<ObjectGuid> m_clientGUIDs;
            Player() { session.player = this; }
            WorldSession* GetSession() { return &session; }
            Map* FindMap() { return map; }
            Map* GetMap() { return map; }
            int GetMapId() { return 2735; }
            Housing* GetHousingForNeighborhood(int id) { return id == 2 ? house : nullptr; }
            bool IsPayingForPlot(ObjectGuid owner) { return pending && owner.id == 136; }
            bool HaveAtClient(BaseEntity const*) const;
            void SendInitialPacketsAfterAddToMap();
            void SendDirectMessage(WorldPacket*) {}
            void BuildSelf(UpdateData* data, Player* target) {
        """,
        section(PLAYER, "if (!target->HaveAtClient(&GetSession()->GetBattlenetAccount())", "Map const* map = FindMap();"),
        "}};",
        section(PLAYER, "bool Player::HaveAtClient("),
        section(PLAYER, "void Player::SendInitialPacketsAfterAddToMap()", "UpdateVisibilityForPlayer();") + "}",
        section("Entities/Object/BaseEntity.cpp", "void BaseEntity::BuildFieldsUpdate("),
        section(ENTITY, "void HousingPlayerHouseEntity::BuildUpdate("),
        section(ENTITY, "void HousingPlayerHouseEntity::SendCreateToPlayer("),
        section("Handlers/HousingHandler.cpp", "bool WorldSession::CanSeeHousingPlayerHouseEntity("),
        section("Handlers/HousingHandler.cpp", "void WorldSession::BuildHousingAccountEntitiesUpdate("),
        "void Map::SendInitSelf(Player* player) { UpdateData data; player->BuildSelf(&data, player); }",
        "void Map::Enter(Player* player, bool initPlayer) { player->map = this;",
        section("Maps/Map.cpp", "ObjectGuid bnetAccountGuid = player->GetSession()->GetBattlenetAccount()",
                "player->UpdateObjectVisibility(false);"),
        "}",
        "void purchaseBundle(Player* player) { auto* session = player->GetSession(); UpdateData updateData;",
        section("Handlers/NeighborhoodHandler.cpp", "if (player->HaveAtClient(&session->GetHousingPlayerHouseEntity()))",
                "updateData.BuildPacket(&updatePacket);"),
        "}",
        r"""
        int main() {
            Map world;
            HousingMap district;
            Player p;
            Housing house;
            auto& entity = p.session.house;
            auto known = [&] { return p.HaveAtClient(&entity); };
            UpdateDataMapType ticks;
            UpdateData storage;
            auto tick = [&] {
                int cleared = entity.cleared;
                entity.BuildUpdate(ticks);
                assert(entity.cleared == cleared + 1);
            };

            // Same GUID in the world and district. An empty plot does not get a self CREATE.
            world.Enter(&p);
            assert(known() && entity.sent == "C");
            entity.sent.clear();
            district.Enter(&p);
            p.SendInitialPacketsAfterAddToMap();
            p.SendInitialPacketsAfterAddToMap();
            assert(!known() && entity.sent.empty());
            assert(p.HaveAtClient(&p.session.account) && p.HaveAtClient(&p.session.mirror));

            // CreateHousing precedes commit. Both a map tick and an explicit storage request can intervene.
            p.pending = true;
            p.house = &house;
            tick();
            p.session.BuildHousingAccountEntitiesUpdate(&storage, &p, true);
            assert(!known() && entity.sent.empty() && ticks.empty());
            p.pending = false;
            p.house = nullptr; // rolled back
            tick();
            assert(!known() && entity.sent.empty() && ticks.empty());

            // Retry succeeds. The existing purchase bundle must CREATE exactly once before any VALUES.
            p.house = &house;
            p.pending = true;
            tick();
            p.pending = false;
            district.neighborhood.plot.HouseGuid = house.guid;
            purchaseBundle(&p);
            assert(known() && entity.sent == "C");
            tick();
            assert(entity.sent == "CV" && ticks.size() == 1);

            // A move keeps the committed source visible, even through a seamless teleport.
            entity.sent.clear();
            p.pending = true;
            district.Enter(&p);
            district.Enter(&p, false);
            tick();
            assert(known() && entity.sent == "CV");
            p.pending = false;

            // A repeated loading notification must not undo ObjectUpdateFailed.
            entity.sent.clear();
            p.m_clientGUIDs.erase(entity.guid);
            p.SendInitialPacketsAfterAddToMap();
            tick();
            assert(!known() && entity.sent.empty());
            entity.SendCreateToPlayer(&p);
            tick();
            assert(known() && entity.sent == "CV");

            // Changing the profile GUID invalidates a previous mark.
            entity.sent.clear();
            entity.guid = house.guid = {30};
            tick();
            assert(!known() && entity.sent.empty());
            p.session.BuildHousingAccountEntitiesUpdate(&storage, &p, false);
            assert(known() && entity.sent == "C");

            // RPS disabled preserves native registration and automatic update behavior.
            RpsProperty::enabled = false;
            p.house = nullptr;
            entity.sent.clear();
            district.Enter(&p);
            assert(known() && entity.sent.empty());
            p.m_clientGUIDs.clear();
            tick();
            p.SendInitialPacketsAfterAddToMap();
            assert(known() && entity.sent == "V");
        }
        """,
    ))


class HousingVisibility(unittest.TestCase):
    @unittest.skipUnless(COMPILER, "Requires C++20")
    def test_house_create_before_values(self):
        with tempfile.TemporaryDirectory() as work:
            path = Path(work)
            (path / "probe.cpp").write_text(probe(), encoding="utf-8")
            if Path(COMPILER).name.lower() == "cl.exe":
                flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/Fe:probe.exe"]
            else:
                flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror", "-o", "probe.exe"]
            subprocess.run([COMPILER, *flags, "probe.cpp"], cwd=path, check=True)
            subprocess.run([path / "probe.exe"], cwd=path, check=True)


if __name__ == "__main__":
    unittest.main()
