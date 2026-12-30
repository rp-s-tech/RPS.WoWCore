#include "RoleplayCollectionGoWrite.h"
#include "AsyncCallbackProcessor.h"
#include "DatabaseEnv.h"
#include "GameObjectData.h"
#include "GridDefines.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "Random.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayWorldDecorStore.h"
#include "StringFormat.h"
#include <chrono>
#include <cmath>
#include <string>
#include <unordered_map>
#include <utility>

namespace RpsCollection::GoWrite
{
    namespace
    {
        // BEGIN GO WRITE SQL
        using Record = RpsWorldDecor::Store::Record;

        struct Edit
        {
            uint64 Spawn;
            uint32 Entry;
            uint64 Nonce;
            Record From;
            Record To;
            float OldOrientation;
            float NewOrientation;
            float OldSize; // Raw override. Missing gameobject_extra_data means -1.
        };

        constexpr char Schema[] =
            "SELECT COUNT(*) FROM information_schema.columns c JOIN information_schema.tables t "
            "ON t.table_schema=c.table_schema AND t.table_name=c.table_name "
            "WHERE c.table_schema=DATABASE() AND t.engine='InnoDB' AND ("
            "(c.table_name='gameobject' AND c.column_name IN ('guid','id','map','position_x','position_y','position_z',"
            "'orientation','rotation0','rotation1','rotation2','rotation3')) OR "
            "(c.table_name='gameobject_extra_data' AND c.column_name IN ('guid','size','visibility')) OR "
            "(c.table_name='rps_collection_go_guard' AND c.column_name='id') OR "
            "(c.table_name='rps_collection_go_receipt' AND c.column_name IN "
            "('nonce','spawnId','goEntry','mapId','actorGuid','payload','createdAt'))) "
            "AND (SELECT COUNT(*) FROM (SELECT table_name FROM information_schema.statistics "
            "WHERE table_schema=DATABASE() AND index_name='PRIMARY' AND table_name IN "
            "('gameobject','gameobject_extra_data','rps_collection_go_guard','rps_collection_go_receipt') "
            "GROUP BY table_name HAVING COUNT(*)=1 AND MAX(column_name)=CASE table_name "
            "WHEN 'rps_collection_go_guard' THEN 'id' WHEN 'rps_collection_go_receipt' THEN 'nonce' ELSE 'guid' END) p)=4";

        bool Rotated(Record const& a, Record const& b)
        {
            return a.RotX != b.RotX || a.RotY != b.RotY || a.RotZ != b.RotZ || a.RotW != b.RotW;
        }

        bool Moved(Record const& a, Record const& b)
        {
            return a.X != b.X || a.Y != b.Y || a.Z != b.Z || Rotated(a, b);
        }

        std::string Payload(Edit const& edit)
        {
            auto pose = [](Record const& r, float orientation)
            {
                return Trinity::StringFormat("{},{},{},{},{},{},{},{},{}", r.X, r.Y, r.Z, orientation,
                    r.RotX, r.RotY, r.RotZ, r.RotW, r.Scale);
            };
            return Trinity::StringFormat("go:1:phase={}:layers={}:override={}:from={}:to={}",
                edit.From.Phase, edit.From.Layers, edit.OldSize,
                pose(edit.From, edit.OldOrientation), pose(edit.To, edit.NewOrientation));
        }

        // Compare both sides as doubles. Printing the shortest FLOAT string
        // directly into a DOUBLE comparison can reject the very same pose.
        std::string Match(Edit const& edit, bool after)
        {
            Record const& r = after ? edit.To : edit.From;
            float const size = after && edit.From.Scale != edit.To.Scale ? edit.To.Scale : edit.OldSize;
            return Trinity::StringFormat("g.guid={} AND g.id={} AND g.map={} "
                "AND CAST(g.position_x AS DOUBLE)={} AND CAST(g.position_y AS DOUBLE)={} AND CAST(g.position_z AS DOUBLE)={} "
                "AND CAST(g.orientation AS DOUBLE)={} AND CAST(g.rotation0 AS DOUBLE)={} AND CAST(g.rotation1 AS DOUBLE)={} "
                "AND CAST(g.rotation2 AS DOUBLE)={} AND CAST(g.rotation3 AS DOUBLE)={} AND COALESCE(CAST(e.size AS DOUBLE),-1)={}",
                edit.Spawn, edit.Entry, r.Map, double(r.X), double(r.Y), double(r.Z),
                double(after ? edit.NewOrientation : edit.OldOrientation), double(r.RotX), double(r.RotY),
                double(r.RotZ), double(r.RotW), double(size));
        }

