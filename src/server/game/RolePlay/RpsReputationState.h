#ifndef RPS_REPUTATION_STATE_H
#define RPS_REPUTATION_STATE_H

#include "RpsReputationPolicy.h"
#include <string_view>

namespace RpsReputation
{
struct Command
{
    std::string op, requestId, name, org, reason, title, story, role;
    uint64 target = 0, expires = 0;
    uint32 revision = 0, catalogRevision = 0, before = 0;
    int scope = 0, rating = 0, knowledge = 0, delta = 0, masked = 0;

    bool Write() const { return op != "self" && op != "inspect" && op != "case" && op != "history"; }
    bool Staff() const { return op != "self" && op != "inspect"; }
    TC_GAME_API std::string Signature(uint64 actor) const;
};

TC_GAME_API bool DecodeCommand(std::string_view input, Command& command);
TC_GAME_API std::string EncodeState(Profile const& profile);
TC_GAME_API bool DecodeState(std::string_view input, Profile& profile);
TC_GAME_API std::string ApplyChange(Command const& command, Catalog const& catalog, Profile& target,
    bool hasSecretAccess, uint64 now, std::string& summary);
}
#endif
