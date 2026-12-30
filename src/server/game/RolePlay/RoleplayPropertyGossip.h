#ifndef RPS_ROLEPLAY_PROPERTY_GOSSIP_H
#define RPS_ROLEPLAY_PROPERTY_GOSSIP_H

#include "ObjectGuid.h"

class Creature;
class Player;
struct GossipMenuItem;

namespace RpsProperty::Market
{
    struct Unit;
    struct Response;
    std::string GossipDate(uint64 timestamp);
    std::string GossipOffer(Unit const& unit);
    std::string GossipEstimate(Response const& response);
    Creature* GossipNpc(Player& player, ObjectGuid source);
    bool ShowVirtualGreeting(Player& player, Creature& npc);
    void AppendEntrance(Player& player, Creature const& npc);
    void AppendScriptedEntrance(Player& player, ObjectGuid source);
    bool SelectGossip(Player& player, ObjectGuid source, uint32 menuId, GossipMenuItem const& item, bool hasCode);
}

#endif
