#include "RoleplayCollectionBlueprintModels.h"
#include "DB2Stores.h"
#include "HousingMgr.h"
#include "Player.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionPairs.h"
#include "RoleplayCollectionStaffPair.h"
#include "RoleplayWorldDecorRender.h"
#include "RoleplayWorldModels.h"
#include "RoleplayWorldPlotMap.h"
#include <algorithm>
#include <unordered_map>

namespace RpsCollection::Blueprint
{
    namespace
    {
        namespace Models = RpsWorldDecor::Models;
        namespace Plot = RpsWorldDecor::Plot;

        bool Available(uint32 entry, bool service)
        {
            bool const reserved = Models::IsReserved(entry);
            if (reserved)
            {
                if (!service || !Models::Enabled() || !Models::IsModel(entry) || sHouseDecorStore.HasRecord(entry))
                    return false;
            }
            else if (!Plot::InCatalog(entry))
                return false;

            // A persistent file key, a private exterior alias and a native
            // HouseDecor row must never resolve to the same client record.
            uint32 const client = Plot::ClientDecor(entry);
            if (!client || Models::IsReserved(client) || Plot::OriginalDecor(client) != entry
                || (client != entry && sHouseDecorStore.HasRecord(client)))
                return false;

            auto const* model = Models::Lookup(entry);
            return model && model->ID == entry && RpsWorldDecor::Render::Supports(entry)
                && (!reserved || (model->ModelFileDataID > 0 && uint32(model->ModelFileDataID) == entry - Models::FileBase));
        }

        bool ValidColors(Part const& part, bool service)
        {
            if (part.Dyes == RpsWorldDecor::Dyes::Slots{})
                return true;
            if (service && !RpsWorldDecor::Store::DyesEnabled())
                return false;

            // An old template may refer to a removed color or a channel
            // no longer supported by the model. Never silently strip it.
            auto const slots = sHousingMgr.GetDyeSlotsForDecor(part.Entry);
            for (size_t channel = 0; channel < part.Dyes.size(); ++channel)
            {
                if (!part.Dyes[channel])
                    continue;
                auto const* color = sDyeColorStore.LookupEntry(part.Dyes[channel]);
                if (!color || color->ItemID <= 0 || !std::ranges::any_of(slots, [channel](auto slot)
                    { return slot && slot->Channel == int32(channel); }))
                    return false;
            }
            return true;
        }
    }

    bool CheckModels(std::vector<Part> const& parts, bool service, std::string& error, std::vector<GoIssue>* issues)
    {
        error.clear();
        if (issues)
            issues->clear();
        if (!IsWorldThread() || !Validate(parts))
        {
            error = "Проверьте состав, связи и положение предметов шаблона.";
            return false;
        }

        // Resolve mutable GO bindings once per distinct entry in this check.
        // Colors and scale belong to each copy, even on a repeated model.
        std::unordered_map<uint32, bool> pairs;
        uint32 number = 0;
        for (Part const& part : parts)
        {
            ++number;
            auto [it, first] = pairs.try_emplace(part.Entry, false);
            if (first)
            {
                if (!Available(part.Entry, service))
                {
                    error = "Модель декора " + std::to_string(part.Entry) + " недоступна на участке.";
                    return false;
                }
                if (issues)
                    it->second = service
                        ? Models::Enabled() && World::FindStaffPair(part.Entry, 0, 0).Enabled
                        : World::FindPair(part.Entry, 0, 0).Enabled;
            }
            if (!ValidColors(part, service))
            {
                error = "Недоступна окраска декора " + std::to_string(part.Entry) + ".";
                return false;
            }
            bool const badScale = part.Scale < 0.1f || part.Scale > 3.f;
            if (issues && (!it->second || badScale))
                issues->push_back({ number, part.Entry, !it->second, badScale });
        }
        return true;
    }

    void SendModels(Player& player, std::vector<Part> const& parts)
    {
        if (!IsWorldThread() || parts.empty() || parts.size() > MaxParts || ResolveWorldMode(player) != WorldMode::Service)
            return;

        std::vector<uint32> entries;
        for (Part const& part : parts)
            if (Models::IsReserved(part.Entry))
                entries.push_back(part.Entry);
        std::ranges::sort(entries);
        entries.erase(std::unique(entries.begin(), entries.end()), entries.end());
        if (!entries.empty() && std::ranges::all_of(entries, [](uint32 entry) { return Available(entry, true); }))
            Models::Send(*player.GetSession(), entries);
    }
}
