#pragma once

#include "ObjectGuid.h"

#include <string>
#include <vector>

using NobleNextGameObjectTransformSavedHook = void (*)(ObjectGuid::LowType);
using NobleNextGameObjectCanEditHook = bool (*)(ObjectGuid::LowType, std::string&);
using NobleNextGameObjectDeletedHook = void (*)(ObjectGuid::LowType);
using NobleNextGameObjectGroupHook = bool (*)(ObjectGuid::LowType, std::vector<uint64>&);

inline NobleNextGameObjectTransformSavedHook NobleNextGameObjectTransformSavedCallback = nullptr;
inline NobleNextGameObjectCanEditHook NobleNextGameObjectCanEditCallback = nullptr;
inline NobleNextGameObjectDeletedHook NobleNextGameObjectDeletedCallback = nullptr;
inline NobleNextGameObjectGroupHook NobleNextGameObjectGroupCallback = nullptr;

inline void NobleNext_RegisterGameObjectTransformSavedHook(NobleNextGameObjectTransformSavedHook callback)
{
    NobleNextGameObjectTransformSavedCallback = callback;
}

inline void NobleNext_RegisterGameObjectMutationHooks(
    NobleNextGameObjectCanEditHook canEditCallback, NobleNextGameObjectDeletedHook deletedCallback,
    NobleNextGameObjectGroupHook groupCallback)
{
    NobleNextGameObjectCanEditCallback = canEditCallback;
    NobleNextGameObjectDeletedCallback = deletedCallback;
    NobleNextGameObjectGroupCallback = groupCallback;
}

inline bool NobleNext_GetGameObjectGroup(ObjectGuid::LowType spawnId, std::vector<uint64>& members)
{
    members.clear();
    return NobleNextGameObjectGroupCallback && NobleNextGameObjectGroupCallback(spawnId, members);
}

inline void NobleNext_OnGameObjectTransformSaved(ObjectGuid::LowType spawnId)
{
    if (NobleNextGameObjectTransformSavedCallback)
        NobleNextGameObjectTransformSavedCallback(spawnId);
}

inline bool NobleNext_CanGameObjectBeEdited(ObjectGuid::LowType spawnId, std::string& error)
{
    return !NobleNextGameObjectCanEditCallback
        || NobleNextGameObjectCanEditCallback(spawnId, error);
}

inline void NobleNext_OnGameObjectDeleted(ObjectGuid::LowType spawnId)
{
    if (NobleNextGameObjectDeletedCallback)
        NobleNextGameObjectDeletedCallback(spawnId);
}
