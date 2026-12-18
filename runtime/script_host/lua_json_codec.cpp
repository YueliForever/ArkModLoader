#include "script_host/lua_json_codec.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}

namespace ark::runtime::lua_bind {
namespace {

constexpr char kArrayTag[] = "ark.json.array";
char null_value;

void encode_string(std::string_view value, std::string& out) {
    core::json::serialize_string(value, out);
}

bool encode_value(lua_State* L, int value, std::string& out, unsigned depth) {
    if (depth > 32 || out.size() >= kMaxJsonBytes) return false;
    const int index = lua_absindex(L, value);
    switch (lua_type(L, index)) {
        case LUA_TNIL: out += "null"; return true;
        case LUA_TBOOLEAN: out += lua_toboolean(L, index) ? "true" : "false"; return true;
        case LUA_TLIGHTUSERDATA:
            if (lua_touserdata(L, index) != &null_value) return false;
            out += "null";
            return true;
        case LUA_TNUMBER: {
            char buffer[64]{};
            const auto n = lua_tonumber(L, index);
            if (!std::isfinite(n)) return false;
            if (lua_isinteger(L, index)) {
                const auto result =
                    std::to_chars(buffer, buffer + sizeof(buffer), lua_tointeger(L, index));
                if (result.ec != std::errc{}) return false;
                out.append(buffer, result.ptr);
            } else {
                const int len =
                    std::snprintf(buffer, sizeof(buffer), "%.17g", static_cast<double>(n));
                if (len <= 0 || static_cast<size_t>(len) >= sizeof(buffer)) return false;
                for (int i = 0; i < len; ++i) {
                    if (buffer[i] == ',') buffer[i] = '.';
                }
                out.append(buffer, static_cast<size_t>(len));
            }
            return true;
        }
        case LUA_TSTRING: {
            size_t size = 0;
            const char* data = lua_tolstring(L, index, &size);
            if (size > kMaxJsonBytes - out.size()) return false;
            encode_string({data, size}, out);
            return true;
        }
        case LUA_TTABLE: break;
        default: return false;
    }

    const auto length = static_cast<lua_Integer>(lua_rawlen(L, index));
    bool array = false;
    if (lua_getmetatable(L, index)) {
        luaL_getmetatable(L, kArrayTag);
        array = lua_rawequal(L, -1, -2);
        lua_pop(L, 2);
    }
    array = array || length > 0;
    if (array) {
        lua_Integer count = 0;
        lua_pushnil(L);
        while (lua_next(L, index)) {
            if (!lua_isinteger(L, -2) || lua_tointeger(L, -2) < 1 || lua_tointeger(L, -2) > length) {
                return false;
            }
            ++count;
            lua_pop(L, 1);
        }
        if (count != length) return false;
        out.push_back('[');
        for (lua_Integer i = 1; i <= length; ++i) {
            if (i > 1) out.push_back(',');
            lua_rawgeti(L, index, i);
            if (!encode_value(L, -1, out, depth + 1)) return false;
            lua_pop(L, 1);
        }
        out.push_back(']');
    } else {
        out.push_back('{');
        bool first = true;
        lua_pushnil(L);
        while (lua_next(L, index)) {
            if (lua_type(L, -2) != LUA_TSTRING) return false;
            if (!first) out.push_back(',');
            if (!encode_value(L, -2, out, depth + 1)) return false;
            out.push_back(':');
            if (!encode_value(L, -1, out, depth + 1)) return false;
            lua_pop(L, 1);
            first = false;
        }
        out.push_back('}');
    }
    return true;
}

} // namespace

void push_json(lua_State* L, const core::json::JsonVal& value, bool null_as_nil) {
    if (value.is_bool()) {
        lua_pushboolean(L, std::get<bool>(value.v));
    } else if (value.is_num()) {
        int64_t exact = 0;
        if (value.as_exact_i64(exact)) {
            lua_pushinteger(L, static_cast<lua_Integer>(exact));
        } else {
            lua_pushnumber(L, std::get<double>(value.v));
        }
    } else if (const auto* s = std::get_if<std::string>(&value.v)) {
        lua_pushlstring(L, s->data(), s->size());
    } else if (const auto* arr = std::get_if<core::json::JsonArray>(&value.v)) {
        lua_createtable(L, static_cast<int>(arr->size()), 0);
        if (!null_as_nil) {
            luaL_getmetatable(L, kArrayTag);
            lua_setmetatable(L, -2);
        }
        for (size_t i = 0; i < arr->size(); ++i) {
            push_json(L, (*arr)[i], null_as_nil);
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
    } else if (const auto* obj = std::get_if<core::json::JsonObject>(&value.v)) {
        lua_createtable(L, 0, static_cast<int>(obj->size()));
        for (const auto& [key, field] : *obj) {
            lua_pushlstring(L, key.data(), key.size());
            push_json(L, field, null_as_nil);
            lua_rawset(L, -3);
        }
    } else if (null_as_nil) {
        lua_pushnil(L);
    } else {
        lua_pushlightuserdata(L, &null_value);
    }
}

core::json::JsonVal lua_to_json(lua_State* L, int index, int depth) {
    if (depth > 16) return core::json::JsonVal{nullptr};
    const int abs_idx = lua_absindex(L, index);
    switch (lua_type(L, abs_idx)) {
        case LUA_TNIL:
        case LUA_TNONE:
            return core::json::JsonVal{nullptr};
        case LUA_TBOOLEAN:
            return core::json::JsonVal{lua_toboolean(L, abs_idx) != 0};
        case LUA_TNUMBER: {
            const double d = static_cast<double>(lua_tonumber(L, abs_idx));
            return core::json::JsonVal{std::isfinite(d) ? d : 0.0};
        }
        case LUA_TSTRING: {
            size_t len = 0;
            const char* s = lua_tolstring(L, abs_idx, &len);
            return core::json::JsonVal{s ? std::string(s, len) : std::string{}};
        }
        case LUA_TTABLE: {
            bool is_seq = true;
            lua_Integer max_idx = 0;
            size_t key_count = 0;
            lua_pushnil(L);
            while (lua_next(L, abs_idx) != 0) {
                ++key_count;
                if (lua_type(L, -2) == LUA_TNUMBER && lua_isinteger(L, -2)) {
                    const lua_Integer ki = lua_tointeger(L, -2);
                    if (ki < 1) is_seq = false;
                    else if (ki > max_idx) max_idx = ki;
                } else {
                    is_seq = false;
                }
                lua_pop(L, 1);
            }
            if (is_seq && key_count > 0 && static_cast<size_t>(max_idx) == key_count) {
                core::json::JsonArray arr;
                arr.reserve(key_count);
                for (lua_Integer i = 1; i <= max_idx; ++i) {
                    lua_rawgeti(L, abs_idx, i);
                    arr.push_back(lua_to_json(L, -1, depth + 1));
                    lua_pop(L, 1);
                }
                return core::json::JsonVal{std::move(arr)};
            }
            core::json::JsonObject obj;
            lua_pushnil(L);
            while (lua_next(L, abs_idx) != 0) {
                if (lua_type(L, -2) == LUA_TSTRING) {
                    size_t klen = 0;
                    const char* ks = lua_tolstring(L, -2, &klen);
                    obj.emplace_back(ks ? std::string(ks, klen) : std::string{},
                                     lua_to_json(L, -1, depth + 1));
                } else if (lua_type(L, -2) == LUA_TNUMBER && lua_isinteger(L, -2)) {
                    obj.emplace_back(std::to_string(static_cast<long long>(lua_tointeger(L, -2))),
                                     lua_to_json(L, -1, depth + 1));
                }
                lua_pop(L, 1);
            }
            return core::json::JsonVal{std::move(obj)};
        }
        default:
            return core::json::JsonVal{nullptr};
    }
}

bool encode_json(lua_State* L, int index, std::string& output) {
    const int top = lua_gettop(L);
    const bool ok = lua_checkstack(L, 72) && encode_value(L, index, output, 0) && output.size() <= kMaxJsonBytes;
    lua_settop(L, top);
    return ok;
}

void initialize_json_array_tag(lua_State* L) {
    if (luaL_newmetatable(L, kArrayTag)) {
        lua_pushliteral(L, "json array");
        lua_setfield(L, -2, "__metatable");
    }
    lua_pop(L, 1);
}

} // namespace ark::runtime::lua_bind
