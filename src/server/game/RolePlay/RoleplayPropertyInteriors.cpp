#include "RoleplayPropertyInteriors.h"
#include "RoleplayPropertyFurnishing.h"
#include "RoleplayPropertyStore.h"
#include "AsyncCallbackProcessor.h"
#include "DatabaseEnv.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "StringFormat.h"
#include "WorldSession.h"
#include <algorithm>
#include <charconv>
#include <set>
#include <utility>

namespace RpsProperty::Market
{
namespace
{
    QueryCallbackProcessor ArchiveReads;
    std::set<ObjectGuid> Loading;
    constexpr uint64 PageSize = 10;

    void RequireOne(CharacterDatabaseTransaction const& tx)
    {
        tx->Append("SET @rps_recall_rows = ROW_COUNT()");
        tx->Append("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
            "WHERE @rps_recall_rows<>1");
    }
}

void UpdateInteriors()
{
    ArchiveReads.ProcessReadyCallbacks();
}

void ListInteriors(Player& player, Request const& request, Unit const* offer)
{
    uint32 const account = player.GetSession()->GetBattlenetAccountId();
    ObjectGuid const guid = player.GetGUID();
    if (!InteriorsEnabled() || !account || (offer && (offer->Status != Listed || !TradeEnabled())))
        return Reply(player, request, {}, "Архив обстановки сейчас недоступен.");

    uint32 page = 1;
    if (auto it = request.Args.find("page"); it != request.Args.end())
    {
        auto const& value = it->second;
        auto const end = value.data() + value.size();
        auto const parsed = std::from_chars(value.data(), end, page);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !page)
            return Reply(player, request, {}, "Проверьте номер страницы.");
    }
    if (!Loading.insert(guid).second)
        return Reply(player, request, {}, "Дождитесь загрузки интерьеров.");

    // A snapshot leaves the list as soon as its successor is committed.
    // The quote and the final transaction validate the same ownership again.
    std::string filter = offer ? Trinity::StringFormat(" AND t.templateId={} AND t.mapId={} AND reserved.unitId IS NULL",
        offer->TemplateId, offer->MapId) : "";
    // The owner can recall a pending offer from the personal archive. It cannot
    // be used for a purchase until released, even when new handovers are off.
    bool const furnishing = Furnishing::Installed();
    if (furnishing && offer)
        filter += " AND NOT EXISTS (SELECT 1 FROM rps_property_furnishing f WHERE f.propertyId=t.propertyId AND f.activeUnitId IS NOT NULL)";
    std::string sql = Trinity::StringFormat(
        "SELECT a.interiorId,a.unitId,a.templateId,a.mapId,a.archivedAt,a.total,"
        "(SELECT COUNT(*) FROM rps_property_archive_rooms r WHERE r.propertyId=a.propertyId) AS roomCount,"
        "(SELECT COUNT(*) FROM rps_property_archive_decor d WHERE d.propertyId=a.propertyId) AS decorCount,a.held,a.propertyId "
        "FROM (SELECT 1) sentinel LEFT JOIN ("
        "SELECT i.interiorId,t.unitId,t.templateId,t.mapId,t.archivedAt,t.propertyId,COUNT(*) OVER() AS total,reserved.unitId AS held "
        "FROM rps_property_transfer t JOIN rps_property_interior i ON i.propertyId=t.propertyId "
        "JOIN rps_property_archive_scene s ON s.propertyId=t.propertyId "
        "LEFT JOIN rps_property_interior newer ON newer.previousPropertyId=t.propertyId "
        "LEFT JOIN rps_property_unit reserved ON reserved.unitId=t.unitId AND reserved.status=4 AND reserved.generation=t.generation+1 "
        "WHERE t.ownerGuid={} AND t.bnetAccountId={} AND t.archivedAt IS NOT NULL AND newer.propertyId IS NULL{} "
        "ORDER BY t.archivedAt DESC,t.propertyId DESC LIMIT {} OFFSET {}) a ON 1=1 "
        "ORDER BY a.archivedAt DESC,a.propertyId DESC",
        guid.GetCounter(), account, filter, PageSize, (page - 1) * PageSize);
    // Join only the selected page. The optional table may be absent on a
    // legacy installation, so even parsing a reference to it must be avoided.
    if (furnishing)
        sql = "SELECT snapshots.*,f.targetPropertyId,f.activeUnitId FROM (" + sql + ") snapshots "
            "LEFT JOIN rps_property_furnishing f ON f.propertyId=snapshots.propertyId "
            "ORDER BY snapshots.archivedAt DESC,snapshots.propertyId DESC";
    uint32 const revision = offer ? offer->Revision : 0;
    ArchiveReads.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback(
        [guid, account, page, request, revision, furnishing](QueryResult result)
    {
        Loading.erase(guid);
        Player* actor = ObjectAccessor::FindPlayer(guid);
        if (!actor || !actor->GetSession() || actor->GetSession()->GetBattlenetAccountId() != account)
            return;
        if (!result)
            return Reply(*actor, request, {}, "Не удалось получить архив. Повторите запрос.");
        Unit const* target = request.UnitId ? Store::Get(request.UnitId) : nullptr;
        if (request.UnitId && (!target || target->Revision != revision || target->Status != Listed))
            return Reply(*actor, request, {}, "Предложение изменилось. Откройте его заново.");

        Response response;
        uint64 total = 0;
        do
        {
            Field* row = result->Fetch();
            if (row[0].IsNull())
                break;
            total = row[5].GetUInt64();
            uint64 const address = row[1].GetUInt64();
            Unit const* previous = Store::Get(address);
            bool const storageOnly = furnishing && !row[10].IsNull();
            bool const waiting = furnishing && !row[11].IsNull();
            std::string name = previous ? previous->Name : "Интерьер №" + std::to_string(address);
            if (storageOnly)
                name = "Склад — " + name;
            response.Rows.push_back({
                { "interiorId", std::to_string(row[0].GetUInt64()) }, { "unitId", std::to_string(address) },
                { "templateId", std::to_string(row[2].GetUInt64()) }, { "mapId", std::to_string(row[3].GetUInt32()) },
                { "archivedAt", std::to_string(row[4].GetUInt64()) }, { "roomCount", std::to_string(row[6].GetUInt64()) },
                { "decorCount", storageOnly ? "0" : std::to_string(row[7].GetUInt64()) },
                { "storageOnly", storageOnly ? "1" : "0" },
                { "waiting", waiting ? "1" : "0" },
                { "reserved", row[8].IsNull() ? "0" : "1" },
                { "name", std::move(name) }
            });
            if (waiting)
                response.Rows.back()["sceneId"] = std::to_string(row[9].GetUInt64());
        } while (result->NextRow());
        if (!total && page != 1)
            return Reply(*actor, request, {}, "Архив изменился. Откройте первую страницу.");
        response.Data = {
            { "action", "interiors" }, { "unitId", std::to_string(request.UnitId) },
            { "page", std::to_string(page) }, { "pages", std::to_string(std::max<uint64>(1, (total + PageSize - 1) / PageSize)) },
            { "total", std::to_string(total) }
        };
        Reply(*actor, request, std::move(response));
    }));
}

