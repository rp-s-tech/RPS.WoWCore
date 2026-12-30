#include "RoleplayWorldModels.h"
#include "Config.h"
#include "DB2Stores.h"
#include "GameObjectData.h"
#include "HotfixPackets.h"
#include "HousingDefines.h"
#include "HousingMgr.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "RoleplayCollectionMode.h"
#include "WorldSession.h"
#include <algorithm>
#include <boost/crc.hpp>
#include <charconv>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>

namespace RpsWorldDecor::Models
{
    namespace
    {
        // Keep the client index compact even with 9,500,000+ custom displays.
        // Neither the native records nor the exterior copies use this range.
        constexpr uint32 ClientBase = 65536;
        constexpr uint32 StandardCount = 200000;
        constexpr uint32 CustomBase = 9500000;
        constexpr uint32 CustomCount = 100000;
        constexpr int32 PushBase = 0x30000000;

        constexpr uint32 Alias(uint32 display)
        {
            if (display && display < StandardCount)
                return ClientBase + display;
            if (display >= CustomBase && display < CustomBase + CustomCount)
                return ClientBase + StandardCount + display - CustomBase;
            return 0;
        }

        bool ValidPath(std::string_view path)
        {
            return path.size() <= 200 && (path.ends_with(".wmo") || path.ends_with(".m2"))
                && std::ranges::all_of(path, [](unsigned char ch) { return ch >= 32 && ch < 127 && ch != '|' && ch != ';'; });
        }

        using Paths = std::unordered_map<uint32, std::string>;

        // The listfile only supplies names and extensions. An unrelated file in
        // it cannot create a model without a live GO template and a live display.
        Paths ReadPaths(std::string const& filename)
        {
            Paths paths;
            if (filename.empty())
                return paths;
            std::ifstream input(filename);
            std::string line;
            uint32 previous = 0;
            while (std::getline(input, line))
            {
                if (line.ends_with('\r'))
                    line.pop_back();
                uint32 file = 0;
                auto const [end, error] = std::from_chars(line.data(), line.data() + line.size(), file);
                if (error != std::errc{} || file <= previous || file >= FileBase || end == line.data() + line.size()
                    || *end != ';' || !ValidPath(end + 1) || line.find('\0') != std::string::npos)
                {
                    TC_LOG_ERROR("housing", "RPS world models: invalid path index at line {}, falling back to GO paths", paths.size() + 1);
                    return {};
                }
                paths.emplace(file, end + 1);
                previous = file;
            }
            if (!input.eof() || paths.empty())
            {
                TC_LOG_ERROR("housing", "RPS world models: path index unreadable or empty, falling back to GO paths");
                return {};
            }
            return paths;
        }

        // M2 uses the client's 3D preview. Only borrow an image for an
        // identical WMO from the same retail sources as the world catalog.
        std::unordered_map<uint32, int32> WmoThumbnails()
        {
            constexpr int32 Exterior = 0x01, Interior = 0x02, Deprecated = 0x40;
            std::unordered_map<uint32, int32> thumbnails;
            for (HouseDecorEntry const* entry : sHouseDecorStore)
            {
                if (!entry->ID || entry->ModelType != HOUSING_DECOR_MODEL_TYPE_WMO
                    || entry->ModelFileDataID <= 0 || entry->ThumbnailFileDataID <= 0
                    || !(entry->Flags & (Exterior | Interior)) || (entry->Flags & Deprecated)
                    || entry->Type < HOUSING_DECOR_TYPE_FLOOR || entry->Type > HOUSING_DECOR_TYPE_FLOORING)
                    continue;

                auto const* data = sHousingMgr.GetHouseDecorData(entry->ID);
                if (!data || data->Name.empty() || data->Name.find("DNT") != std::string::npos
                    || data->Name.find("DO NOT USE") != std::string::npos || data->Name.find("DEPRECATED") != std::string::npos
                    || data->Name.find("UNUSED") != std::string::npos || data->Name.find("AUTOGEN") != std::string::npos
                    || data->Name == "Test Decor")
                    continue;

                auto [it, inserted] = thumbnails.try_emplace(uint32(entry->ModelFileDataID), int32(entry->ThumbnailFileDataID));
                if (!inserted && it->second != entry->ThumbnailFileDataID)
                    it->second = 0; // Keep conflicts ambiguous regardless of record order.
            }
            return thumbnails;
        }

