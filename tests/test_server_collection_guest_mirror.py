"""Verify guest permission and self-whisper payloads without a running client."""

import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


GAME = Path(__file__).resolve().parents[1] / "src/server/game"
COMPILER = shutil.which("cl.exe") or shutil.which("g++")

PROBE = r"""
#include <cassert>
#include <cstdint>
#include <format>
#include <string>
#include <vector>

using uint8 = std::uint8_t;
using uint32 = std::uint32_t;
struct ObjectGuid {
    uint32 value;
    std::string ToString() const { return std::format("Housing-3-{}", value); }
};
struct Housing {
    uint32 GetPropertyMapId() const { return 5001; }
    ObjectGuid GetHouseGuid() const { return {99}; }
};
constexpr int CHAT_MSG_WHISPER = 1, LANG_ADDON = 2, DEFAULT_LOCALE = 3;
namespace Trinity {
    template <class... Args> std::string StringFormat(std::format_string<Args...> fmt, Args&&... args) {
        return std::format(fmt, std::forward<Args>(args)...);
    }
}
struct Player {
    std::vector<std::string> messages;
    void SendDirectMessage(std::string const& msg) { messages.push_back(msg); }
};
namespace WorldPackets::Housing {
    struct HousingGetPlayerPermissionsResponse {
        ObjectGuid HouseGuid;
        uint8 PermissionFlags = 0;
        std::string Write() const { return std::format("{}-{:x}", HouseGuid.value, PermissionFlags); }
    };
}
namespace WorldPackets::Chat {
    struct Chat {
        std::string body;
        void Initialize(int type, int lang, Player* sender, Player* receiver, std::string const& data,
                        int, std::string, int, std::string const& prefix) {
            assert(type == CHAT_MSG_WHISPER && lang == LANG_ADDON && sender == receiver && prefix == "NN_HGEDIT");
            body = data;
        }
        std::string Write() const { return body; }
    };
}
#include "RoleplayCollectionGuestMirror.cpp"

int main() {
    using namespace RpsCollection::GuestMirror;
    Player guest;
    Housing house;
    assert(Flags(false) == 0x10 && Flags(true) == 0x48);
    assert(!(Flags(true) & 0x80));
    // The interior visitor bit overlaps part of the old blueprint mask.
    // Blueprint authorization must not depend on these client hints.
    assert((Flags(true) & HOUSING_PERMISSIONS_BLUEPRINT) == 0x08);
    Reply(guest, 0, &house);
    Reply(guest, 0, nullptr);
    assert(guest.messages.empty());
    Permissions(guest, house.GetHouseGuid(), true);
    Permissions(guest, house.GetHouseGuid(), false);
    Reply(guest, 17, &house);
    Reply(guest, 18, &house, true);
    Reply(guest, UINT32_MAX, nullptr, true);
    assert((guest.messages == std::vector<std::string>{
        "99-48", "99-10", "1|17|1|5001|Housing-3-99", "1|18|1|5001|Housing-3-99|1", "1|4294967295|0|0|0" }));
}
"""


@unittest.skipUnless(COMPILER, "Requires C++20 and std::format")
class GuestMirror(unittest.TestCase):
    def test_guest_blueprints_denied_independently_of_editor_flags(self):
        source = (GAME / "Handlers/HousingHandler.cpp").read_text(encoding="utf-8")
        export = source.split("void WorldSession::HandleHousingBlueprintExport(", 1)[1].split("\n}", 1)[0]
        self.assertIn("if (player->GetActivePropertyId())\n            return HOUSING_RESULT_BLUEPRINT_LOCATION_INVALID;", export)
        importing = source.split("void WorldSession::HandleHousingBlueprintImport(", 1)[1].split("\n}", 1)[0]
        self.assertIn("if (!housing || !PlayerCanEditHousing(player, housing) || housing->NativeMutationBlocked())\n"
                      "            return HOUSING_RESULT_BLUEPRINT_LOCATION_INVALID;", importing)
        check = source.split("bool PlayerCanEditHousing(", 1)[1].split("\n    }", 1)[0]
        self.assertIn("housing->GetPropertyId() != player->GetActivePropertyId()", check)
        self.assertIn("return !player->IsPropertyGuest()", check)

    def test_guest_mask_and_correlated_replies(self):
        with tempfile.TemporaryDirectory() as work:
            tmp = Path(work)
            for name in ("ObjectGuid", "ChatPackets", "Housing", "HousingPackets", "Player", "StringFormat"):
                (tmp / (name + ".h")).touch()
            defines = (GAME / "Housing/HousingDefines.h").read_text(encoding="utf-8")
            masks = re.findall(r"constexpr uint8 HOUSING_PERMISSIONS_(?:VISITOR|BLUEPRINT)\s*=\s*0x\w+;", defines)
            self.assertEqual(len(masks), 2)
            (tmp / "HousingDefines.h").write_text("\n".join(masks))
            (tmp / "probe.cpp").write_text(PROBE)
            if Path(COMPILER).name.lower() == "cl.exe":
                flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/I.", f"/I{GAME / 'RolePlay'}", "/Fe:probe.exe"]
            else:
                flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.", "-I", GAME / "RolePlay", "-o", "probe.exe"]
            subprocess.run([COMPILER, *flags, "probe.cpp"], cwd=tmp, check=True)
            subprocess.run([tmp / "probe.exe"], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