void Recall(Player& player, Request const& request)
{
    if (!player.GetSession())
        return;
    if (!Enabled() || !InteriorsEnabled() || !Furnishing::Installed())
        return Reply(player, request, {}, "Отзыв обстановки сейчас недоступен.");

    uint64 const address = request.UnitId;
    auto key = request.Args.find("sceneId");
    if (!address || key == request.Args.end() || key->second.empty() || key->second.front() == '0')
        return Reply(player, request, {}, "Откройте личный архив и выберите обстановку для отзыва.");
    uint64 scene = 0;
    auto const end = key->second.data() + key->second.size();
    auto const parsed = std::from_chars(key->second.data(), end, scene);
    ObjectGuid const guid = player.GetGUID();
    uint64 const owner = guid.GetCounter();
    uint32 const account = player.GetSession()->GetBattlenetAccountId();
    Unit const* unit = Store::Get(address);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !scene || !unit || unit->Owner || unit->PropertyId
        || unit->Status > Listed || Furnishing::Pending(address) != scene
        || !Furnishing::CanRecall(address, scene, owner, account))
        return Reply(player, request, {}, "Предложение уже недоступно для отзыва. Обновите личный архив.");
    if (Store::Busy(address))
        return Reply(player, request, {}, "Операция с этим адресом ещё выполняется. Обновите архив через несколько секунд.");

    // A recall and a purchase use the same address reservation and revision.
    // Expiring a quote alone would leave a race with a purchase already in flight.
    Store::Save(*unit, owner, "recall", [guid, account, address, request](bool success)
    {
        if (success)
            Furnishing::Publish(address, 0);
        Player* actor = ObjectAccessor::FindPlayer(guid);
        if (!actor || !actor->GetSession() || actor->GetSession()->GetBattlenetAccountId() != account)
            return;
        if (!success)
            return Reply(*actor, request, {}, "Не удалось подтвердить отзыв. Обновите личный архив.");
        Response result;
        result.Data = {
            { "action", "recall" }, { "unitId", std::to_string(address) },
            { "message", "Предложение отозвано. Обстановка и склад доступны в вашем архиве." }
        };
        Reply(*actor, request, std::move(result));
    }, [address, scene, owner, account](CharacterDatabaseTransaction const& tx)
    {
        static_assert(Closed == 0 && Public == 1 && Listed == 2);
        tx->PAppend("UPDATE rps_property_furnishing SET activeUnitId=NULL WHERE activeUnitId={} AND propertyId={} "
            "AND unitId=activeUnitId AND targetPropertyId IS NULL AND EXISTS ("
            "SELECT 1 FROM rps_property_transfer t JOIN rps_property_unit u "
            "ON u.unitId=t.unitId AND u.templateId=t.templateId AND u.mapId=t.mapId "
            "JOIN rps_property_archive_scene s ON s.propertyId=t.propertyId "
            "JOIN rps_property_interior i ON i.propertyId=t.propertyId "
            "WHERE t.propertyId=rps_property_furnishing.propertyId AND t.unitId=rps_property_furnishing.unitId "
            "AND t.ownerGuid={} AND t.bnetAccountId={} AND t.archivedAt IS NOT NULL "
            "AND u.generation>t.generation AND u.ownerGuid=0 AND u.propertyId IS NULL AND u.status IN (0,1,2) "
            "AND NOT EXISTS (SELECT 1 FROM rps_property_interior newer WHERE newer.previousPropertyId=t.propertyId))",
            address, scene, owner, account);
        RequireOne(tx);
        return true;
    });
}
}