        struct Model
        {
            HouseDecorData Visual;
            HouseDecorEntry Record{};
        };

        // One immutable DB2 snapshot. Calling CommitRecord per model would
        // copy the entire sparse index tens of thousands of times.
        class ModelTable final : public DB2Storage<HouseDecorEntry>
        {
        public:
            ModelTable() : DB2Storage<HouseDecorEntry>(sHouseDecorStore.GetFileName().c_str(), sHouseDecorStore.GetLoadInfo())
            {
                _tableHash = sHouseDecorStore.GetTableHash();
                _layoutHash = sHouseDecorStore.GetLayoutHash();
                _fieldCount = sHouseDecorStore.GetFieldCount();
            }

            void Publish(std::vector<Model>& models)
            {
                _indexTableSize = ClientBase + StandardCount + CustomCount;
                _indexTable = new char*[_indexTableSize]();
                _minId = ClientBase;
                for (auto& model : models)
                {
                    // Names and records belong to the immutable vector.
                    model.Record.Name.Str.fill(model.Visual.Name.c_str());
                    _indexTable[model.Record.ID] = reinterpret_cast<char*>(&model.Record);
                }
                CommitSnapshot();
            }
        };

        struct Registry
        {
            bool Offer = false;
            std::vector<Model> Rows;
            std::unordered_map<uint32, Model const*> ByEntry;
            std::unordered_map<uint32, uint32> ByClient;
            ModelTable Table;
        };

        std::unique_ptr<Registry const> Catalog;
    }

    void Initialize(std::set<std::pair<uint32, uint32>> const& reserved, std::set<int32> const& orders)
    {
        if (Catalog || !RpsCollection::Enabled())
            return;

        auto index = std::make_unique<Registry>();
        index->Offer = RpsCollection::LibraryEnabled()
            && sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.StaffModels", false, true);
        auto const filename = sConfigMgr->GetStringDefault("Roleplay.ServerCollection.StaffModelPaths", "", true);
        Paths paths = ReadPaths(filename);
        std::unordered_map<uint32, uint32> displays;
        for (auto const& [entry, object] : sObjectMgr->GetGameObjectTemplates())
        {
            auto const* display = sGameObjectDisplayInfoStore.LookupEntry(object.displayId);
            if (!display || display->FileDataID <= 0 || uint32(display->FileDataID) >= FileBase || !Alias(display->ID))
                continue;
            uint32 file = display->FileDataID;
            auto [it, inserted] = displays.try_emplace(file, display->ID);
            if (!inserted)
                it->second = std::min(it->second, uint32(display->ID));
            if (entry >= 9000000 && entry < 9380000 && ValidPath(object.name))
                paths.try_emplace(file, object.name);
        }

        auto const thumbnails = WmoThumbnails();
        uint32 const hash = sHouseDecorStore.GetTableHash();
        index->Rows.reserve(displays.size());
        for (auto const& [file, display] : displays)
        {
            auto path = paths.find(file);
            if (path == paths.end())
                continue;
            uint32 const id = Alias(display);
            uint32 const entry = FileBase + file;
            if (sHouseDecorStore.HasRecord(id) || reserved.contains({hash, id}) || orders.contains(int32(id))
                || sHouseDecorStore.HasRecord(entry) || reserved.contains({hash, entry})
                || sDB2Manager.GetHotfixData().contains(PushBase + int32(id)))
            {
                TC_LOG_ERROR("housing", "RPS world models: reserved key for file {} client id {}, skipping", file, id);
                continue;
            }
            auto& model = index->Rows.emplace_back();
            auto& row = model.Record;
            auto& data = model.Visual;
            data.Name = std::move(path->second);
            data.ID = entry;
            row.ID = id;
            row.OrderIndex = data.OrderIndex = int32(id);
            row.Flags = data.Flags = 1 | HOUSE_DECOR_FLAG_LICENSED; // exterior, only when offered
            row.ModelFileDataID = data.ModelFileDataID = int32(file);
            row.Type = data.Type = HOUSING_DECOR_TYPE_FLOOR;
            row.ModelType = data.ModelType = data.Name.ends_with(".wmo") ? HOUSING_DECOR_MODEL_TYPE_WMO : HOUSING_DECOR_MODEL_TYPE_M2;
            if (row.ModelType == HOUSING_DECOR_MODEL_TYPE_WMO)
                if (auto it = thumbnails.find(file); it != thumbnails.end())
                    row.ThumbnailFileDataID = data.ThumbnailFileDataID = it->second;
            row.WeightCost = data.WeightCost = 1;
            row.InitialScale = data.InitialScale = 1.0f;
            row.Size = data.Size = 2;
            // No GO behaviour, retail item, grant, XP, dye channel or pair.
        }
        std::ranges::sort(index->Rows, {}, [](Model const& model) -> std::string_view { return model.Visual.Name; });
        for (auto const& row : index->Rows)
        {
            index->ByEntry.emplace(row.Visual.ID, &row);
            index->ByClient.emplace(row.Record.ID, row.Visual.ID);
        }
        index->Table.Publish(index->Rows);
        TC_LOG_INFO("housing", "RPS world models: {} of {} GO files, staff search {}", index->Rows.size(), displays.size(), index->Offer);
        Catalog = std::move(index);
    }