        void Guard(WorldDatabaseTransaction const& tx)
        {
            tx->Append("INSERT INTO rps_collection_go_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE ROW_COUNT()<>1");
        }

        void Append(WorldDatabaseTransaction const& tx, Edit const& edit)
        {
            // Lock both source rows before either changes. An absent size override
            // is valid, including on spawns that predate gameobject_extra_data.
            tx->PAppend("INSERT INTO rps_collection_go_receipt(nonce,spawnId,goEntry,mapId,actorGuid,payload,createdAt) "
                "SELECT {},g.guid,g.id,g.map,{},'{}',UNIX_TIMESTAMP() FROM gameobject g "
                "LEFT JOIN gameobject_extra_data e ON e.guid=g.guid WHERE {} FOR UPDATE",
                edit.Nonce, edit.From.Owner, Payload(edit), Match(edit, false));
            Guard(tx);

            Record const& to = edit.To;
            if (Moved(edit.From, to))
            {
                tx->PAppend("UPDATE gameobject SET position_x={},position_y={},position_z={},orientation={},"
                    "rotation0={},rotation1={},rotation2={},rotation3={} WHERE guid={} AND id={} AND map={}",
                    to.X, to.Y, to.Z, edit.NewOrientation, to.RotX, to.RotY, to.RotZ, to.RotW,
                    edit.Spawn, edit.Entry, to.Map);
                Guard(tx);
            }
            if (edit.From.Scale != to.Scale)
            {
                // Materialize the native default only when required. Never replace
                // an existing row or reset an author's visibility override.
                if (edit.OldSize == -1.f)
                    tx->PAppend("INSERT INTO gameobject_extra_data(guid,size,visibility) VALUES ({},-1,150) "
                        "ON DUPLICATE KEY UPDATE guid=guid", edit.Spawn);
                tx->PAppend("UPDATE gameobject_extra_data SET size={} WHERE guid={} AND CAST(size AS DOUBLE)={}",
                    to.Scale, edit.Spawn, double(edit.OldSize));
                Guard(tx);
            }
        }

        std::string Verification(Edit const& edit)
        {
            // A lost COMMIT reply can race a new connection. Locking reads wait for
            // the writer before classifying a missing receipt as a rollback.
            return Trinity::StringFormat("SELECT "
                "(SELECT COUNT(*) FROM rps_collection_go_receipt WHERE nonce={} FOR UPDATE) AS seen,"
                "(SELECT COUNT(*) FROM rps_collection_go_receipt WHERE nonce={} AND spawnId={} AND goEntry={} "
                "AND mapId={} AND actorGuid={} AND payload='{}' FOR UPDATE) AS receiptMatch,"
                "(SELECT COUNT(*) FROM gameobject g LEFT JOIN gameobject_extra_data e ON e.guid=g.guid "
                "WHERE {} FOR UPDATE) AS newPose,"
                "(SELECT COUNT(*) FROM gameobject g LEFT JOIN gameobject_extra_data e ON e.guid=g.guid "
                "WHERE {} FOR UPDATE) AS oldPose",
                edit.Nonce, edit.Nonce, edit.Spawn, edit.Entry, edit.From.Map, edit.From.Owner, Payload(edit),
                Match(edit, true), Match(edit, false));
        }
        // END GO WRITE SQL

        using Clock = std::chrono::steady_clock;
        struct Write
        {
            std::string Check;
            std::function<void(bool)> Done;
            Clock::time_point RetryAt = Clock::time_point::max();
            bool CommitAcknowledged = false;
            bool Warned = false;
        };

        bool Ready = false;
        std::unordered_map<uint64, Write> Writes;
        AsyncCallbackProcessor<TransactionCallback> Commits;
        QueryCallbackProcessor Checks;

