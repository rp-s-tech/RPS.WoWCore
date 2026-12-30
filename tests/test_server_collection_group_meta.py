"""Exercise the actual GO facing cache with in-memory startup rows and a transaction sink."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
GAME = ROOT / "src/server/game"
COMPILER = "cl.exe" if os.name == "nt" else "g++"


@unittest.skipUnless(shutil.which(COMPILER), "C++20 compiler required")
class GroupMetadata(unittest.TestCase):
    def test_tilted_members_after_restart_and_yaw_change(self):
        with tempfile.TemporaryDirectory() as work:
            path = Path(work)
            for name in ("Config", "DatabaseEnv", "Log", "Position", "Util"):
                (path / f"{name}.h").touch()
            (path / "DatabaseEnvFwd.h").write_text(
                "#pragma once\nstruct Tx; using CharacterDatabaseTransaction = Tx*;\n")
            # Use the same angle extraction and normalization as the game.
            quat = (ROOT / "dep/g3dlite/source/Quat.cpp").read_text(encoding="utf-8")
            ypr = quat.split("void Quat::toYPRAngles(", 1)[1].split("{", 1)[1].split("}", 1)[0]
            position = (GAME / "Entities/Object/Position.cpp").read_text(encoding="utf-8")
            norm = position.split("float Position::NormalizeOrientation(float o)", 1)[1].split("{", 1)[1].split("}", 1)[0]
            source = r"""
                #define _USE_MATH_DEFINES
                #include "QuaternionData.h"
                #include "StringFormat.cpp"
                #include <algorithm>
                #include <cassert>
                #include <cmath>
                #include <string>
                #include <string_view>
                using std::clamp;
                void QuaternionData::toEulerAnglesZYX(float& fYAngle, float& fPAngle, float& fRAngle) const {
                """ + ypr + """
                }
                struct Position { static float NormalizeOrientation(float o) {
                """ + norm + r"""
                }};
                namespace Trinity::Impl {
                    std::string ByteArrayToHexStr(uint8 const* p, size_t n) {
                        std::string out;
                        for (size_t i=0; i<n; ++i) out += Trinity::StringFormat("{:02X}",p[i]);
                        return out;
                    }
                }
                #define TC_LOG_ERROR(...) ((void)0)
                struct Config {
                    bool enabled = false;
                    bool GetBoolDefault(char const*, bool, bool) { return enabled; }
                } cfg, *sConfigMgr = &cfg;
                struct Tx {
                    std::string sql;
                    void Append(char const* s) { sql = s; }
                    template<class... T>
                    void PAppend(Trinity::FormatString<T...> fmt, T&&... args) {
                        sql = Trinity::StringFormat(fmt, std::forward<T>(args)...);
                    }
                };
                struct Field {
                    double n = 0;
                    std::string s;
                    uint64 GetUInt64() const { return uint64(n); }
                    uint32 GetUInt32() const { return uint32(n); }
                    double GetDouble() const { return n; }
                    std::string GetString() const { return s; }
                    bool IsNull() const { return !n; }
                };
                struct Rows {
                    Field values[6];
                    Field* Fetch() { return values; }
                    bool NextRow() { return false; }
                };
                using QueryResult = Rows*;
                struct DB {
                    Rows schema, data;
                    unsigned reads = 0;
                    Rows* Query(std::string_view sql) {
                        ++reads;
                        return sql.find("information_schema") != sql.npos ? &schema : &data;
                    }
                } CharacterDatabase;
                #include "RoleplayCollectionGroupMeta.cpp"
                int main() {
                    namespace Meta = RpsCollection::GroupMeta;
                    Meta::Load();
                    assert(!Meta::Enabled() && CharacterDatabase.reads==0);
                    cfg.enabled=true;
                    Meta::Load();
                    assert(!Meta::Enabled() && CharacterDatabase.reads==1);
                    CharacterDatabase.schema.values[0].n=6;
                    CharacterDatabase.schema.values[1].n=1;
                    Meta::Load();
                    assert(Meta::Enabled());
                    RpsWorldDecor::Store::Record row;
                    row.Id=42; row.Owner=81; row.Entry=123;
                    auto turn = [&](float angle) {
                        float roll=.48f;
                        row.RotX=std::cos(angle/2)*std::sin(roll/2);
                        row.RotY=std::sin(angle/2)*std::sin(roll/2);
                        row.RotZ=std::sin(angle/2)*std::cos(roll/2);
                        row.RotW=std::cos(angle/2)*std::cos(roll/2);
                    };
                    turn(-.1f);
                    float original=Meta::Facing(row), facing=4.548058986663818f;
                    assert(original>6 && original<6.2f);
                    Tx tx;
                    Meta::Append(&tx,row,facing,"A'B");
                    assert(tx.sql.find("412742")!=tx.sql.npos && tx.sql.find("A'B")==tx.sql.npos);
                    assert(Meta::Facing(row)==original);
                    Meta::Publish(row,facing,"A'B");
                    row.X=-8440; row.Scale=2.3f;
                    assert(Meta::Facing(row)==facing && Meta::Name(row)=="A'B");
                    Meta::Remove(&tx,row.Id);
                    assert(tx.sql.find("DELETE FROM")==0 && Meta::Facing(row)==facing);
                    Meta::Forget(row.Id);
                    assert(Meta::Facing(row)==original);
                    auto f=CharacterDatabase.data.values;
                    f[0].n=42; f[1].n=81; f[2].n=123; f[3].n=facing; f[4].n=original; f[5].s="A'B";
                    Meta::Load();
                    assert(Meta::Facing(row)==facing && Meta::Name(row)=="A'B");
                    turn(.3f);
                    assert(std::abs(Meta::Facing(row)-(facing+.4f))<.000002f);
                    row.ParentId=5;
                    Meta::Publish(row,facing,"ignored");
                    row.ParentId=0;
                    assert(Meta::Name(row).empty());
                    row.Owner=2;
                    assert(std::abs(Meta::Facing(row)-.3f)<.000001f);
                    row.Owner=81; row.Entry=124;
                    assert(std::abs(Meta::Facing(row)-.3f)<.000001f);
                }
            """
            (path / "test.cpp").write_text(source, encoding="utf-8")
            includes = [path, GAME / "RolePlay", GAME / "Entities/GameObject", ROOT / "src/common",
                        ROOT / "src/common/Utilities", ROOT / "dep/fmt/include"]
            if os.name == "nt":
                args = [COMPILER, "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/DFMT_HEADER_ONLY",
                        *(f"/I{p}" for p in includes), "test.cpp", "/Fe:test.exe"]
            else:
                args = [COMPILER, "-std=c++20", "-DFMT_HEADER_ONLY", *(f"-I{p}" for p in includes),
                        "test.cpp", "-o", "test.exe"]
            subprocess.run(args, cwd=path, check=True)
            subprocess.run([str(path / "test.exe")], cwd=path, check=True)