    bool Enabled() { return Catalog && Catalog->Offer && !Catalog->Rows.empty(); }

    bool IsModel(uint32 entry) { return Catalog && IsReserved(entry) && Catalog->ByEntry.contains(entry); }

    HouseDecorData const* Lookup(uint32 entry)
    {
        if (!IsReserved(entry))
            return sHousingMgr.GetHouseDecorData(entry);
        return IsModel(entry) ? &Catalog->ByEntry.at(entry)->Visual : nullptr;
    }

    uint32 ClientId(uint32 entry)
    {
        return IsModel(entry) ? Catalog->ByEntry.at(entry)->Record.ID : 0;
    }

    uint32 OriginalId(uint32 client)
    {
        if (Catalog && client >= ClientBase)
            if (auto it = Catalog->ByClient.find(client); it != Catalog->ByClient.end())
                return it->second;
        return 0;
    }

    DB2StorageBase const* Storage(uint32 tableHash, uint32 client)
    {
        if (Catalog && tableHash == Catalog->Table.GetTableHash() && Catalog->Table.HasRecord(client))
            return &Catalog->Table;
        return nullptr;
    }

    Results Search(std::string_view text)
    {
        Results results;
        if (!Enabled() || text.size() < 3 || text.size() > 100)
            return results;
        for (auto const& model : Catalog->Rows)
            if (model.Visual.Name.find(text) != std::string::npos)
            {
                if (results.Total++ < Limit)
                    results.Entries.push_back(model.Visual.ID);
            }
        return results;
    }

    void Send(WorldSession& client, std::span<uint32 const> entries)
    {
        // Only the requesting session receives these rows. HOTFIX_MESSAGE
        // shares the HotfixConnect wire layout on this client build.
        while (!entries.empty())
        {
            WorldPackets::Hotfix::HotfixConnect packet;
            auto batch = entries.first(std::min<size_t>(entries.size(), 128));
            entries = entries.subspan(batch.size());
            for (uint32 entry : batch)
            {
                auto id = ClientId(entry);
                if (!id)
                    continue;
                auto& hotfix = packet.Hotfixes.emplace_back();
                hotfix.Record.TableHash = Catalog->Table.GetTableHash();
                hotfix.Record.RecordID = int32(id);
                hotfix.Record.ID.PushID = PushBase + int32(id);
                hotfix.Record.HotfixStatus = DB2Manager::HotfixRecord::Status::Valid;
                size_t const start = packet.HotfixContent.size();
                Catalog->Table.WriteRecord(id, client.GetSessionDbcLocale(), packet.HotfixContent);
                hotfix.Size = uint32(packet.HotfixContent.size() - start);
                // A renamed path or corrected flag must invalidate the client's
                // cached push without changing the persistent placement key.
                boost::crc_32_type checksum;
                checksum.process_bytes(packet.HotfixContent.data() + start, hotfix.Size);
                hotfix.Record.ID.UniqueID = checksum.checksum();
            }
            if (!packet.Hotfixes.empty())
            {
                WorldPacket message = *packet.Write();
                message.SetOpcode(SMSG_HOTFIX_MESSAGE);
                client.SendPacket(&message, true);
            }
        }
    }
}
