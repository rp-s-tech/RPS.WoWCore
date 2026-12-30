#ifndef RPS_COLLECTION_HOME_ACCESS_H
#define RPS_COLLECTION_HOME_ACCESS_H

#include <string>

class Player;

namespace RpsCollection
{
    struct Scope;

    namespace HomeAccess
    {
        // WORLD only. Resolve the current admission again for every edit.
        bool Resolve(Player& player, Scope& location, std::string& error);
    }
}

#endif