        void Verify(uint64 spawn)
        {
            Write& write = Writes.at(spawn);
            write.RetryAt = Clock::time_point::max();
            Checks.AddCallback(WorldDatabase.AsyncQuery(write.Check.c_str()).WithCallback([spawn](QueryResult result)
            {
                Write& pending = Writes.at(spawn);
                Field* row = result ? result->Fetch() : nullptr;
                bool const applied = row && row[1].GetUInt64() == 1 && row[2].GetUInt64() == 1;
                // A stale CAS leaves neither a receipt nor the old pose. Once the
                // primary confirms the failed commit, release it without publishing.
                bool const rolledBack = row && !pending.CommitAcknowledged && !row[0].GetUInt64();
                if (!applied && !rolledBack)
                {
                    if (!pending.Warned)
                        TC_LOG_ERROR("housing", "RPS permanent GO {}: outcome unconfirmed, keeping edit locked", spawn);
                    pending.Warned = true;
                    pending.RetryAt = Clock::now() + std::chrono::seconds(5);
                    return;
                }

                if (rolledBack && !row[3].GetUInt64())
                    TC_LOG_ERROR("housing", "RPS permanent GO {}: source pose changed, edit rejected", spawn);
                auto done = std::move(pending.Done);
                Writes.erase(spawn);
                done(applied);
            }));
        }
    }

    bool Initialize()
    {
        if (!PermanentGoEnabled() || Ready)
            return true;
        QueryResult schema = WorldDatabase.Query(Schema);
        Ready = schema && schema->Fetch()[0].GetUInt64() == 22;
        if (!Ready)
            TC_LOG_ERROR("housing", "RPS permanent GO edits disabled: check world/2026_12_27_00_rps_housing.sql");
        return Ready;
    }

    bool Start(uint64 spawn, uint32 goEntry, Record const& from, Record const& to, std::function<void(bool)> done)
    {
        if (!IsWorldThread() || !Ready || !spawn || !goEntry || !done || Writes.contains(spawn)
            || !from.Owner || from.Owner != to.Owner || from.Map != to.Map || from.Phase != to.Phase || from.Layers != to.Layers
            || !Trinity::IsValidMapCoord(from.X, from.Y, from.Z) || !Trinity::IsValidMapCoord(to.X, to.Y, to.Z)
            || !std::isfinite(to.Scale) || to.Scale <= 0 || !std::isfinite(from.Scale) || from.Scale <= 0
            || (!Moved(from, to) && from.Scale == to.Scale))
            return false;

        GameObjectData const* data = sObjectMgr->GetGameObjectData(spawn);
        GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(goEntry);
        if (!data || !info || data->id != goEntry || data->mapId != from.Map
            || from.X != data->spawnPoint.GetPositionX() || from.Y != data->spawnPoint.GetPositionY()
            || from.Z != data->spawnPoint.GetPositionZ() || from.RotX != data->rotation.x || from.RotY != data->rotation.y
            || from.RotZ != data->rotation.z || from.RotW != data->rotation.w
            || from.Scale != (data->size > 0.f ? data->size : info->size))
            return false;

        float const oldOrientation = data->spawnPoint.GetOrientation();
        float orientation = oldOrientation;
        QuaternionData const rotation(to.RotX, to.RotY, to.RotZ, to.RotW);
        if (!rotation.isUnit())
            return false;
        if (Rotated(from, to))
        {
            float yaw, pitch, roll;
            rotation.toEulerAnglesZYX(yaw, pitch, roll);
            orientation = Position::NormalizeOrientation(yaw);
        }
        if (!std::isfinite(orientation) || !std::isfinite(oldOrientation) || !std::isfinite(data->size))
            return false;

        uint64 const nonce = (uint64(rand32()) << 32) | rand32();
        if (!nonce)
            return false;
        Edit const edit{ spawn, goEntry, nonce, from, to, oldOrientation, orientation, data->size };
        auto tx = WorldDatabase.BeginTransaction();
        tx->RequireSession();
        Append(tx, edit);
        Writes.emplace(spawn, Write{ Verification(edit), std::move(done) });
        Commits.AddCallback(WorldDatabase.AsyncCommitTransaction(tx)).AfterComplete([spawn](bool committed)
        {
            Writes.at(spawn).CommitAcknowledged = committed;
            Verify(spawn);
        });
        return true;
    }

    void Update()
    {
        if (!IsWorldThread() || !Ready)
            return;
        Commits.ProcessReadyCallbacks();
        Checks.ProcessReadyCallbacks();
        auto const now = Clock::now();
        for (auto const& [spawn, pending] : Writes)
            if (now >= pending.RetryAt)
                Verify(spawn);
    }
}
