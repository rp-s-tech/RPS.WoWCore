#ifndef RPS_ROLEPLAY_PROPERTY_GRANT_H
#define RPS_ROLEPLAY_PROPERTY_GRANT_H

#include "Define.h"
#include <string>

class ChatHandler;

namespace RpsProperty::Market
{
    bool InitializeGrants();
    void UpdateGrants();
    TC_GAME_API bool GrantTokens(ChatHandler* handler, uint64 owner, uint32 amount, std::string eventId);
}

#endif
