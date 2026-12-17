#ifndef RPS_REPUTATION_MGR_H
#define RPS_REPUTATION_MGR_H

#include "Define.h"
#include <functional>
#include <string>
#include <unordered_set>

class Player;

namespace RpsReputation
{
enum class Scope { Factions, Guild, All, Character };
using Reply = std::function<void(std::string)>;
struct Changes
{
    bool all = false;
    std::unordered_set<uint64> characters;
};
TC_GAME_API Changes PollChanges();
TC_GAME_API uint64 Reload(Scope scope, uint64 id, uint32 issuerAccount);
TC_GAME_API void Request(Player* actor, std::string json, Reply callback);
TC_GAME_API void Update();
}
#endif
