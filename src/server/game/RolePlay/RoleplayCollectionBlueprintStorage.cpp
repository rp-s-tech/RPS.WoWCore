#include "RoleplayCollectionBlueprintStorage.h"
#include "AsyncCallbackProcessor.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "Random.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayWorldDecorLinks.h"
#include "StringFormat.h"
#include "Util.h"
#include <cmath>
#include <limits>
#include <utility>

namespace RpsCollection::Blueprint
{
    namespace
    {
        QueryCallbackProcessor Reads;
        AsyncCallbackProcessor<TransactionCallback> Writes;
        bool Ready = false;
        bool Probed = false;

        // A regular query against a missing table or column terminates the
        // worldserver. Fail closed before exposing even the receipt writer.
        // BEGIN BLUEPRINT SCHEMA
        constexpr char Schema[] =
            "SELECT COUNT(*) AS foundColumns,"
            "(SELECT COUNT(*) FROM (SELECT table_name,index_name,"
                "GROUP_CONCAT(column_name ORDER BY seq_in_index) AS namesList "
                "FROM information_schema.statistics WHERE table_schema=DATABASE() AND non_unique=0 "
                "AND table_name IN ('rps_collection_blueprint','rps_collection_blueprint_part','rps_collection_blueprint_receipt') "
                "GROUP BY table_name,index_name) idx WHERE "
                "(idx.table_name='rps_collection_blueprint' AND idx.namesList IN "
                    "('blueprintId','bnetAccountId,service,name','bnetAccountId,service,requestId')) OR "
                "(idx.table_name='rps_collection_blueprint_part' AND idx.namesList='blueprintId,partNo') OR "
                "(idx.table_name='rps_collection_blueprint_receipt' AND idx.namesList='token')) AS uniqueKeys,"
            "(SELECT COUNT(*) FROM information_schema.referential_constraints r "
                "WHERE r.constraint_schema=DATABASE() AND r.unique_constraint_schema=DATABASE() "
                "AND r.table_name='rps_collection_blueprint_part' AND r.referenced_table_name='rps_collection_blueprint' "
                "AND r.delete_rule='CASCADE') AS cascading "
            "FROM information_schema.columns c JOIN information_schema.tables t "
                "ON t.table_schema=c.table_schema AND t.table_name=c.table_name "
            "WHERE c.table_schema=DATABASE() AND t.engine='InnoDB' AND c.is_nullable='NO' AND ("
                "(c.table_name='rps_collection_blueprint' AND ("
                    "(c.column_name='blueprintId' AND c.extra LIKE '%auto_increment%' AND c.data_type='bigint') OR "
                    "(c.column_name='requestId' AND c.data_type='bigint') OR "
                    "(c.column_name IN ('bnetAccountId','partCount') AND c.data_type='int') OR "
                    "(c.column_name='service' AND c.data_type='tinyint') OR "
                    "(c.column_name='name' AND c.data_type='varchar' AND c.collation_name='utf8mb4_unicode_ci' "
                        "AND c.character_maximum_length=64))) OR "
                "(c.table_name='rps_collection_blueprint_part' AND ("
                    "(c.column_name='blueprintId' AND c.data_type='bigint') OR "
                    "(c.column_name IN ('partNo','parentNo','decorEntry','dye0','dye1','dye2') AND c.data_type='int') OR "
                    "(c.column_name IN ('posX','posY','posZ','rotX','rotY','rotZ','rotW','scale') AND c.data_type='double'))) OR "
                "(c.table_name='rps_collection_blueprint_receipt' AND ("
                    "(c.column_name IN ('token','actor') AND c.data_type='bigint') OR "
                    "(c.column_name='createdAt' AND c.data_type='timestamp')))) "
            "AND (c.data_type NOT IN ('bigint','int','tinyint') OR c.column_type LIKE '%unsigned')";
        // END BLUEPRINT SCHEMA

