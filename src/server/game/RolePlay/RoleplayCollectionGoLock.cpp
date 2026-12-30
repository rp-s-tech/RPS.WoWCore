#include "RoleplayCollectionGoLock.h"
#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <unordered_set>

namespace RpsCollection::GoLock
{
    namespace
    {
        std::shared_mutex Mutex;
        std::unordered_set<uint64> Reserved;
        std::atomic<GroupCheck> Check = nullptr;
        std::atomic<GroupProbe> Probe = nullptr;
    }

    bool Acquire(uint64 spawn)
    {
        if (!spawn)
            return false;
        std::unique_lock lock(Mutex);
        return Reserved.insert(spawn).second;
    }

    bool Busy(uint64 spawn)
    {
        if (!spawn)
            return false;
        std::shared_lock lock(Mutex);
        return Reserved.contains(spawn);
    }

    void Release(uint64 spawn)
    {
        if (!spawn)
            return;
        std::unique_lock lock(Mutex);
        Reserved.erase(spawn);
    }

    void BindGroupCheck(GroupCheck check, GroupProbe probe)
    {
        Check.store(check);
        Probe.store(probe);
    }

    std::optional<bool> Grouped(uint64 spawn)
    {
        GroupProbe const probe = Probe.load();
        return spawn && probe ? probe(spawn) : std::nullopt;
    }

    bool Standalone(uint64 spawn)
    {
        // GobGroup also checks Busy while holding its mutex. Never nest our
        // lock around the callback in the opposite order.
        GroupCheck const check = Check.load();
        return spawn && check && check(spawn);
    }
}
