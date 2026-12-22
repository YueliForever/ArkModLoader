#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "storage_service/mod_storage_port.hpp"

#include <filesystem>
#include <array>
#include <optional>
#include <string>

#include "generated/storage_lua_deps.generated.hpp"

namespace ark::runtime {

// Large images must not require a Lua table entry and dozens of VM instructions
// per quartet. Use the calling VM's own allocator and keep its watchdog intact.
int lua_storage_decode_base64(lua_State* L) {
    static constexpr auto digits = [] {
        std::array<int, 256> values{};
        values.fill(-1);
        constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (size_t i = 0; i < alphabet.size(); ++i) values[alphabet[i]] = static_cast<int>(i);
        return values;
    }();
    const auto input = lua_bind::arg_sv(L, 1);
    auto error = [L](const char* message) {
        lua_pushnil(L);
        lua_pushstring(L, message);
        return 2;
    };
    if (input.empty() || input.size() > 8 * 1024 * 1024) return error("invalid base64 size");
    luaL_Buffer buffer{};
    char* bytes = luaL_buffinitsize(L, &buffer, (input.size() / 4) * 3);
    size_t n = 0;
    unsigned bits = 0, count = 0, pad = 0;
    bool done = false;
    for (unsigned char c : input) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        if (done) return error("unexpected data after base64 padding");
        bits <<= 6;
        if (c == '=') {
            if (count < 2) return error("invalid base64 padding");
            ++pad;
        } else {
            if (pad || digits[c] < 0) return error("invalid base64 character");
            bits |= static_cast<unsigned>(digits[c]);
        }
        if (++count == 4) {
            if ((pad == 1 && (bits & 255u)) || (pad == 2 && (bits & 65535u)))
                return error("invalid base64 padding bits");
            bytes[n++] = static_cast<char>(bits >> 16);
            if (pad < 2) bytes[n++] = static_cast<char>(bits >> 8);
            if (!pad) bytes[n++] = static_cast<char>(bits);
            done = pad != 0;
            bits = count = 0;
        }
    }
    if (count || !n) return error("truncated base64 payload");
    luaL_pushresultsize(&buffer, n);
    return 1;
}

static std::optional<std::string> storage_data_dir_lua(IModStoragePort& svc, const std::string& mod_id) {
    if (mod_id.empty()) return std::nullopt;
    const std::string dir = svc.mod_files_root(mod_id);
    if (dir.empty()) return std::nullopt;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

#include "generated/idl_storage_lua_bind.generated.hpp"

namespace lua_bind {

void register_storage(ILuaBindingRegistrar& reg) {
    bind_storage_ports(reg);
    idl_register_storage(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