        // BEGIN BLUEPRINT SAVE
        void AppendSave(CharacterDatabaseTransaction const& tx, uint32 bnet, bool service, std::string const& hexName,
            std::vector<Part> const& parts, uint64 request)
        {
            tx->PAppend("INSERT INTO rps_collection_blueprint(bnetAccountId,service,name,partCount,requestId) "
                "VALUES ({},{},CONVERT(UNHEX('{}') USING utf8mb4),{},{})", bnet, uint32(service), hexName, parts.size(), request);
            // Same connection as the header insert. No session variables and
            // no sequence lookup by name. One bounded INSERT for all parts.
            std::string sql = "INSERT INTO rps_collection_blueprint_part(blueprintId,partNo,parentNo,decorEntry,"
                "posX,posY,posZ,rotX,rotY,rotZ,rotW,scale,dye0,dye1,dye2) VALUES ";
            uint32 number = 0;
            for (Part const& p : parts)
            {
                if (number)
                    sql += ',';
                sql += Trinity::StringFormat("(LAST_INSERT_ID(),{},{},{},{},{},{},{},{},{},{},{},{},{},{})",
                    ++number, p.Parent, p.Entry, p.X, p.Y, p.Z, p.RotX, p.RotY, p.RotZ, p.RotW, p.Scale,
                    p.Dyes[0], p.Dyes[1], p.Dyes[2]);
            }
            tx->Append(sql.c_str());
        }
        // END BLUEPRINT SAVE

        bool ParseHeader(Field const* fields, Header& out)
        {
            out = { fields[0].GetUInt64(), fields[1].GetString(), fields[2].GetUInt32() };
            return out.Key && ValidName(out.Name) && out.Count >= 2 && out.Count <= MaxParts;
        }
    }

    void Update()
    {
        if (!IsWorldThread())
            return;
        if (!Probed && sConfigMgr->GetBoolDefault("Roleplay.GobBlueprint.Decor.Enable", false, true))
        {
            Probed = true;
            Reads.AddCallback(CharacterDatabase.AsyncQuery(Schema).WithCallback([](QueryResult result)
            {
                Field const* row = result ? result->Fetch() : nullptr;
                Ready = row && row[0].GetUInt64() == 24 && row[1].GetUInt64() == 5 && row[2].GetUInt64() == 1;
                if (!Ready)
                    TC_LOG_ERROR("housing", "Decor blueprints disabled: check characters/2026_12_27_00_rps_housing.sql");
            }));
        }
        Writes.ProcessReadyCallbacks();
        Reads.ProcessReadyCallbacks();
    }

    bool StorageReady()
    {
        return IsWorldThread() && Ready && sConfigMgr->GetBoolDefault("Roleplay.GobBlueprint.Decor.Enable", false, true);
    }

    bool ValidName(std::string const& name)
    {
        if (name.empty() || name.size() > 256 || name.front() == ' ' || name.back() == ' ')
            return false;
        // Check stored names as well as command input before echoing to chat.
        // C0/C1 controls and the WoW hyperlink escape are not name characters.
        for (std::size_t i = 0; i < name.size(); ++i)
        {
            unsigned char const ch = name[i];
            if (ch < 32 || ch == 127 || ch == '|'
                || (ch == 0xc2 && i + 1 < name.size() && static_cast<unsigned char>(name[i + 1]) < 0xa0))
                return false;
        }
        std::string copy = name;
        std::size_t const length = utf8length(copy);
        return length && length <= 64;
    }

    bool Save(uint32 bnet, bool service, std::string name, std::vector<Part> const& parts, Done done)
    {
        if (!StorageReady() || !bnet || !done || !ValidName(name) || !Validate(parts))
            return false;

        uint64 const request = (uint64(rand32()) << 32) | rand32();
        if (!request)
            return false;
        auto tx = CharacterDatabase.BeginTransaction();
        tx->RequireSession();
        // A hex literal keeps quotes and backslashes safe regardless of SQL mode.
        AppendSave(tx, bnet, service, Trinity::Impl::ByteArrayToHexStr(reinterpret_cast<uint8 const*>(name.data()), name.size()),
            parts, request);
        auto check = Trinity::StringFormat(
            "SELECT blueprintId,name,partCount FROM rps_collection_blueprint "
            "WHERE bnetAccountId={} AND service={} AND requestId={} FOR UPDATE", bnet, uint32(service), request);
        // An acknowledgement may be lost after COMMIT. Only report the key
        // of this request, never the existing layout with a conflicting name.
        Writes.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete(
            [check = std::move(check), name = std::move(name), done = std::move(done)](bool) mutable
            {
                Reads.AddCallback(CharacterDatabase.AsyncQuery(check.c_str()).WithCallback(
                    [name = std::move(name), done = std::move(done)](QueryResult result)
                    {
                        Header header;
                        if (!result || !ParseHeader(result->Fetch(), header) || header.Name != name)
                            return done(false, {});
                        done(true, std::move(header));
                    }));
            });
        return true;
    }

