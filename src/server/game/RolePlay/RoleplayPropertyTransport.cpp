#include "RoleplayPropertyMarket.h"

#ifdef ELUNA
#include "ElunaTemplate.h"
#include "LuaEngine.h"
#include "Player.h"
#include "Util.h"
#include "World.h"
#include <charconv>
#include <string_view>

namespace
{
    using namespace RpsProperty::Market;

    bool ReadId(std::string_view text, uint64& result)
    {
        if (text.empty() || (text.size() > 1 && text.front() == '0'))
            return false;
        auto const end = text.data() + text.size();
        auto const [ptr, error] = std::from_chars(text.data(), end, result);
        return error == std::errc{} && ptr == end;
    }

    // Narrow, flat input. In particular, never accept a GUID rounded by a Lua number.
    bool ReadRequest(lua_State* state, Request& request)
    {
        if (!lua_istable(state, 2))
            return false;

        unsigned count = 0;
        lua_pushnil(state);
        while (lua_next(state, 2))
        {
            if (++count > 32 || lua_type(state, -2) != LUA_TSTRING || lua_type(state, -1) != LUA_TSTRING)
                return false;

            size_t keySize, valueSize;
            char const* keyData = lua_tolstring(state, -2, &keySize);
            char const* valueData = lua_tolstring(state, -1, &valueSize);
            if (!keySize || keySize > 32 || valueSize > 512)
                return false;

            std::string_view key(keyData, keySize);
            std::string value(valueData, valueSize);
            if (key.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string_view::npos
                || value.find_first_of("\0|\r\n", 0, 4) != std::string::npos || (!value.empty() && !utf8length(value)))
                return false;

            if (key == "op")
                request.Op = value;
            else if (key == "requestId")
                request.Id = value;
            else if (key == "session" || key == "unitId")
            {
                if (!ReadId(value, key == "session" ? request.Session : request.UnitId))
                    return false;
            }
            else
                request.Args.emplace(std::string(key), std::move(value));
            lua_pop(state, 1);
        }

        // A saved interior belongs to the buy quote. Confirmation uses that
        // quote alone so another interior cannot be substituted at payment.
        if (auto interior = request.Args.find("interiorId"); interior != request.Args.end())
        {
            uint64 value;
            auto action = request.Args.find("action");
            if (request.Op != "quote" || action == request.Args.end() || action->second != "buy"
                || !ReadId(interior->second, value))
                return false;
        }

        return !request.Op.empty() && request.Op.size() <= 32 && !request.Id.empty() && request.Id.size() <= 64
            && request.Id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_:-") == std::string::npos;
    }

    void SetField(lua_State* state, char const* key, std::string const& value)
    {
        lua_pushlstring(state, value.data(), value.size());
        lua_setfield(state, -2, key);
    }

    void PushFields(lua_State* state, Fields const& fields)
    {
        lua_createtable(state, 0, int(fields.size()));
        for (auto const& [key, value] : fields)
            SetField(state, key.c_str(), value);
    }
}

namespace LuaPlayer
{
    int PropertyRequest(Eluna* E, Player* player)
    {
        int const top = lua_gettop(E->L);
        RpsProperty::Market::Request request;
        bool const accepted = !E->GetBoundMap() && player->IsInWorld() && RpsProperty::Market::Enabled()
            && ReadRequest(E->L, request);
        lua_settop(E->L, top);
        if (accepted)
            RpsProperty::Market::Handle(*player, request);
        E->Push(accepted);
        return 1;
    }
}
#endif

// Called only on WORLD. A missing Lua state leaves the native gossip timeout in charge.
void RpsProperty::Market::Send([[maybe_unused]] Player& player, [[maybe_unused]] Request const& request,
    [[maybe_unused]] Response const& result)
{
#ifdef ELUNA
    Eluna* engine = sWorld->GetEluna();
    if (!engine || !engine->HasLuaState() || !lua_checkstack(engine->L, 10))
        return;

    lua_State* state = engine->L;
    int const top = lua_gettop(state);
    lua_getglobal(state, "NobleNext");
    if (lua_istable(state, -1))
        lua_getfield(state, -1, "Properties");
    if (lua_istable(state, -1))
        lua_getfield(state, -1, "OnCoreEvent");
    if (lua_gettop(state) == top + 3 && lua_isfunction(state, -1))
    {
        engine->Push(&player);
        PushFields(state, result.Data);
        if (!result.Data.contains("op"))
            SetField(state, "op", request.Op);
        if (!result.Data.contains("requestId"))
            SetField(state, "requestId", request.Id);
        if (!result.Data.contains("session"))
            SetField(state, "session", std::to_string(request.Session));
        if (!result.Data.contains("unitId"))
            SetField(state, "unitId", std::to_string(request.UnitId));

        lua_createtable(state, int(result.Rows.size()), 0);
        int index = 0;
        for (Fields const& row : result.Rows)
        {
            PushFields(state, row);
            lua_rawseti(state, -2, ++index);
        }
        lua_setfield(state, -2, "rows");
        engine->ExecuteCall(2, 0);
    }
    lua_settop(state, top);
#endif
}
