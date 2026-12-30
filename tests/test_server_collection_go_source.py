"""Exercise permanent GO selection and post-commit grid refresh without a DB or live map."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SRC = Path(__file__).resolve().parents[1] / "src"
RP = SRC / "server/game/RolePlay"

PROBE = r"""
#include "RoleplayCollectionGoLock.h"
#include "RoleplayCollectionGoSource.h"
#include "RoleplayCollectionPairs.h"
#include "RoleplayWorldModels.h"
#include "RoleplayWorldDecorStore.h"
#include "RoleplayLayer.h"
#include "StringFormat.cpp"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>

constexpr uint32 Guid = 50004903, GoEntry = 9062234, Display = 9551364, File = 7959391;
constexpr int GAMEOBJECT_TYPE_GENERIC = 5, GO_STATE_READY = 1, HOUSING_DECOR_MODEL_TYPE_M2 = 1;
constexpr int GAMEOBJECT_TYPE_PHASEABLE_MO = 43, HOUSING_DECOR_MODEL_TYPE_WMO = 2;
bool staff = true, models = true, paired = false, grouped = false, quest = false, scripted = false;
bool guarded = false, clicked = false, layer = true, loaded = true, addon = false;
int reloaded = 0, removed = 0, indexed = 0;
float releasedAt = 0;
bool bound = false, bridge = true, canConvert = true;
struct Position {
    float x=3, y=4, z=5, o=0;
    float GetPositionX() const { return x; } float GetPositionY() const { return y; }
    float GetPositionZ() const { return z; } float GetOrientation() const { return o; }
    bool IsPositionValid() const { return true; }
    static float NormalizeOrientation(float v) { return v; }
    void Relocate(float a,float b,float c,float d) { *this={a,b,c,d}; }
};
struct QuaternionData {
    float x=0,y=0,z=0,w=1;
    bool operator==(QuaternionData const&) const = default;
    bool isUnit() const { return std::abs(x*x+y*y+z*z+w*w-1)<1e-5; }
    void toEulerAnglesZYX(float& yaw,float&,float&) const { yaw=2*std::atan2(z,w); }
};
namespace Trinity { bool IsValidMapCoord(float x,float y,float z) { return std::isfinite(x+y+z); } }
enum class HighGuid { GameObject };
struct ObjectGuid {
    template<HighGuid> static ObjectGuid Create(uint32,uint32,uint64){ return {}; }
    bool IsEmpty() const { return true; }
    uint64 GetCounter() const { return 77; }
};
struct GameObjectTemplate {
    uint32 entry=GoEntry, type=5, displayId=Display, ScriptId=0;
    bool IsEmptyForWorldSettings=true;
    std::string StringId, AIName, name="world/test.m2";
    struct { uint32 data[35]={}; } raw;
    float size=1;
} info;
#include "RoleplayCollectionModelPolicy.h"
struct GameObjectData {
    uint32 id=GoEntry, mapId=1, spawnId=Guid, scriptId=0;
    bool dbData=true,spawnTrackingData=false,poolId=false,phaseUseFlags=false,phaseId=false,phaseGroup=false;
    int terrainSwapMap=-1,spawntimesecs=120,goState=1,artKit=0,spawnGroupData=0;
    std::vector<int> spawnTrackingQuestObjectives,spawnDifficulties{0};
    std::string StringId;
    Position spawnPoint;
    QuaternionData rotation;
    float size=-1;
} data;
struct Addon {
    int Faction=0,Flags=1,Mingold=0,Maxgold=0,WorldEffectID=0,AIAnimKitID=0;
    std::vector<uint32> ArtKits;
} effect;
struct Objects {
    auto GetGameObjectTemplateAddon(uint32) { return addon ? &effect : nullptr; }
    std::vector<int> GetGOQuestRelations(uint32){return {};}
    std::vector<int> GetGOQuestInvolvedRelations(uint32){return {};}
    std::vector<int> GetGameObjectQuestItemList(uint32){return {};}
    bool IsGameObjectForQuests(uint32){return quest;}
    auto GetGameObjectData(uint64){return &data;}
    auto GetGameObjectTemplate(uint32){return &info;}
    auto& NewOrExistGameObjectData(uint64 s){assert(s==Guid);return data;}
    void RemoveGameobjectFromGrid(GameObjectData*){--indexed;}
    void AddGameobjectToGrid(GameObjectData*){++indexed;}
    int GetDefaultSpawnGroup(){return 0;}
    bool GetGameObjectAddon(uint64){return false;}
    bool GetGameObjectOverride(uint64){return false;}
    ObjectGuid GetLinkedRespawnGuid(ObjectGuid){return {};}
    std::vector<std::vector<uint64>> mGameEventGameobjectGuids;
    template<class T> bool IsPartOfAPool(uint64){return false;}
} objects;
auto sObjectMgr=&objects, sPoolMgr=&objects, sGameEventMgr=&objects;
struct DisplayStore {
    int FileDataID=File,AlternateDisplayType=0,ClientCreatureDisplayInfoID=0,ClientItemID=0,ObjectEffectPackageID=0;
    DisplayStore* LookupEntry(uint32 id){return id==Display?this:nullptr;}
} sGameObjectDisplayInfoStore;
namespace GameObjectSettingsPolicy {
    bool IsEmptyTemplate(uint32,uint32 const (&raw)[35],bool script) {
        return !script && std::ranges::all_of(raw, [](uint32 value){return value==0;});
    }
}
struct HouseDecorData { int ModelType=1,ModelFileDataID=File; } visual;
namespace RpsWorldDecor::Models {
    bool Enabled(){return models;}
    bool IsModel(uint32 id){return id==FileBase+File;}
    HouseDecorData const* Lookup(uint32 id){return (IsModel(id)||id==70||id==75)?&visual:nullptr;}
}
struct Map;
struct GameObject : Position {
    auto GetGOInfo() const {return &info;}
    uint32 GetEntry() const {return GoEntry;}
    uint32 GetDisplayId() const {return Display;}
    bool GetScriptId() const {return scripted;}
    bool GetSpellId() const {return false;}
    bool IsInWorld(){return true;} bool IsDestroyedObject(){return false;}
    auto GetGameObjectData(){return &data;}
    bool isSpawned(){return true;} bool isSpawnedByDefault(){return true;}
    bool GetRespawnTime(){return false;} bool GetTransport(){return false;}
    ObjectGuid GetOwnerGUID(){return {};} int GetGoState(){return GO_STATE_READY;}
    auto GetLocalRotation(){return data.rotation;}
    float GetObjectScale(){return data.size>0 ? data.size:1;}
    static bool CreateGameObjectFromDB(uint64 s,Map*){assert(s==Guid);++reloaded;return true;}
} object;
struct Map {
    std::multimap<uint64,GameObject*> instances{{Guid,&object}};
    auto& GetGameObjectBySpawnIdStore(){return instances;}
    GameObject* GetGameObjectBySpawnId(uint64){return &object;}
    bool GetGORespawnTime(uint64){return false;} bool IsWorldMap(){return true;}
    bool IsGridLoaded(Position const&){return loaded;} bool IsGridLoaded(float,float){return loaded;}
    int GetDifficultyID(){return 0;} uint32 GetId(){return 1;}
    Map* FindMap(uint32,int){return this;}
    void RemoveFromMap(GameObject*,bool){releasedAt=data.spawnPoint.x; ++removed;}
} map;
auto sMapMgr=&map;
struct WorldSession {
    uint32 GetBattlenetAccountId() const {return 13;}
    uint32 GetAccountId() const {return 42;}
} session;
struct Player {
    bool IsInWorld(){return true;} bool IsBeingTeleported(){return false;}
    bool GetInstanceId(){return false;} bool GetActivePropertyId(){return false;}
    Map* FindMap(){return &map;} ObjectGuid GetGUID(){return {};}
    WorldSession* GetSession(){return &session;} bool HaveAtClient(GameObject*){return true;}
    struct Options {bool DistanceCheck;};
    bool CanSeeOrDetect(GameObject*,Options o){return o.DistanceCheck;}
} actor;
struct GameObjectAuthor {uint64 PlayerGuid=77;uint32 BnetAccountId=13;} author;
enum class RoleplayPhaseSpawnType {GameObject};
struct Services {
    bool HasBehavior=false; uint64 PhaseId=5;uint32 LayerMask=2;
    GameObjectAuthor GetAuthor(uint64){return author;}
    Services GetClickFacts(uint64,int){HasBehavior=clicked;return *this;}
    bool IsProtectedSpawn(uint64){return guarded;}
    Services GetSpawnContext(RoleplayPhaseSpawnType,uint64,uint32){return *this;}
} sGameObjectSettingsMgr,sGameObjectCollectionMgr,sRoleplayPhaseMgr;
namespace RpsProperty::Market { bool IsEntrance(int,uint64){return false;} }
namespace RoleplayVisibilityContext { bool CanSeeInPhaseContexts(Player&,GameObject&){return layer;} }
namespace RpsWorldDecor {
    namespace Plot { bool InCatalog(uint32 entry){return entry==70;} }
    bool CanEdit(Player&,Position const&){return true;}
    struct Placement {uint64 Serial;};
    Placement ViewForPlacement(uint64,uint32,uint64,uint32,Position const&){return {1};}
}
namespace RpsCollection {
namespace GoView { void Reveal(Player&, uint64 spawn) { assert(spawn == Guid); } }
    enum class WorldMode { Service, Personal, Denied };
    WorldMode mode=WorldMode::Service;
    WorldMode ResolveWorldMode(Player&){return mode;}
    bool CanConvert(Player&){return canConvert;}
    namespace Spawn {
        bool Bound(uint64 id){return bound && id==Guid;}
        bool Enabled(){return bridge;}
    }
    bool IsWorldThread(){return true;}
    bool CanEditPermanentGo(Player&){return staff;}
    namespace World {
        Pair FindPair(uint32,uint32,uint32){
            Pair p; p.Enabled=paired;p.Go=GoEntry;p.Decor=70;p.Version=70575;return p;
        }
        // TEMPLATE CHECKS
    }
}
// SOURCE
namespace Render {
    ObjectGuid RoomGuid(uint64){return {};}
    constexpr uint64 IdMask = (uint64(1) << 47) - 1;
    namespace Store { bool Lookup(uint64){return false;} }
    std::map<uint64, int> Visible;
    std::shared_mutex ContextLock;
    std::unordered_map<uint64, RoleplayLayer::Context> Contexts;
    std::unordered_map<uint64, std::size_t> PickViewers;
    // GO VIEW CONTEXT
    void testSharedPick() {
        uint64 const pick = (uint64(1) << 47) | Guid;
        assert(RegisterGoView(pick, {4, 3}));
        assert(RegisterGoView(pick, {4, 3}));
        assert(!RegisterGoView(pick, {4, 1}));
        assert(!RegisterGoView(pick, {5, 3}));
        UnregisterGoView(pick);
        assert(ContextFor(pick).LayerMask == 3 && ContextFor(pick).PhaseId == 4);
        UnregisterGoView(pick);
        assert(!ContextFor(pick).LayerMask && PickViewers.empty());
        assert(RegisterGoView(Guid, {4, 1}));
        assert(!RegisterGoView(Guid, {4, 1})); // Real edits stay exclusive.
        UnregisterGoView(Guid);
        assert(!ContextFor(Guid).LayerMask && PickViewers.empty());
    }
}
struct MeshObject {
    bool wmo;
    static MeshObject* CreateMeshObject(Map*,Position const&,QuaternionData const&,float,int file,
        bool isWmo,ObjectGuid,int,Position const*) {
        assert(file==File);
        return new MeshObject{isWmo};
    }
};
bool preview(RpsWorldDecor::Store::Record const& row, bool expectedWmo) {
    GameObject& source=object;
    Position world;
    struct {Position Local;} plot;
    Map* map=&::map;
    // PREVIEW
    return mesh && mesh->wmo==expectedWmo;
}
namespace RpsCollection::GoWrite {
    struct Recorder {
        std::string sql;
        void Append(char const* statement) {sql+=statement;}
        template<class... Args> void PAppend(Trinity::FormatString<Args...> statement, Args&&... args) {
            sql+=Trinity::StringFormat(statement,std::forward<Args>(args)...);
        }
    };
    using WorldDatabaseTransaction=Recorder*;
    // WRITE SQL
}
int main() {
    Render::testSharedPick();
    using namespace RpsCollection;
    namespace Models=RpsWorldDecor::Models;
    RpsWorldDecor::Store::Record r;
    std::string error;
    auto resolve=[&]{return GoSource::Resolve(actor,Guid,r,error,false);};
    auto importGo=[&](uint32 entry=0){return GoSource::ResolveImport(actor,Guid,r,error,entry);};
    assert(!GoLock::Grouped(Guid).has_value());
    GoLock::BindGroupCheck([](uint64){return !grouped;});
    assert(!GoLock::Grouped(Guid).has_value()); // Membership cannot be inferred from availability.
    GoLock::BindGroupCheck([](uint64){return !grouped;}, [](uint64 spawn) -> std::optional<bool> {
        return spawn == Guid ? std::optional<bool>{grouped} : std::nullopt;
    });
    assert(GoLock::Grouped(Guid) == false && !GoLock::Grouped(0).has_value());
    grouped = true;
    assert(GoLock::Grouped(Guid) == true && !GoLock::Standalone(Guid));
    grouped = false;
    assert(!importGo()); // The conversion must reserve the source first.
    auto reservedMember=[&]{return GoSource::ResolveImport(actor,Guid,r,error,0,true);};
    assert(!reservedMember());
    assert(GoLock::Acquire(Guid));
    grouped=true;
    assert(!importGo() && !resolve() && reservedMember());
    author.PlayerGuid=76;assert(!reservedMember());author.PlayerGuid=77;
    scripted=true;assert(!reservedMember());scripted=false;
    grouped=false;
    assert(importGo() && r.Entry==Models::FileBase+File && r.Service);
    assert(!importGo(70));
    bridge=false;assert(!importGo());bridge=true;
    canConvert=false;assert(!importGo());canConvert=true;
    paired=true;assert(importGo() && r.Entry==70 && r.GameObjectPairVersion==70575);
    bound=true;assert(!importGo());
    r.Id=18938;r.Revision=4;
    assert(importGo(75) && r.Entry==75 && r.Id==18938 && r.Revision==4); // Exact source beats a different approved pair.
    assert(importGo(Models::FileBase+File) && r.Entry==Models::FileBase+File);
    assert(!importGo(Models::FileBase+File+1));
    ++visual.ModelFileDataID;assert(!importGo(75));--visual.ModelFileDataID;
    assert(!importGo(76));
    mode=WorldMode::Personal;staff=false;models=false;
    assert(importGo(75) && !r.Service && r.Entry==75 && r.GameObjectEntry==GoEntry);
    assert(!importGo(Models::FileBase+File));
    mode=WorldMode::Denied;assert(!importGo(75));
    mode=WorldMode::Personal;bound=false;assert(!importGo());
    mode=WorldMode::Service;staff=true;paired=false;
    models=false; assert(!resolve());
    paired=true; assert(resolve() && r.Entry==70 && r.GameObjectPairVersion==70575);
    models=true; assert(resolve() && r.Entry==70); paired=false;
    assert(resolve() && r.Entry==Models::FileBase+File && r.Service && !r.GameObjectPairVersion);
    assert(r.GameObjectEntry==GoEntry && r.Owner==77 && r.Scale==1 && r.X==3);
    for (auto flag:{&staff,&grouped,&quest,&scripted,&guarded,&clicked,&layer,&addon,&info.IsEmptyForWorldSettings}) {
        *flag=!*flag; assert(!resolve() && !error.empty()); assert(!importGo() && !error.empty()); *flag=!*flag;
    }
    for (uint32 kind:{0u,7u,10u,35u,43u}) {info.type=kind;assert(!resolve());} info.type=5;
    author.PlayerGuid=76;assert(!resolve() && !importGo());author.PlayerGuid=77;
    author.BnetAccountId=14;assert(!resolve() && !importGo());author.BnetAccountId=13;
    info.ScriptId=1;assert(!resolve());info.ScriptId=0;
    sGameObjectDisplayInfoStore.ObjectEffectPackageID=1;assert(!resolve());sGameObjectDisplayInfoStore.ObjectEffectPackageID=0;
    ++visual.ModelFileDataID;assert(!resolve());--visual.ModelFileDataID;
    assert(preview(r,false));
    visual.ModelType=HOUSING_DECOR_MODEL_TYPE_WMO;
    assert(!resolve() && !importGo() && !preview(r,true)); // Same file but wrong GO type.
    info.type=GAMEOBJECT_TYPE_PHASEABLE_MO;
    info.IsEmptyForWorldSettings=false;
    info.name="world/test.wmo";
    assert(!resolve() && !importGo()); // SpawnMap 0 is an actual map.
    info.raw.data[0]=uint32(-1);
    assert(resolve() && importGo() && r.Entry==Models::FileBase+File && preview(r,true));
    info.raw.data[2]=1;assert(!resolve() && !importGo());info.raw.data[2]=0;
    scripted=true;assert(!resolve() && !importGo());scripted=false;
    clicked=true;assert(!resolve() && !importGo());clicked=false;
    grouped=true;assert(!importGo() && reservedMember());grouped=false;
    bound=true;assert(importGo(Models::FileBase+File) && preview(r,true));
    ++visual.ModelFileDataID;
    assert(!importGo(Models::FileBase+File) && !resolve() && !preview(r,true));
    --visual.ModelFileDataID;
    visual.ModelType=HOUSING_DECOR_MODEL_TYPE_M2;
    assert(!importGo(Models::FileBase+File) && !resolve() && !preview(r,false));
    bound=false;
    info.type=GAMEOBJECT_TYPE_GENERIC;
    info.name="world/test.m2";
    info.IsEmptyForWorldSettings=true;
    info.raw.data[0]=0;
    for (int kind:{0,3}) {
        visual.ModelType=kind;
        assert(!resolve() && !importGo() && !preview(r,false));
    }
    visual.ModelType=HOUSING_DECOR_MODEL_TYPE_M2;
    auto duplicate=map.instances.emplace(Guid,&object);assert(!resolve() && !importGo());map.instances.erase(duplicate);
    assert(resolve());
    auto next=r;next.X=7;next.Scale=2;next.RotZ=1;next.RotW=0;
    GoWrite::Edit edit{Guid,r.GameObjectEntry,91,r,next,0,3.1415927f,data.size};
    GoWrite::Recorder tx;
    GoWrite::Append(&tx,edit);
    auto verify=GoWrite::Verification(edit);
    assert(tx.sql.find("WHERE guid=50004903 AND id=9062234 AND map=1")!=std::string::npos);
    assert(tx.sql.find("UPDATE gameobject_extra_data SET size=2 WHERE guid=50004903")!=std::string::npos);
    assert(verify.find("spawnId=50004903 AND goEntry=9062234")!=std::string::npos);
    assert((tx.sql+verify).find(std::to_string(r.Entry))==std::string::npos);
    duplicate=map.instances.emplace(Guid,&object);
    assert(!GoSource::ApplyCommitted(Guid,GoEntry,r,next) && !removed && data.spawnPoint.x==3);
    map.instances.erase(duplicate);
    assert(GoSource::ApplyCommitted(Guid,GoEntry,r,next));
    assert(removed==1 && releasedAt==3 && reloaded==1 && !indexed && data.spawnPoint.x==7 && data.size==2 && data.rotation.z==1);
    assert(!GoSource::ApplyCommitted(Guid,GoEntry,r,next)); // Stale source.
    loaded=false;
    assert(GoSource::ApplyCommitted(Guid,GoEntry,next,r));
    assert(removed==2 && releasedAt==7 && reloaded==1 && !indexed && data.spawnPoint.x==3 && data.size==1);
    GoLock::Release(Guid);
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20 and ASan/UBSan")
class GoSourceTest(unittest.TestCase):
    def test_staff_visual_and_spawn_refresh(self):
        source = (RP / "RoleplayCollectionGoSource.cpp").read_text(encoding="utf-8")
        view = (RP / "RoleplayCollectionGoView.cpp").read_text(encoding="utf-8")
        preview = view[view.index("auto const* model ="):view.index("if (!mesh || !Render::RegisterGoView")]
        pairs = (RP / "RoleplayCollectionPairs.cpp").read_text(encoding="utf-8")
        checks = pairs[pairs.index("bool Inert("):pairs.index("\n    }\n\n    bool LoadPairs")]
        checks += pairs[pairs.index("uint32 InertModelFile("):pairs.index("static Pair Resolve(")]
        writer = (RP / "RoleplayCollectionGoWrite.cpp").read_text(encoding="utf-8")
        sql = writer.split("// BEGIN GO WRITE SQL", 1)[1].split("// END GO WRITE SQL", 1)[0]
        probe = PROBE.replace("// TEMPLATE CHECKS", checks).replace(
            "// SOURCE", source[source.index("namespace RpsCollection::GoSource"):]).replace("// WRITE SQL", sql)
        probe = probe.replace("// PREVIEW", preview)
        render = (RP / "RoleplayWorldDecorRender.cpp").read_text(encoding="utf-8")
        probe = probe.replace("// GO VIEW CONTEXT", render[render.index("RoleplayLayer::Context ContextFor("):render.index("bool VisibleTo(")])
        includes = (RP, SRC / "server/database/Database", SRC / "common", SRC / "common/Utilities",
                    SRC.parent / "dep/fmt/include")
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            (root / "GameObjectData.h").touch()
            (root / "probe.cpp").write_text(probe, encoding="utf-8")
            subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-DFMT_HEADER_ONLY",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-no-pie", "-I.",
                            *(f"-I{path}" for path in includes), "probe.cpp", RP / "RoleplayCollectionGoLock.cpp",
                            "-o", "probe"], cwd=root, check=True)
            subprocess.run([root / "probe"], cwd=root, check=True)


if __name__ == "__main__":
    unittest.main()
