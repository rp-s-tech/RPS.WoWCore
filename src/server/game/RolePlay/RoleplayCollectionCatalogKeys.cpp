#include "RoleplayCollectionCatalogKeys.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "RealmList.h"
#include "RoleplayCollectionMode.h"

namespace RpsCollection::Catalog
{
    namespace
    {
        // Housing::BindProperty rejects property 0. Its otherwise unused
        // catalog band is shared by all personal offers, across properties.
        constexpr uint64 First = (uint64(1) << 63) + 1;
        constexpr uint64 End = (uint64(1) << 63) + 100000000000ULL;
        uint64 Next = 0;
    }

    bool IsOffer(ObjectGuid guid)
    {
        // Housing/1 carries the full low word. GetCounter truncates to 40 bits.
        uint64 const id = guid.GetRawValue(0);
        return guid.GetHigh() == HighGuid::Housing && ((guid.GetRawValue(1) >> 53) & 0x1F) == 1
            && id >= First && id < End;
    }

    void InitializeKeys()
    {
        if (!IsWorldThread() || !HousingCatalogEnabled() || Next)
            return;

        // Placement retains the offer GUID as rps_property_decor.id. A single
        // aggregate row with NULL means empty, a missing result means failure.
        QueryResult rows = CharacterDatabase.PQuery(
            "SELECT MAX(id) FROM rps_property_decor WHERE id >= {} AND id < {}", First, End);
        if (!rows)
        {
            TC_LOG_ERROR("housing", "Cannot read reserved collection decor IDs. Catalog offers disabled");
            return;
        }

        Field const& maximum = rows->Fetch()[0];
        if (maximum.IsNull())
        {
            Next = First;
            return;
        }

        uint64 const last = maximum.GetUInt64();
        if (last < First || last >= End - 1)
        {
            TC_LOG_ERROR("housing", "Invalid or exhausted collection decor ID range. Catalog offers disabled");
            return;
        }
        Next = last + 1;
    }

    ObjectGuid Allocate(uint32 decorEntry)
    {
        if (!IsWorldThread() || !HousingCatalogEnabled() || !decorEntry || !Next || Next >= End)
            return ObjectGuid::Empty;
        return ObjectGuid::Create<HighGuid::Housing>(1, sRealmList->GetCurrentRealmId().Realm, decorEntry, Next++);
    }
}
