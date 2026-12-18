#ifndef RPS_BARBER_SHOP_H
#define RPS_BARBER_SHOP_H

#include "Define.h"
#include <span>

class Pet;

namespace RpsBarberShop
{
    // Enum.ChrModelFeatureFlags, matching standard barber chairs.
    constexpr uint32 Players = 64, Forms = 2, Summons = 1;

    constexpr uint32 Features(uint32 requested)
    {
        constexpr uint32 extras = Forms | Summons;
        return Players | (requested ? requested & extras : extras);
    }

    struct SummonDisplay
    {
        uint32 Model, Option, Choice, RelatedOption, RelatedChoice, Display;
    };

    std::span<SummonDisplay const> GetSummonDisplays(uint32 creatureId);
    void ApplySummonDisplay(Pet& pet, uint32 editedModel = 0);

    template<class GetChoice>
    uint32 ResolveSummonDisplay(std::span<SummonDisplay const> displays, uint32 editedModel, GetChoice getChoice)
    {
        uint32 selected = 0;
        for (SummonDisplay const& row : displays)
        {
            if ((editedModel && row.Model != editedModel) || getChoice(row.Option) != row.Choice)
                continue;
            // Some colors have separate display IDs with and without flames.
            if (row.RelatedChoice && getChoice(row.RelatedOption) != row.RelatedChoice)
                continue;
            if (selected && selected != row.Display)
                return 0;
            selected = row.Display;
        }
        return selected;
    }
}

#endif
