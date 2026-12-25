#include "script_host/lua_json_codec.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>

#include "lauxlib.h"
#include "lua.h"

namespace ark::runtime::lua_bind {
namespace {

constexpr char kArrayTag[] = "ark.json.array";
constexpr int kMaxJsonDepth = 32;
constexpr size_t kMaxLuaToJsonNodes = 65536u;
constexpr size_t kMaxLuaToJsonStringBytes = 4u * 1024u * 1024u;
constexpr size_t kMaxPushJsonNodes = 524288u;
constexpr size_t kMaxPushJsonStringBytes = kMaxJsonBytes;
char null_value;

struct JsonWalkBudget {
    size_t max_nodes = kMaxLuaToJsonNodes;
    size_t max_string_bytes = kMaxLuaToJsonStringBytes;
    size_t nodes = 0;
    size_t string_bytes = 0;
    bool exceeded = false;

    bool consume_node() noexcept {
        if (exceeded || nodes >= max_nodes) {
            exceeded = true;
            return false;
        }
        ++nodes;
        return true;
    }

    bool consume_string(size_t len) noexcept {
        if (exceeded || len > max_string_bytes || string_bytes > max_string_bytes - len) {
            exceeded = true;
            return false;
        }
        string_bytes += len;
        return true;
    }
};

void encode_string(std::string_view value, std::string& out) {
    core::json::serialize_string(value, out);
}

bool encode_value(lua_State* L, int value, std::string& out, unsigned depth, JsonWalkBudget& budget) {
    if (depth > static_cast<unsigned>(kMaxJsonDepth) || out.size() >= kMaxJsonBytes || !budget.consume_node()) {
        return false;
    }
    if (!lua_checkstack(L, 8)) return false;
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
            if (!encode_value(L, -1, out, depth + 1, budget)) return false;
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
            if (!encode_value(L, -2, out, depth + 1, budget)) return false;
            out.push_back(':');
            if (!encode_value(L, -1, out, depth + 1, budget)) return false;
            lua_pop(L, 1);
            first = false;
        }
        out.push_back('}');
    }
    return true;
}

void push_json_impl(lua_State* L, const core::json::JsonVal& value, bool null_as_nil,
                    int depth, JsonWalkBudget& budget) {
    if (depth > kMaxJsonDepth || !budget.consume_node() || !lua_checkstack(L, 16)) {
        if (null_as_nil) lua_pushnil(L);
        else lua_pushlightuserdata(L, &null_value);
        return;
    }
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
        if (!budget.consume_string(s->size())) {
            if (null_as_nil) lua_pushnil(L);
            else lua_pushlightuserdata(L, &null_value);
            return;
        }
        lua_pushlstring(L, s->data(), s->size());
    } else if (const auto* arr = std::get_if<core::json::JsonArray>(&value.v)) {
        const size_t cap = std::min<size_t>(arr->size(), budget.max_nodes - budget.nodes);
        lua_createtable(L, static_cast<int>(cap), 0);
        if (!null_as_nil) {
            luaL_getmetatable(L, kArrayTag);
            lua_setmetatable(L, -2);
        }
        for (size_t i = 0; i < arr->size(); ++i) {
            if (budget.exceeded) break;
            push_json_impl(L, (*arr)[i], null_as_nil, depth + 1, budget);
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
    } else if (const auto* obj = std::get_if<core::json::JsonObject>(&value.v)) {
        const size_t cap = std::min<size_t>(obj->size(), budget.max_nodes - budget.nodes);
        lua_createtable(L, 0, static_cast<int>(cap));
        for (const auto& [key, field] : *obj) {
            if (budget.exceeded || !budget.consume_string(key.size())) break;
            lua_pushlstring(L, key.data(), key.size());
            push_json_impl(L, field, null_as_nil, depth + 1, budget);
            lua_rawset(L, -3);
        }
    } else if (null_as_nil) {
        lua_pushnil(L);
    } else {
        lua_pushlightuserdata(L, &null_value);
    }
}

core::json::JsonVal lua_to_json_impl(lua_State* L, int index, int depth, JsonWalkBudget& budget) {
    if (depth > 16 || !budget.consume_node() || !lua_checkstack(L, 16)) {
        return core::json::JsonVal{nullptr};
    }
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
            if (!s || !budget.consume_string(len)) return core::json::JsonVal{nullptr};
            return core::json::JsonVal{std::string(s, len)};
        }
        case LUA_TTABLE: {
            bool is_seq = true;
            lua_Integer max_idx = 0;
            size_t key_count = 0;
            lua_pushnil(L);
            while (lua_next(L, abs_idx) != 0) {
                ++key_count;
                if (key_count > budget.max_nodes) {
                    budget.exceeded = true;
                    lua_pop(L, 2);
                    return core::json::JsonVal{nullptr};
                }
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
                arr.reserve(std::min<size_t>(key_count, budget.max_nodes - budget.nodes));
                for (lua_Integer i = 1; i <= max_idx; ++i) {
                    if (budget.exceeded) break;
                    lua_rawgeti(L, abs_idx, i);
                    arr.push_back(lua_to_json_impl(L, -1, depth + 1, budget));
                    lua_pop(L, 1);
                }
                return core::json::JsonVal{std::move(arr)};
            }
            core::json::JsonObject obj;
            lua_pushnil(L);
            while (lua_next(L, abs_idx) != 0) {
                if (budget.exceeded) {
                    lua_pop(L, 2);
                    break;
                }
                if (lua_type(L, -2) == LUA_TSTRING) {
                    size_t klen = 0;
                    const char* ks = lua_tolstring(L, -2, &klen);
                    if (ks && budget.consume_string(klen)) {
                        obj.emplace_back(std::string(ks, klen),
                                         lua_to_json_impl(L, -1, depth + 1, budget));
                    }
                } else if (lua_type(L, -2) == LUA_TNUMBER && lua_isinteger(L, -2)) {
                    std::string k = std::to_string(static_cast<long long>(lua_tointeger(L, -2)));
                    if (budget.consume_string(k.size())) {
                        obj.emplace_back(std::move(k),
                                         lua_to_json_impl(L, -1, depth + 1, budget));
                    }
                }
                lua_pop(L, 1);
            }
            return core::json::JsonVal{std::move(obj)};
        }
        default:
            return core::json::JsonVal{nullptr};
    }
}

} // namespace

void push_json(lua_State* L, const core::json::JsonVal& value, bool null_as_nil) {
    JsonWalkBudget budget{kMaxPushJsonNodes, kMaxPushJsonStringBytes};
    push_json_impl(L, value, null_as_nil, 0, budget);
}

core::json::JsonVal lua_to_json(lua_State* L, int index, int depth) {
    JsonWalkBudget budget{kMaxLuaToJsonNodes, kMaxLuaToJsonStringBytes};
    return lua_to_json_impl(L, index, depth, budget);
}

bool encode_json(lua_State* L, int index, std::string& output) {
    const int top = lua_gettop(L);
    JsonWalkBudget budget{kMaxPushJsonNodes, kMaxPushJsonStringBytes};
    const bool ok = lua_checkstack(L, 72) && encode_value(L, index, output, 0, budget) &&
                    !budget.exceeded && output.size() <= kMaxJsonBytes;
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
