"""Exercise the NN_HGEDIT grant stream with the core's Housing GUID factory and formatter."""

import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SRC = Path(__file__).resolve().parents[1] / "src"
GAME = SRC / "server/game"
OBJECT = GAME / "Entities/Object"
COMPILER = shutil.which("cl.exe") or shutil.which("g++") or shutil.which("clang++")

PROBE = r"""
#define FMT_HEADER_ONLY
#include "ObjectGuid.h"
#include "RoleplayCollectionGuestOffers.h"
#include "RoleplayCollectionMode.h"
#include <fmt/format.h>
#include <algorithm>
#include <cassert>
#include <charconv>
#include <cctype>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#define ASSERT(test, ...) assert(test)
ObjectGuid const ObjectGuid::Empty{};
#include "guid.inc"
std::string ObjectGuid::ToString() const {
    assert(GetHigh() == HighGuid::Housing);
    fmt::memory_buffer buffer;
    fmt::format_context context(fmt::appender(buffer), fmt::format_args{});
    Formats::FormatHousing(context, "Housing", *this);
    return fmt::to_string(buffer);
}
namespace Trinity {
    template<typename... Args> std::string StringFormat(fmt::format_string<Args...> pattern, Args&&... args) {
        return fmt::format(pattern, std::forward<Args>(args)...);
    }
}
struct Housing {
    uint32 GetPropertyMapId() const { return 5001; }
    ObjectGuid GetHouseGuid() const { return ObjectGuid::Create<HighGuid::Housing>(3,9,7,42); }
} scene;
struct Player;
struct WorldSession {
    Player* GetPlayer() const { return owner; }
    bool PlayerLogout() const { return logout; }
    Player* owner;
    bool logout = false;
};
struct Player {
    WorldSession session{this};
    bool guest = true, preview = false, crossing = false, online = true;
    GuidUnorderedSet allowed;
    std::vector<std::string> sent;
    bool IsInWorld() const { return online; }
    bool IsBeingTeleported() const { return crossing; }
    bool IsPropertyGuest() const { return guest; }
    bool IsPropertyPreview() const { return preview; }
    uint64 GetActivePropertyId() const { return 81; }
    Housing const* GetGuestPropertyScene(uint64 id) const { return id==81 ? &scene : nullptr; }
    WorldSession* GetSession() { return &session; }
    void SendDirectMessage(std::string const& body) { assert(body.size() <= 240); sent.push_back(body); }
};
constexpr auto CHAT_MSG_WHISPER=1, LANG_ADDON=2, DEFAULT_LOCALE=3;
namespace WorldPackets::Chat {
    struct Chat {
        std::string body;
        void Initialize(int type, int lang, Player* sender, Player* receiver, std::string const& data,
                        int, std::string, int, std::string const& prefix) {
            assert(type==CHAT_MSG_WHISPER && lang==LANG_ADDON && sender==receiver && prefix=="NN_HGEDIT");
            body=data;
        }
        std::string Write() const { return body; }
    };
}
namespace WorldPackets::Housing {
    struct HousingGetPlayerPermissionsResponse {
        ObjectGuid HouseGuid;
        uint8 PermissionFlags = 0;
        std::string Write() const { return "unused"; }
    };
}

#include "RoleplayCollectionGuestMirror.cpp"
#include "RoleplayCollectionGuestLocks.cpp"

namespace RpsCollection {
    bool enabled=false, world=true;
    bool IsWorldThread() { return world; }
    bool GuestEditorLocksEnabled() { return enabled; }
    GuidUnorderedSet GuestOffers::Movable(Player& guest) { return guest.allowed; }
}

int main() {
    using namespace RpsCollection;
    Player guest,other;
    GuestLocks::View view,independent;
    auto house=scene.GetHouseGuid();
    auto a=ObjectGuid::Create<HighGuid::Housing>(1,1,26711,0x8000000000000001ULL);
    auto b=ObjectGuid::Create<HighGuid::Housing>(1,1,26711,0x3EA);
    assert(a.ToString()=="Housing-1-1-26711-8000000000000001");
    assert(b.ToString()=="Housing-1-1-26711-3EA");
    assert(ObjectGuid::Create<HighGuid::Housing>(1,1,4458,1).ToString()=="Housing-1-1-4458-1");
    guest.allowed.insert(a);
    auto sync=[&]{ GuestLocks::Refresh(view,guest,house); };
    sync();
    enabled=true; sync(); // No addon handshake yet.
    view.RequestId=17;
    enabled=false; sync();
    enabled=true; world=false; sync();
    world=true; guest.guest=false; sync();
    guest.guest=true; guest.preview=true; sync();
    guest.preview=false; guest.crossing=true; sync();
    guest.crossing=false; guest.session.logout=true; sync();
    guest.session.logout=false; guest.session.owner=&other; sync();
    guest.session.owner=&guest;
    GuestLocks::Refresh(view,guest,ObjectGuid::Create<HighGuid::Housing>(3,9,7,43));
    assert(guest.sent.empty() && !view.Sent);
    GuestMirror::Reply(guest,17,&scene,true);
    sync(); sync();
    assert((guest.sent==std::vector<std::string>{
        "1|17|1|5001|Housing-3-7-42-9|1","2|17|1|1|Housing-3-7-42-9","3|17|1|1|Housing-1-1-26711-8000000000000001"}));
    assert(other.sent.empty());
    independent.RequestId=17;
    other.allowed.insert(b);
    GuestLocks::Refresh(independent,other,house);
    assert(other.sent.size()==2 && other.sent.back()=="3|17|2|1|Housing-1-1-26711-3EA");
    guest.allowed.insert(b); sync();
    assert(guest.sent.size()==5 && guest.sent[3]=="2|17|3|2|Housing-3-7-42-9");
    assert(guest.sent.back()=="3|17|3|1|"+a.ToString()+"|"+b.ToString()
        || guest.sent.back()=="3|17|3|1|"+b.ToString()+"|"+a.ToString());
    guest.allowed.erase(a); sync();
    assert(guest.sent.size()==7 && guest.sent.back()=="3|17|4|1|Housing-1-1-26711-3EA");
    GuestLocks::Refresh(view,guest,house,true);
    GuestLocks::Refresh(view,guest,house,true);
    assert(guest.sent.size()==8 && guest.sent.back()=="2|17|5|0|Housing-3-7-42-9");
    sync();
    assert(guest.sent.back()=="3|17|6|1|Housing-1-1-26711-3EA");
    guest.allowed.insert(house); sync();
    assert(guest.sent.back()=="2|17|7|0|Housing-3-7-42-9"); // Malformed mixed set fails closed.
    view={}; view.RequestId=18;
    guest.allowed.clear(); sync(); sync();
    assert(guest.sent.size()==12 && guest.sent.back()=="2|18|8|0|Housing-3-7-42-9");
    assert(other.sent.size()==2);

    // Worst case for request, generation, index and token widths.
    guest.sent.clear();
    view={}; view.RequestId=UINT32_MAX;
    GuestLocks::Generation=UINT64_MAX-2;
    std::set<std::string> expected;
    for (uint32 i=0; i<1000; ++i) {
        auto guid=ObjectGuid::Create<HighGuid::Housing>(1,65535,UINT32_MAX,UINT64_MAX-i);
        guest.allowed.insert(guid);
        expected.insert(guid.ToString());
    }
    sync(); sync();
    assert(guest.sent.front()=="2|4294967295|18446744073709551614|1000|Housing-3-7-42-9");
    assert(guest.sent.size()<=251);
    unsigned index=1;
    for (std::size_t n=1; n<guest.sent.size(); ++n) {
        auto const& body=guest.sent[n];
        auto prefix="3|4294967295|18446744073709551614|"+std::to_string(index)+"|";
        assert(body.starts_with(prefix) && body.back()!='|');
        std::istringstream stream(body.substr(prefix.size()));
        std::string token;
        while (std::getline(stream,token,'|')) {
            assert(expected.erase(token)==1);
            ++index;
        }
    }
    assert(expected.empty() && index==1001);
    guest.allowed.insert(a); sync();
    assert(guest.sent.back()=="2|4294967295|18446744073709551615|0|Housing-3-7-42-9");
}
"""