    bool Read(uint32 bnet, bool service, uint64 key, Loaded done)
    {
        if (!StorageReady() || !bnet || !key || !done)
            return false;
        auto sql = Trinity::StringFormat(
            "SELECT b.blueprintId,b.name,b.partCount,p.partNo,p.parentNo,p.decorEntry,"
            "p.posX,p.posY,p.posZ,p.rotX,p.rotY,p.rotZ,p.rotW,p.scale,p.dye0,p.dye1,p.dye2 "
            "FROM rps_collection_blueprint b JOIN rps_collection_blueprint_part p ON p.blueprintId=b.blueprintId "
            "WHERE b.bnetAccountId={} AND b.service={} AND b.blueprintId={} ORDER BY p.partNo LIMIT {}",
            bnet, uint32(service), key, MaxParts + 1);
        Reads.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback(
            [done = std::move(done)](QueryResult result)
            {
                Header header;
                if (!result || !ParseHeader(result->Fetch(), header) || result->GetRowCount() != header.Count)
                    return done(false, {}, {});
                std::vector<Part> parts;
                parts.reserve(header.Count);
                do
                {
                    Field const* f = result->Fetch();
                    if (f[3].GetUInt32() != parts.size() + 1)
                        return done(false, {}, {});
                    Part& part = parts.emplace_back();
                    part.Parent = f[4].GetUInt32();
                    part.Entry = f[5].GetUInt32();
                    uint32 column = 6;
                    for (float* value : { &part.X, &part.Y, &part.Z, &part.RotX, &part.RotY, &part.RotZ, &part.RotW, &part.Scale })
                    {
                        double const stored = f[column++].GetDouble();
                        if (!(std::abs(stored) <= std::numeric_limits<float>::max()))
                            return done(false, {}, {});
                        *value = float(stored);
                    }
                    part.Dyes = { f[14].GetUInt32(), f[15].GetUInt32(), f[16].GetUInt32() };
                } while (result->NextRow());
                if (!Validate(parts))
                    return done(false, {}, {});
                done(true, std::move(header), std::move(parts));
            }));
        return true;
    }

    bool List(uint32 bnet, bool service, Listed done, uint32 page)
    {
        if (!StorageReady() || !bnet || !page || !done)
            return false;
        // The empty page must have a successful sentinel row. A null result
        // from the database indicates a read failure instead.
        auto sql = Trinity::StringFormat(
            "SELECT b.blueprintId,b.name,b.partCount FROM (SELECT 1) marker LEFT JOIN "
            "(SELECT blueprintId,name,partCount FROM rps_collection_blueprint "
            "WHERE bnetAccountId={} AND service={} ORDER BY blueprintId DESC LIMIT {} OFFSET {}) b ON 1=1 "
            "ORDER BY b.blueprintId DESC", bnet, uint32(service), PageSize, uint64(page - 1) * PageSize);
        Reads.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback([done = std::move(done)](QueryResult result)
        {
            if (!result)
                return done(false, {});
            std::vector<Header> pageRows;
            if (!result->Fetch()[0].IsNull())
            {
                do
                {
                    if (!ParseHeader(result->Fetch(), pageRows.emplace_back()))
                        return done(false, {});
                } while (result->NextRow());
            }
            done(true, std::move(pageRows));
        }));
        return true;
    }

    bool Erase(uint32 bnet, bool service, uint64 key, Done done)
    {
        if (!StorageReady() || !bnet || !key || !done || !RpsWorldDecor::Store::GroupingEnabled())
            return false;
        auto tx = CharacterDatabase.BeginTransaction();
        tx->RequireSession();
        tx->PAppend("DELETE FROM rps_collection_blueprint WHERE bnetAccountId={} AND service={} AND blueprintId={}",
            bnet, uint32(service), key);
        RpsWorldDecor::Links::Guard(tx);
        Writes.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete(
            [done = std::move(done), key](bool committed) { done(committed, Header{ key, {}, 0 }); });
        return true;
    }
}
