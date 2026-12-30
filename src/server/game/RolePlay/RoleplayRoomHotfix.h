#ifndef RPS_ROLEPLAY_ROOM_HOTFIX_H
#define RPS_ROLEPLAY_ROOM_HOTFIX_H

#include "DB2HotfixGenerator.h"
#include <cstring>
#include <memory>
#include <utility>

namespace RpsProperty::RoomHotfix
{
    // Called at startup after HousingMgr has built its stock catalog. The
    // snapshot owns the copy. Localized strings share the original DB2 pool.
    template<class T>
    void PublishRoomRecord(DB2Storage<T>& store, T const& row)
    {
        DB2RecordUpdate update;
        update.Id = row.ID;
        update.Result = DB2RecordLoadResult::Loaded;
        update.Data = std::make_unique<char[]>(sizeof(T));
        std::memcpy(update.Data.get(), &row, sizeof(T));
        store.CommitRecord(std::move(update));
        DB2HotfixGeneratorBase::AddClientHotfix(store.GetTableHash(), row.ID);
    }
}

#endif
