#pragma once

#include "DatabaseEnvFwd.h"
#include "HousingDefines.h"
#include "RoleplayWorldDecorDyes.h"
#include <functional>
#include <vector>

class Item;
class Player;

namespace RpsWorldDecor::Dyes
{
    // WORLD only. Never retain item pointers over an inventory flush or the
    // scene commit. Recollect and revalidate the editor after a flush.
    class Payment
    {
    public:
        HousingResult Prepare(Player& player, uint32 entry, Slots const& before,
            std::array<int32, 3> const& requested, bool service = false);
        Slots const& Colors() const { return _colors; }
        std::size_t Stacks() const { return _debits.size(); }
        bool FlushDirty(Player& player, std::function<void(bool)> done);
        bool Recheck(Player& player);
        void Charge(Player& player, CharacterDatabaseTransaction const& tx, uint64 nonce);
        void Finish(Player* current, uint64 placement, bool applied, bool confirmedRollback = true);

    private:
        bool Collect(Player& player);
        struct Debit
        {
            Item* Stack;
            uint32 Amount;
        };
        uint64 _owner = 0;
        uint32 _login = 0;
        Slots _colors{};
        Cost _cost;
        std::vector<Debit> _debits;
    };
}
