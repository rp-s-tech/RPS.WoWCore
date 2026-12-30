"""Exercise native Housing reply codes and prices without a server."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

from test_housing_plot_payments import source

COMPILER = shutil.which("cl.exe") or shutil.which("g++") or shutil.which("clang++")


def decor_reply_checks():
    # Compile the actual reply expressions, including refusals before RPS dispatch.
    checks = []
    for action in ("Place", "Move", "Remove", "Lock", "SetDyeSlots", "DeleteFromStorage", "RedeemDeferredDecor"):
        handler = source("Handlers/HousingHandler.cpp", "void WorldSession::HandleHousingDecor" + action + "(")
        expressions = re.findall(r"response\.Result\s*=\s*([^;]+);", handler)
        expected = {"HOUSING_RESULT_NOT_ON_OWNED_PLOT": 85} if action not in ("DeleteFromStorage", "RedeemDeferredDecor") else {}
        if action in ("Place", "Move", "Remove"):
            expected["HOUSING_RESULT_TOO_MANY_REQUESTS"] = 105
        for result, wire in expected.items():
            expr, = (e for e in expressions if result in e)
            checks.append(f'static_assert({expr} == {wire}, "{action}: {result}");')
        variable = "mintResult" if action == "RedeemDeferredDecor" else "result"
        expr, = (e for e in expressions if re.search(rf"\b{variable}\b", e))
        for code, wire in (("SUCCESS", 0), ("MISSING_DYE", 73), ("TOO_MANY_REQUESTS", 105)):
            value = re.sub(rf"\b{variable}\b", "HOUSING_RESULT_" + code, expr)
            checks.append(f'static_assert({value} == {wire}, "{action}: {code}");')
    return "\n".join(checks)


def probe():
    return "\n".join((
        r"""
        #include <cassert>
        #include <cstdint>
        #include <map>
        #include <string>
        #include <vector>
        using uint64 = uint64_t;
        using uint32 = uint32_t;
        using uint8 = uint8_t;
        """,
        source("Housing/HousingDefines.h", "enum HousingResult :", "\n};"),
        source("RolePlay/RoleplayHousingResult.h", "namespace RpsHousing"),
        decor_reply_checks(),
        r"""
        // Neighborhood UI and purchase/move replies use 12.1.5.70575 numbering.
        static_assert(RpsHousing::WireResult(HOUSING_RESULT_CANNOT_AFFORD) == 20);
        static_assert(RpsHousing::WireResult(HOUSING_RESULT_MAX_STORAGE_DECOR_REACHED) == 70);
        static_assert(RpsHousing::WireResult(HOUSING_RESULT_MISSING_CORE_FIXTURE) == 72);
        static_assert(RpsHousing::WireResult(HOUSING_RESULT_PLOT_NOT_FOUND) == 92);
        static_assert(RpsHousing::WireResult(HOUSING_RESULT_PLOT_NOT_VACANT) == 93);
        static_assert(RpsHousing::WireResult(HOUSING_RESULT_PLOT_RESERVED) == 95);
        static_assert(RpsHousing::WireResult(HOUSING_RESULT_TRANSACTION_FAILURE) == 106);
        """,
        source("Housing/HousingDefines.h", "static constexpr uint64 HOUSE_MOVE_COST_COPPER", ";"),
        source("Housing/HousingDefines.h", "static constexpr uint32 MAX_NEIGHBORHOOD_PLOTS", ";"),
        source("Entities/Player/Player.h", "inline constexpr uint64 MAX_MONEY_AMOUNT", ";"),
        r"""
        struct Guid {
            int id;
            bool IsEmpty() const { return !id; }
            std::string ToString() const { return std::to_string(id); }
            bool operator==(Guid const&) const = default;
        };
        struct Neighborhood {
            struct PlotInfo { Guid OwnerGuid{136}, HouseGuid{7}; } claim;
            struct Member { uint8 PlotIndex=53; } member;
            bool taken=false;
            Member* GetMember(Guid) { return &member; }
            PlotInfo* GetPlotInfo(uint8 p) { return p==member.PlotIndex || taken ? &claim : nullptr; }
            Guid GetGuid() const { return {2}; }
            int GetNeighborhoodMapID() const { return 1; }
        } district;
        struct Map { virtual ~Map()=default; };
        struct HousingMap:Map { Neighborhood* GetNeighborhood() { return &district; } } outdoor;
        struct Housing {
            int GetPropertyId() const { return 0; }
            bool NativeMutationBlocked() const { return false; }
            static bool PaymentPending(Guid) { return false; }
            Guid GetOwnerGuid() const { return {136}; }
            Guid GetNeighborhoodGuid() const { return {2}; }
            Guid GetHouseGuid() const { return {7}; }
            uint8 GetPlotIndex() const { return district.member.PlotIndex; }
        } house;
        struct Player {
            bool pending=false, reserved=false, visiting=false;
            bool IsBeingTeleported() const { return false; }
            int GetActivePropertyId() const { return visiting ? 4 : 0; }
            Housing* GetHousing() const { return &house; }
            Map* GetMap() const { return &outdoor; }
            Guid GetGUID() const { return {136}; }
            bool IsPlotPaymentPending() const { return pending; }
            bool IsPropertyProfileReserved(int) const { return reserved; }
        };
        struct NeighborhoodPlotData { int PlotIndex; uint64 Cost; };
        NeighborhoodPlotData from{53,10000000}, to{48,10000137};
        struct Registry {
            Neighborhood* GetNeighborhood(Guid g) const { return g.id==2 ? &district : nullptr; }
            std::vector<NeighborhoodPlotData const*> GetPlotsForMap(int id) const {
                assert(id==1); return {&from,&to};
            }
        } sNeighborhoodMgr,sHousingMgr;
        enum { CONFIG_HOUSING_ENABLE_MOVE_HOUSE,CONFIG_HOUSING_ENABLE_DELETE_HOUSE };
        struct World {
            bool flags[2]={true,true};
            bool getBoolConfig(int i) const { return flags[i]; }
        } world,*sWorld=&world;
        namespace GameTime { uint64 GetGameTime(){ return 100; } }
        namespace RpsWorldDecor { bool Active(Player const&) { return false; } }
        namespace RpsProperty::Market {
        """,
        source("RolePlay/RoleplayPropertyMarket.h", "using Fields =", "\n    };"),
        source("RolePlay/RoleplayPropertyMarket.h", "struct Response", "\n    };"),
        r"""
            bool active=true;
            bool Enabled(){return active;}
            bool ok;
            Fields data;
            void Reply(Player&,Request const&,Response r,std::string const& error={}) {
                ok=error.empty(); data=r.Data;
            }
            void NativePrice(Player&,Request const&);
        }
        """,
        source("Handlers/NeighborhoodHandler.cpp", "void RpsProperty::Market::NativePrice("),
        r"""
        int main(){
            using namespace RpsProperty::Market;
            Player actor;
            Request req{"nativePrice","id",0,0,{{"action","move"},{"plot","48"}}};
            auto price=[&](std::string const& expected){
                ok=expected.empty(); data.clear();
                NativePrice(actor,req);
                if (expected.empty()) { assert(!ok && data.empty()); return; }
                assert(ok && data.at("amount")==expected && data.at("houseGuid")=="7");
                assert(data.at("plot")==req.Args.at("plot") && data.at("action")==req.Args.at("action"));
                assert(data.at("neighborhoodGuid")=="2" && data.at("expires")=="130");
                assert(data.at("limit")=="99999999999");
            };
            price("5000000");
            actor.pending=true; price(""); actor.pending=false;
            actor.visiting=true; price(""); actor.visiting=false;
            actor.reserved=true; price(""); actor.reserved=false;
            district.taken=true; price(""); district.taken=false;
            active=false; price(""); active=true;
            world.flags[0]=false; price(""); world.flags[0]=true;
            req.Args["amount"]="1"; price(""); req.Args.erase("amount");
            req.Args["plot"]="53"; price("");
            req.Args["action"]="refund"; price("10000000");
            district.member.PlotIndex=48; price("");
            req.Args["plot"]="48"; price("10000137");
            district.claim.OwnerGuid={137}; price(""); district.claim.OwnerGuid={136};
            world.flags[1]=false; price(""); world.flags[1]=true;
            to.Cost=0; price("0");
            to.PlotIndex=-1; price("");
        }
        """,
    ))


class NativePrice(unittest.TestCase):
    @unittest.skipUnless(COMPILER, "Requires C++20")
    def test_move_and_current_plot_refund(self):
        with tempfile.TemporaryDirectory() as work:
            path = Path(work)
            (path / "probe.cpp").write_text(probe(), encoding="utf-8")
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/Fe:probe.exe"] if Path(COMPILER).name.lower() == "cl.exe" else [
                "-std=c++20", "-Wall", "-Wextra", "-Werror", "-o", "probe.exe"]
            subprocess.run([COMPILER, *flags, "probe.cpp"], cwd=path, check=True)
            subprocess.run([path / "probe.exe"], cwd=path, check=True)


if __name__ == "__main__":
    unittest.main()
