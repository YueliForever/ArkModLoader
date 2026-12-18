#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "ark/core/mod_bus.hpp"
#include "script_host/lua_json_codec.hpp"

namespace ark::runtime::lua_bind {
namespace {

int lua_json_decode(lua_State* L) {
    size_t size = 0;
    const char* data = luaL_checklstring(L, 1, &size);
    if (size > kMaxJsonBytes) {
        lua_pushnil(L);
        lua_pushliteral(L, "JSON exceeds 16 MiB");
        return 2;
    }
    std::string_view text(data, size);
    if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
    core::json::JsonVal value;
    std::string error;
    if (!core::json::MiniJsonParser(text).parse(value, &error) || !lua_checkstack(L, kJsonDecodeStackSlots)) {
        lua_pushnil(L);
        if (error.empty()) error = "Invalid JSON";
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    push_json(L, value);
    return 1;
}

bool is_ascii_ws(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

std::string clean_lenient_json_text(std::string_view raw, bool& out_modified) {
    out_modified = false;
    if (raw.starts_with("\xef\xbb\xbf")) {
        raw.remove_prefix(3);
        out_modified = true;
    }

    // Pass 1: Strip // and /* */ comments while preserving string literals verbatim.
    std::string no_comments;
    no_comments.reserve(raw.size());
    bool in_str = false;
    bool escape = false;
    const size_t n = raw.size();
    for (size_t i = 0; i < n; ++i) {
        const char ch = raw[i];
        if (in_str) {
            no_comments.push_back(ch);
            if (escape) {
                escape = false;
            } else if (ch == '\\') {
                escape = true;
            } else if (ch == '"') {
                in_str = false;
            }
            continue;
        }
        if (ch == '"') {
            in_str = true;
            no_comments.push_back(ch);
        } else if (ch == '/' && i + 1 < n && raw[i + 1] == '/') {
            out_modified = true;
            i += 2;
            while (i < n && raw[i] != '\n') ++i;
            if (i < n && raw[i] == '\n') no_comments.push_back('\n');
        } else if (ch == '/' && i + 1 < n && raw[i + 1] == '*') {
            out_modified = true;
            i += 2;
            while (i + 1 < n && !(raw[i] == '*' && raw[i + 1] == '/')) ++i;
            if (i + 1 < n) ++i;
        } else {
            no_comments.push_back(ch);
        }
    }

    // Pass 2: Strip trailing commas before closing } or ] outside strings.
    std::string cleaned;
    cleaned.reserve(no_comments.size());
    in_str = false;
    escape = false;
    const size_t m = no_comments.size();
    for (size_t i = 0; i < m; ++i) {
        const char ch = no_comments[i];
        if (in_str) {
            cleaned.push_back(ch);
            if (escape) {
                escape = false;
            } else if (ch == '\\') {
                escape = true;
            } else if (ch == '"') {
                in_str = false;
            }
            continue;
        }
        if (ch == '"') {
            in_str = true;
            cleaned.push_back(ch);
        } else if (ch == ',') {
            size_t j = i + 1;
            while (j < m && is_ascii_ws(no_comments[j])) ++j;
            if (j < m && (no_comments[j] == '}' || no_comments[j] == ']')) {
                out_modified = true;
                continue;
            }
            cleaned.push_back(ch);
        } else {
            cleaned.push_back(ch);
        }
    }

    size_t start = 0;
    while (start < cleaned.size() && is_ascii_ws(cleaned[start])) ++start;
    size_t end = cleaned.size();
    while (end > start && is_ascii_ws(cleaned[end - 1])) --end;
    if (start > 0 || end < cleaned.size()) {
        return cleaned.substr(start, end - start);
    }
    return cleaned;
}

bool find_named_array_open(std::string_view text, std::string_view key, size_t& out_bracket_pos) {
    if (key.empty()) return false;
    const size_t n = text.size();
    bool in_str = false;
    bool escape = false;
    size_t str_start = 0;
    for (size_t i = 0; i < n; ++i) {
        const char ch = text[i];
        if (in_str) {
            if (escape) {
                escape = false;
            } else if (ch == '\\') {
                escape = true;
            } else if (ch == '"') {
                in_str = false;
                if (text.substr(str_start, i - str_start) == key) {
                    size_t j = i + 1;
                    while (j < n && is_ascii_ws(text[j])) ++j;
                    if (j < n && text[j] == ':') {
                        ++j;
                        while (j < n && is_ascii_ws(text[j])) ++j;
                        if (j < n && text[j] == '[') {
                            out_bracket_pos = j;
                            return true;
                        }
                    }
                }
            }
            continue;
        }
        if (ch == '"') {
            in_str = true;
            str_start = i + 1;
        }
    }
    return false;
}

bool looks_like_entry_start(std::string_view text, size_t open_brace) noexcept {
    const size_t n = text.size();
    if (open_brace >= n || text[open_brace] != '{') return false;
    size_t j = open_brace + 1;
    while (j < n && is_ascii_ws(text[j])) ++j;
    if (j >= n || text[j] != '"') return false;
    const size_t key_start = j + 1;
    const size_t max_end = std::min(n, key_start + 8);
    size_t key_end = key_start;
    while (key_end < max_end && text[key_end] != '"') ++key_end;
    if (key_end >= max_end || text[key_end] != '"') return false;
    const std::string_view key = text.substr(key_start, key_end - key_start);
    if (key != "id" && key != "idx") return false;
    size_t k = key_end + 1;
    while (k < n && is_ascii_ws(text[k])) ++k;
    return k < n && text[k] == ':';
}

void push_decode_info(lua_State* L, const char* mode, std::string_view array_key,
                      size_t salvaged_count, size_t skipped_count,
                      const std::vector<std::string>& warnings,
                      const std::vector<std::string>& skipped_slices = {}) {
    lua_createtable(L, 0, skipped_slices.empty() ? 5 : 6);
    lua_pushstring(L, mode);
    lua_setfield(L, -2, "mode");
    if (!array_key.empty()) {
        lua_pushlstring(L, array_key.data(), array_key.size());
        lua_setfield(L, -2, "array_key");
    }
    lua_pushinteger(L, static_cast<lua_Integer>(salvaged_count));
    lua_setfield(L, -2, "salvaged_count");
    lua_pushinteger(L, static_cast<lua_Integer>(skipped_count));
    lua_setfield(L, -2, "skipped_count");
    lua_createtable(L, static_cast<int>(warnings.size()), 0);
    for (size_t i = 0; i < warnings.size(); ++i) {
        lua_pushlstring(L, warnings[i].data(), warnings[i].size());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "warnings");
    if (!skipped_slices.empty()) {
        lua_createtable(L, static_cast<int>(skipped_slices.size()), 0);
        for (size_t i = 0; i < skipped_slices.size(); ++i) {
            lua_pushlstring(L, skipped_slices[i].data(), skipped_slices[i].size());
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
        lua_setfield(L, -2, "skipped_slices");
    }
}

int lua_json_decode_lenient(lua_State* L) {
    size_t size = 0;
    const char* data = luaL_checklstring(L, 1, &size);
    if (size > kMaxJsonBytes) {
        lua_pushnil(L);
        lua_pushliteral(L, "JSON exceeds 16 MiB");
        return 2;
    }

    std::string requested_array_key;
    bool allow_salvage = true;
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "salvage_array_key");
        if (lua_type(L, -1) == LUA_TSTRING) {
            size_t klen = 0;
            const char* kstr = lua_tolstring(L, -1, &klen);
            if (kstr && klen > 0 && klen <= 64) requested_array_key.assign(kstr, klen);
        }
        lua_pop(L, 1);
        lua_getfield(L, 2, "allow_salvage");
        if (lua_isboolean(L, -1)) allow_salvage = (lua_toboolean(L, -1) != 0);
        lua_pop(L, 1);
    }

    std::string_view raw(data, size);
    const bool had_bom = raw.starts_with("\xef\xbb\xbf");
    std::string_view raw_no_bom = had_bom ? raw.substr(3) : raw;

    core::json::JsonVal value;
    std::string strict_error;
    if (core::json::MiniJsonParser(raw_no_bom).parse(value, &strict_error)) {
        if (!lua_checkstack(L, kJsonDecodeStackSlots)) {
            lua_pushnil(L);
            lua_pushliteral(L, "Lua stack overflow decoding JSON");
            return 2;
        }
        push_json(L, value);
        std::vector<std::string> warnings;
        if (had_bom) warnings.emplace_back("Stripped UTF-8 BOM");
        push_decode_info(L, had_bom ? "cleaned" : "strict", {}, 0, 0, warnings);
        return 2;
    }

    bool modified = false;
    const std::string cleaned = clean_lenient_json_text(raw, modified);
    if (cleaned.empty()) {
        lua_pushnil(L);
        lua_pushliteral(L, "Empty JSON text");
        return 2;
    }

    std::string clean_error;
    if (core::json::MiniJsonParser(cleaned).parse(value, &clean_error)) {
        if (!lua_checkstack(L, kJsonDecodeStackSlots)) {
            lua_pushnil(L);
            lua_pushliteral(L, "Lua stack overflow decoding JSON");
            return 2;
        }
        push_json(L, value);
        std::vector<std::string> warnings;
        warnings.emplace_back("Cleaned BOM, comments, or trailing commas");
        push_decode_info(L, "cleaned", {}, 0, 0, warnings);
        return 2;
    }

    if (cleaned.front() == '"') {
        std::string wrapped;
        wrapped.reserve(cleaned.size() + 2);
        wrapped.push_back('{');
        wrapped.append(cleaned);
        wrapped.push_back('}');
        if (core::json::MiniJsonParser(wrapped).parse(value)) {
            if (!lua_checkstack(L, kJsonDecodeStackSlots)) {
                lua_pushnil(L);
                lua_pushliteral(L, "Lua stack overflow decoding JSON");
                return 2;
            }
            push_json(L, value);
            std::vector<std::string> warnings{"Wrapped bare JSON object fragment"};
            push_decode_info(L, "cleaned", {}, 0, 0, warnings);
            return 2;
        }
    }

    if (allow_salvage) {
        size_t bracket_pos = std::string_view::npos;
        std::string array_key;
        if (cleaned.front() == '[') {
            bracket_pos = 0;
        } else if (!requested_array_key.empty() && find_named_array_open(cleaned, requested_array_key, bracket_pos)) {
            array_key = requested_array_key;
        } else if (find_named_array_open(cleaned, "songs", bracket_pos)) {
            array_key = "songs";
        } else if (find_named_array_open(cleaned, "packs", bracket_pos)) {
            array_key = "packs";
        }

        if (bracket_pos != std::string_view::npos) {
            core::json::JsonArray salvaged;
            size_t skipped = 0;
            size_t item_index = 0;
            std::vector<std::string> warnings;
            std::vector<std::string> skipped_slices;
            bool in_str = false;
            bool escape = false;
            int brace_depth = 0;
            int bracket_depth = 0;
            size_t obj_start = std::string_view::npos;

            auto emit_slice = [&](size_t start, size_t end_excl) {
                if (end_excl <= start || end_excl > cleaned.size()) return;
                ++item_index;
                const std::string_view slice(cleaned.data() + start, end_excl - start);
                core::json::JsonVal item;
                std::string item_err;
                if (core::json::MiniJsonParser(slice).parse(item, &item_err)) {
                    salvaged.push_back(std::move(item));
                } else {
                    ++skipped;
                    if (warnings.size() < 16) {
                        warnings.push_back("Skipped malformed entry #" + std::to_string(item_index) +
                                           (item_err.empty() ? "" : (": " + item_err)));
                    }
                    if (skipped_slices.size() < 64 && slice.size() <= 16384u) {
                        skipped_slices.emplace_back(slice);
                    }
                }
            };

            for (size_t i = bracket_pos + 1; i < cleaned.size(); ++i) {
                const char ch = cleaned[i];
                if (in_str) {
                    if (escape) {
                        escape = false;
                    } else if (ch == '\\') {
                        escape = true;
                    } else if (ch == '"') {
                        in_str = false;
                    }
                    continue;
                }
                if (ch == '"') {
                    in_str = true;
                } else if (ch == '[') {
                    ++bracket_depth;
                } else if (ch == ']') {
                    if (bracket_depth == 0 && brace_depth == 0) {
                        break;
                    }
                    if (bracket_depth > 0) {
                        --bracket_depth;
                    } else if (brace_depth > 0 && obj_start != std::string_view::npos) {
                        emit_slice(obj_start, i);
                        obj_start = std::string_view::npos;
                        brace_depth = 0;
                        break;
                    }
                } else if (ch == '{') {
                    if (bracket_depth == 0 && brace_depth == 0) {
                        obj_start = i;
                        brace_depth = 1;
                    } else if (bracket_depth == 0 && brace_depth > 0 &&
                               obj_start != std::string_view::npos &&
                               looks_like_entry_start(cleaned, i)) {
                        // Previous entry had an unclosed '{'; flush it and resync on the new entry!
                        emit_slice(obj_start, i);
                        obj_start = i;
                        brace_depth = 1;
                    } else {
                        ++brace_depth;
                    }
                } else if (ch == '}') {
                    if (brace_depth > 0) --brace_depth;
                    if (bracket_depth == 0 && brace_depth == 0 && obj_start != std::string_view::npos) {
                        emit_slice(obj_start, i + 1);
                        obj_start = std::string_view::npos;
                    }
                }
            }
            if (obj_start != std::string_view::npos && obj_start < cleaned.size()) {
                emit_slice(obj_start, cleaned.size());
            }

            if (!salvaged.empty() || !skipped_slices.empty()) {
                if (!lua_checkstack(L, kJsonDecodeStackSlots)) {
                    lua_pushnil(L);
                    lua_pushliteral(L, "Lua stack overflow decoding JSON");
                    return 2;
                }
                const size_t salvaged_count = salvaged.size();
                core::json::JsonVal root;
                if (array_key.empty()) {
                    root = core::json::JsonVal{std::move(salvaged)};
                } else {
                    core::json::JsonObject obj;
                    obj.emplace_back(array_key, core::json::JsonVal{std::move(salvaged)});
                    root = core::json::JsonVal{std::move(obj)};
                }
                push_json(L, root);
                push_decode_info(L, "salvaged", array_key, salvaged_count, skipped, warnings, skipped_slices);
                return 2;
            }
        }
    }

    lua_pushnil(L);
    const std::string& err = !clean_error.empty() ? clean_error : (!strict_error.empty() ? strict_error : std::string("Invalid JSON"));
    lua_pushlstring(L, err.data(), err.size());
    return 2;
}

int lua_json_encode(lua_State* L) {
    luaL_checkany(L, 1);
    std::string text;
    if (encode_json(L, 1, text)) {
        lua_pushlstring(L, text.data(), text.size());
        return 1;
    }
    lua_pushnil(L);
    lua_pushliteral(L, "Expected a JSON-compatible value within 16 MiB and 32 levels");
    return 2;
}

uint32_t signature_hash(lua_State* L, int opts_index) {
    if (lua_isnoneornil(L, opts_index)) return 0;
    luaL_checktype(L, opts_index, LUA_TTABLE);
    lua_getfield(L, opts_index, "signature_hash");
    if (lua_isnil(L, -1)) { lua_pop(L, 1); return 0; }
    const auto hash = luaL_checkinteger(L, -1);
    luaL_argcheck(L, hash >= 0 && hash <= UINT32_MAX, opts_index, "invalid signature_hash");
    lua_pop(L, 1);
    return static_cast<uint32_t>(hash);
}

int dispatch_error(lua_State* L, const char* error) {
    lua_pushnil(L);
    lua_pushstring(L, error);
    return 2;
}

int lua_dispatch_register(lua_State* L) {
    size_t channel_size = 0;
    const char* channel = luaL_checklstring(L, 1, &channel_size);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const uint32_t hash = signature_hash(L, 3);
    auto* host = get_host(L);
    auto* bus = host ? host->mod_bus() : nullptr;
    if (!bus) { lua_pushboolean(L, 0); return 1; }
    const std::string owner = caller_mod_id(L);
    auto guard = retain_lua_ref(L, host, 2);
    const uint64_t handle = bus->register_dispatch(owner, {channel, channel_size}, hash,
        [host, owner, guard](std::string_view request, std::string& response) {
            std::lock_guard lock(host->vm_mutex());
            LuaScriptHost::ScopedVm selected(*host, guard->vm_token.lock());
            auto* vm = selected.state();
            if (!vm) return ARK_DISPATCH_NOT_FOUND;
            core::json::JsonVal payload;
            if (!core::json::MiniJsonParser(request).parse(payload) || !lua_checkstack(vm, 2)) {
                return ARK_DISPATCH_INVALID_ARGUMENT;
            }
            const int top = lua_gettop(vm);
            LuaScriptHost::ScopedModExecution exec(host, owner, "lua.dispatch");
            struct Call {
                int ref;
                const core::json::JsonVal& payload;
            } call{guard->ref, payload};
            lua_pushcfunction(vm, [](lua_State* state) {
                const auto& call = *static_cast<const Call*>(lua_touserdata(state, 1));
                luaL_checkstack(state, kJsonDecodeStackSlots, "dispatch payload nesting");
                lua_rawgeti(state, LUA_REGISTRYINDEX, call.ref);
                push_json(state, call.payload);
                lua_call(state, 1, 1);
                return 1;
            });
            lua_pushlightuserdata(vm, &call);
            host->reset_watchdog();
            const bool called = lua_pcall(vm, 1, 1, 0) == LUA_OK;
            const bool encoded = called && encode_json(vm, -1, response);
            if (!encoded) exec.mark_error();
            lua_settop(vm, top);
            return encoded ? ARK_DISPATCH_OK : ARK_DISPATCH_HANDLER_ERROR;
        });
    if (handle) host->mod_interop().track_dispatch(owner, handle);
    lua_pushboolean(L, handle != 0);
    return 1;
}

int lua_dispatch_call(lua_State* L) {
    size_t channel_size = 0;
    const char* channel = luaL_checklstring(L, 1, &channel_size);
    luaL_checkany(L, 2);
    const uint32_t hash = signature_hash(L, 3);
    auto* host = get_host(L);
    auto* bus = host ? host->mod_bus() : nullptr;
    if (!bus) return dispatch_error(L, "handler_not_found");

    std::string request;
    if (!encode_json(L, 2, request)) return dispatch_error(L, "invalid_payload");
    std::string response;
    switch (bus->call_dispatch({channel, channel_size}, hash, request, response)) {
        case ARK_DISPATCH_OK: break;
        case ARK_DISPATCH_NOT_FOUND: return dispatch_error(L, "handler_not_found");
        case ARK_DISPATCH_SIGNATURE_MISMATCH: return dispatch_error(L, "signature_mismatch");
        case ARK_DISPATCH_INVALID_ARGUMENT: return dispatch_error(L, "invalid_argument");
        case ARK_DISPATCH_RECURSION_LIMIT: return dispatch_error(L, "recursion_limit");
        default: return dispatch_error(L, "handler_error");
    }
    core::json::JsonVal value;
    if (!core::json::MiniJsonParser(response).parse(value) || !lua_checkstack(L, kJsonDecodeStackSlots)) {
        return dispatch_error(L, "invalid_response");
    }
    if (value.is_null()) lua_pushnil(L);
    else push_json(L, value);
    return 1;
}

} // namespace

#include "generated/idl_lua_bind_json.generated.hpp"

void register_json(ILuaBindingRegistrar& reg) {
    idl_register_json(reg);
    idl_register_dispatch(reg);
    reg.register_custom_namespace_hook("json", [](lua_State* L, int ark_idx) {
        initialize_json_array_tag(L);
        lua_getfield(L, ark_idx, "json");
        if (lua_istable(L, -1)) {
            push_json(L, core::json::JsonVal{nullptr});
            lua_setfield(L, -2, "null");
        }
        lua_pop(L, 1);
    });
}

} // namespace ark::runtime::lua_bind