def formatter():
    """Compile the real Housing high/low layout, numeric conversion, case and delimiters."""
    source = (OBJECT / "ObjectGuid.cpp").read_text(encoding="utf-8")
    util = (SRC / "common/Utilities/Util.h").read_text(encoding="utf-8")
    upper = util[util.index("struct CharToUpper"):util.index("} inline constexpr charToUpper;") + len("} inline constexpr charToUpper;")]
    common = source[source.index("struct FormatPadding"):source.index("static fmt::appender AppendComponent(fmt::format_context& ctx, std::string_view")]
    housing = source[source.index("static fmt::appender FormatHousing("):source.index("static ObjectGuid ParseHousing(")]
    start = source.index("ObjectGuid ObjectGuidFactory::CreateHousing(")
    factory = source[start:source.index("\n}", start)+2]
    return upper + "\nstruct Formats {\n" + common + housing + "\n};\n" + factory + "\n"


@unittest.skipUnless(COMPILER, "Requires C++20")
class GuestLocksTest(unittest.TestCase):
    def test_guest_private_guid_batches_and_revocation(self):
        with tempfile.TemporaryDirectory() as work:
            tmp = Path(work)
            for name in ("ChatPackets", "Housing", "HousingPackets", "Player", "StringFormat", "WorldSession"):
                (tmp / (name + ".h")).touch()
            limits = (GAME / "Housing/HousingDefines.h").read_text(encoding="utf-8")
            constants = re.findall(r"constexpr uint(?:8|32) (?:MAX_HOUSING_(?:DECOR_PER_ROOM|ROOMS_PER_HOUSE)|HOUSING_PERMISSIONS_VISITOR)\s*=\s*\w+;", limits)
            self.assertEqual(len(constants), 3)
            (tmp / "HousingDefines.h").write_text("#pragma once\n" + "\n".join(constants))
            (tmp / "guid.inc").write_text(formatter(), encoding="utf-8")
            (tmp / "probe.cpp").write_text(PROBE, encoding="utf-8")
            includes = (tmp, GAME / "RolePlay", OBJECT, SRC / "common", SRC / "common/Utilities", SRC.parent / "dep/fmt/include")
            if Path(COMPILER).name.lower() == "cl.exe":
                flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", *(f"/I{p}" for p in includes), "/Fe:probe.exe"]
            else:
                flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror", *(f"-I{p}" for p in includes), "-o", "probe.exe"]
            subprocess.run([COMPILER, *flags, "probe.cpp"], cwd=tmp, check=True)
            subprocess.run([tmp / "probe.exe"], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
