#include "RoleplayCollectionStaffPair.h"
#include "DB2Stores.h"
#include "GameObjectData.h"
#include "HousingDefines.h"
#include "HousingMgr.h"
#include "ObjectMgr.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionPairs.h"
#include "RoleplayWorldModels.h"
#include <algorithm>
#include <utility>
#include <vector>

namespace RpsCollection::World
{
    namespace
    {
        namespace Models = RpsWorldDecor::Models;
        using Candidate = std::pair<uint32, uint32>; // file, template entry

        // Index only the startup display associations. Script bindings can
        // change, so eligibility and uniqueness must be checked on every use.
        std::vector<Candidate> IndexTemplates()
        {
            std::vector<Candidate> index;
            for (auto const& [entry, object] : sObjectMgr->GetGameObjectTemplates())
            {
                if (entry < 9000000 || entry >= 9380000
                    || (object.type != GAMEOBJECT_TYPE_GENERIC && object.type != GAMEOBJECT_TYPE_PHASEABLE_MO))
                    continue;
                auto const* display = sGameObjectDisplayInfoStore.LookupEntry(object.displayId);
                if (display && StaffPairVersion(uint32(display->FileDataID)))
                    index.emplace_back(uint32(display->FileDataID), entry);
            }
            std::ranges::sort(index);
            return index;
        }
    }

    Pair FindStaffPair(uint32 decor, uint32 go, uint32 version)
    {
        if (!IsWorldThread() || !decor)
            return {};
        auto const* model = Models::Lookup(decor);
        if (!model || model->ID != decor
            || (model->ModelType != HOUSING_DECOR_MODEL_TYPE_M2 && model->ModelType != HOUSING_DECOR_MODEL_TYPE_WMO)
            || (model->InitialScale != 0 && model->InitialScale != 1)
            || std::ranges::any_of(model->InitialRotation, [](float angle) { return angle != 0; }))
            return {};

        uint32 const file = uint32(model->ModelFileDataID);
        uint32 const pin = StaffPairVersion(file);
        if (!pin || (version && version != pin) || (Models::IsReserved(decor) && decor != Models::FileBase + file))
            return {};

        static auto const templates = IndexTemplates();
        uint32 match = 0;
        for (auto const& candidate : std::ranges::equal_range(templates, file, {}, &Candidate::first))
        {
            auto const* object = sObjectMgr->GetGameObjectTemplate(candidate.second);
            if (!object || object->entry != candidate.second
                || (object->type == GAMEOBJECT_TYPE_PHASEABLE_MO) != (model->ModelType == HOUSING_DECOR_MODEL_TYPE_WMO)
                || InertModelFile(*object) != file)
                continue;
            if (match)
                return {};
            match = candidate.second;
        }
        if (!match || (go && go != match))
            return {};

        // The projection carries no interaction or behavior from the retail
        // HouseDecor GameObjectID. The caller checks Staff rights and map hooks.
        return {pin, match, decor, file, file, file, true, true, true, true, true};
    }
}
