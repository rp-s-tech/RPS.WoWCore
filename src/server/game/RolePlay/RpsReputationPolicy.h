#ifndef RPS_REPUTATION_POLICY_H
#define RPS_REPUTATION_POLICY_H

#include "Define.h"
#include <map>
#include <string>
#include <vector>

namespace RpsReputation
{
struct Role
{
    std::string id, name;
    int rankId = -1;
    uint64 rankInstance = 0, since = 0;
    bool manualOnly = false; // This appointment contributes no automatic knowledge to its holder.
    uint64 knowledgeSince = 0; // Publication that lifted manualOnly, independent of the target's tenure.
};

struct Organization
{
    std::string id, name, parent;
    bool secret = false; // includes inherited secrecy
    int base = 0;
    uint64 guildId = 0, guildInstance = 0, since = 0;
    std::map<std::string, Role> roles;
};

struct Rule
{
    std::string id, from, to, who, whom;
    int wait = 0, known = 0, clock = 0, targetClock = 0, level = 0, base = 0;
    bool enabled = true, credit = false;
    uint64 since = 0;
};

struct Catalog
{
    uint32 revision = 0;
    std::map<std::string, Organization> nodes;
    std::vector<Rule> rules;
};

struct Service
{
    uint64 guildId = 0, guildInstance = 0, rankInstance = 0;
    int rankId = -1;
    uint64 joinedAt = 0, rankSince = 0, leftAt = 0;
    uint64 membershipId = 0;
};

struct Standing
{
    std::string role, title, story;
    uint64 joinedAt = 0, roleSince = 0;
    bool former = false, hasStatus = false;
    int scope = 0, manual = 0, game = 0, knowledge = 0;
    uint64 expires = 0, manualExpires = 0, knowledgeExpires = 0;
    uint64 boundGuildInstance = 0, boundJoinedAt = 0;
    uint64 boundMembershipId = 0;
};

struct Profile
{
    uint64 guid = 0;
    uint32 revision = 0;
    std::map<std::string, Standing> entries;
    std::vector<Service> service;
    bool masked = false;
    uint64 maskExpires = 0;
};

struct Row
{
    std::string org, orgName, title, story, roleName, source;
    int scope = 0, rating = 0, automatic = 0;
    bool member = false, former = false;
    uint64 expires = 0;
};

enum class View { Self, Inspect, Staff, SecretStaff };

TC_GAME_API std::vector<Row> Evaluate(Catalog const& catalog, Profile const& viewer, Profile const& target, View view, uint64 now);
TC_GAME_API bool LongerThanMonth(uint64 joinedAt, uint64 leftAt);
TC_GAME_API bool HasCurrentStatus(Standing const& entry, Organization const& org, Profile const& target, uint64 now);
}
#endif
