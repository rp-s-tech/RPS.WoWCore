#pragma once

#include "ObjectAccessor.h"
#include "RpsReputationMgr.h"
#include "World.h"
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <cmath>

namespace RpsReputationBridge
{
    // The client envelope is flat. Never recurse into arbitrary Lua tables or coerce GUIDs to doubles.
    inline bool Encode(lua_State* L, rapidjson::StringBuffer& buffer)
    {
        rapidjson::Writer<rapidjson::StringBuffer, rapidjson::UTF8<>, rapidjson::UTF8<>,
            rapidjson::CrtAllocator, rapidjson::kWriteValidateEncodingFlag> writer(buffer);
        writer.StartObject();
        unsigned fields = 0;
        lua_pushnil(L);
        while (lua_next(L, 2))
        {
            if (++fields > 20 || lua_type(L, -2) != LUA_TSTRING)
                return false;

            size_t length;
            char const* key = lua_tolstring(L, -2, &length);
            if (!length || length > 32 || !writer.Key(key, rapidjson::SizeType(length)))
                return false;

            if (lua_type(L, -1) == LUA_TSTRING)
            {
                char const* value = lua_tolstring(L, -1, &length);
                if (length > 1024 || !writer.String(value, rapidjson::SizeType(length)))
                    return false;
            }
            else if (lua_type(L, -1) == LUA_TNUMBER)
            {
                double value = lua_tonumber(L, -1);
                if (!std::isfinite(value) || value != std::trunc(value) || value < -1 || value > 9007199254740991.0)
                    return false;
                writer.Int64(int64(value));
            }
            else
                return false;
            lua_pop(L, 1);
        }
        return writer.EndObject() && buffer.GetSize() <= 8192;
    }

    inline bool PushValue(lua_State* L, rapidjson::Value const& value, unsigned depth)
    {
        if (depth > 8)
            return false;

        if (value.IsString())
            lua_pushlstring(L, value.GetString(), value.GetStringLength());
        else if (value.IsBool())
            lua_pushboolean(L, value.GetBool());
        else if (value.IsNumber())
            lua_pushnumber(L, value.GetDouble());
        else if (value.IsArray())
        {
            lua_createtable(L, int(value.Size()), 0);
            int index = 1;
            for (auto const& item : value.GetArray())
            {
                if (!PushValue(L, item, depth + 1))
                    return false;
                lua_rawseti(L, -2, index++);
            }
        }
        else if (value.IsObject())
        {
            lua_createtable(L, 0, int(value.MemberCount()));
            for (auto const& field : value.GetObject())
            {
                if (!PushValue(L, field.value, depth + 1))
                    return false;
                lua_setfield(L, -2, field.name.GetString());
            }
        }
        else
            lua_pushnil(L);
        return true;
    }

    // WORLD may have reloaded while a query was outstanding. Only the original state
    // can contain this process-unique key. Timeout/logout also remove it before delivery.
    inline void Deliver(ObjectGuid guid, std::string const& key, std::string const& json)
    {
        Eluna* engine = sWorld->GetEluna();
        if (!engine || !engine->HasLuaState())
            return;

        lua_State* L = engine->L;
        int top = lua_gettop(L);
        lua_getfield(L, LUA_REGISTRYINDEX, key.c_str());
        if (!lua_isfunction(L, -1))
        {
            lua_pop(L, 1);
            return;
        }
        lua_pushnil(L);
        lua_setfield(L, LUA_REGISTRYINDEX, key.c_str());
        if (ObjectAccessor::FindPlayer(guid) && lua_checkstack(L, 16))
        {
            rapidjson::Document result;
            result.Parse<rapidjson::kParseValidateEncodingFlag | rapidjson::kParseIterativeFlag>(json.data(), json.size());
            if (result.HasParseError() || !result.IsObject() || !PushValue(L, result, 0))
            {
                lua_settop(L, top + 1);
                lua_pushnil(L);
            }
            engine->ExecuteCall(1, 0);
        }
        lua_settop(L, top);
    }
}

namespace LuaGlobalFunctions
{
    // WORLD only. The client receives just the name of the view to invalidate.
    int RpsReputationPollChanges(Eluna* E)
    {
        auto changes = RpsReputation::PollChanges();
        if (!changes.all && changes.characters.empty())
        {
            lua_pushnil(E->L);
            return 1;
        }
        lua_createtable(E->L, 0, int(changes.characters.size()) + 1);
        if (changes.all)
        {
            lua_pushboolean(E->L, true);
            lua_setfield(E->L, -2, "all");
        }
        for (uint64 guid : changes.characters)
        {
            lua_pushboolean(E->L, true);
            lua_setfield(E->L, -2, std::to_string(guid).c_str());
        }
        return 1;
    }

    int RpsReputationRequest(Eluna* E)
    {
        Player* actor = E->CHECKOBJ<Player>(1);
        luaL_checktype(E->L, 2, LUA_TTABLE);
        luaL_checktype(E->L, 3, LUA_TFUNCTION);
        int top = lua_gettop(E->L);
        rapidjson::StringBuffer buffer;
        if (!RpsReputationBridge::Encode(E->L, buffer))
        {
            lua_settop(E->L, top);
            E->Push();
            return 1;
        }

        static uint64 nextToken = 0; // WORLD thread only
        std::string token = std::to_string(++nextToken);
        std::string key = "NobleNext.Reputation." + token;
        lua_pushvalue(E->L, 3);
        lua_setfield(E->L, LUA_REGISTRYINDEX, key.c_str());
        RpsReputation::Request(actor, std::string(buffer.GetString(), buffer.GetSize()),
            [guid = actor->GetGUID(), key](std::string json)
            {
                RpsReputationBridge::Deliver(guid, key, json);
            });
        E->Push(token);
        return 1;
    }

    int RpsReputationCancel(Eluna* E)
    {
        std::string token = E->CHECKVAL<std::string>(1);
        if (token.size() <= 20 && token.find_first_not_of("0123456789") == std::string::npos)
        {
            lua_pushnil(E->L);
            lua_setfield(E->L, LUA_REGISTRYINDEX, ("NobleNext.Reputation." + token).c_str());
        }
        return 0;
    }
}
