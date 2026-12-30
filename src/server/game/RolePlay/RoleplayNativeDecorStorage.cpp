#include "RoleplayNativeDecorStorage.h"
#include "NativeDecorCatalog.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include <utf8.h>
#include <utility>

namespace RpsCollection::NativeDyes
{
    namespace
    {
        std::string Hex(std::string const& value)
        {
            constexpr char digits[] = "0123456789ABCDEF";
            std::string result;
            result.reserve(value.size() * 2);
            for (unsigned char byte : value)
            {
                result += digits[byte >> 4];
                result += digits[byte & 15];
            }
            return result;
        }
    }

    bool Requested()
    {
        static bool const configured = sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.NativeDyes", false, true);
        return configured;
    }

    bool Ready() { return NativeDecorCatalog::Current() == NativeDecorCatalog::Schema::Installed; }
    bool Usable()
    {
        return Ready() || (!Requested() && NativeDecorCatalog::Current() == NativeDecorCatalog::Schema::Absent);
    }

    bool Enabled() { return Requested() && Ready(); }

    bool Load(Scope scope, Stock& stock, PreparedQueryResult const& catalog)
    {
        // Legacy servers with neither table nor opt-in keep the original
        // four-column projection. Extended results always include a sentinel.
        if (!scope.Id || !stock.Empty())
            return false;
        if (NativeDecorCatalog::Current() == NativeDecorCatalog::Schema::Absent && !Requested())
            return !catalog || catalog->GetFieldCount() == 4;
        if (Ready() && catalog && catalog->GetFieldCount() == 8 && catalog->GetRowCount())
            return true;
        TC_LOG_ERROR("housing", "Native decor stock unavailable for scope {} id {}. Check the Characters variant migration and catalog query",
            uint32(scope.Property), scope.Id);
        return false;
    }

    bool LoadRow(Stock& stock, Field const* fields)
    {
        if (!fields || fields[4].IsNull())
            return false;
        uint64 const slot = fields[4].GetUInt64();
        if (fields[0].IsNull())
            return !slot && fields[1].IsNull() && fields[2].IsNull() && fields[3].IsNull()
                && fields[5].IsNull() && fields[6].IsNull() && fields[7].IsNull();
        if (slot >= Stock::SlotLimit || !fields[1].IsNull() || fields[2].IsNull() || fields[3].IsNull()
            || fields[5].IsNull() || fields[6].IsNull() || fields[7].IsNull())
            return false;
        // The byte-preserving stock must still fit a placed decor's VARCHAR(128).
        std::string source = fields[3].GetString();
        if (!utf8::is_valid(source) || utf8::unchecked::distance(source.begin(), source.end()) > 128)
            return false;
        return stock.Put(fields[0].GetUInt32(), uint32(slot), { fields[2].GetUInt8(), std::move(source),
            { fields[5].GetUInt32(), fields[6].GetUInt32(), fields[7].GetUInt32() } });
    }

    void Save(CharacterDatabaseTransaction const& tx, Scope scope, Stock const& stock, uint32 entry)
    {
        if (!tx || !Ready() || !scope.Id)
            return;
        tx->RequireSession();
        uint32 const kind = uint32(scope.Property);
        if (entry)
            tx->PAppend("DELETE FROM rps_native_decor_stock WHERE scopeType={} AND scopeId={} AND houseDecorId={}",
                kind, scope.Id, entry);
        else
            tx->PAppend("DELETE FROM rps_native_decor_stock WHERE scopeType={} AND scopeId={}", kind, scope.Id);

        auto append = [&](uint32 id, Slots const& slots)
        {
            for (auto const& [slot, copy] : slots)
                tx->PAppend("INSERT INTO rps_native_decor_stock(scopeType,scopeId,houseDecorId,slotIndex,"
                    "sourceType,sourceValue,dyeSlot0,dyeSlot1,dyeSlot2) VALUES ({},{},{},{},{},X'{}',{},{},{})",
                    kind, scope.Id, id, slot, uint32(copy.SourceType), Hex(copy.SourceValue),
                    copy.Dyes[0], copy.Dyes[1], copy.Dyes[2]);
        };
        if (entry)
            append(entry, stock.Get(entry));
        else
            for (auto const& [id, slots] : stock.All())
                append(id, slots);
    }
}
